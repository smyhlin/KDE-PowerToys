#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <unistd.h>
#include "../ui_kit.h"

namespace {

struct MediaStream {
    int index = 0;
    QString type, codec, lang, title;
};

struct MediaInfo {
    bool valid = false;
    double duration = 0.0;
    int width = 0, height = 0;
    QString vcodec, fps;
    qint64 size = 0;
    QList<MediaStream> audio, subs;
    QPixmap thumb;
};

QString fmtDuration(double sec) {
    const int s = qMax(0, int(sec));
    const int h = s / 3600, m = (s % 3600) / 60, r = s % 60;
    return h > 0 ? QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'))
                 : QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'));
}

MediaInfo probeMedia(const QString &path) {
    MediaInfo info;
    QFileInfo fi(path);
    if (!fi.exists()) return info;
    info.size = fi.size();

    QProcess p;
    p.start("ffprobe", {"-v", "error", "-show_entries",
                        "format=duration:stream=index,codec_type,codec_name,width,height,r_frame_rate:stream_tags=language,title:stream_disposition=attached_pic",
                        "-of", "json", path});
    if (!p.waitForFinished(6000) || p.exitCode() != 0) return info;
    const auto root = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
    info.duration = root["format"].toObject()["duration"].toString().toDouble();
    for (const auto &v : root["streams"].toArray()) {
        const auto s = v.toObject();
        const QString t = s["codec_type"].toString();
        const auto tags = s["tags"].toObject();
        if (t == "video" && !s["disposition"].toObject()["attached_pic"].toInt() && info.width == 0) {
            info.width = s["width"].toInt();
            info.height = s["height"].toInt();
            info.vcodec = s["codec_name"].toString().toUpper();
            const QString fr = s["r_frame_rate"].toString();
            if (fr.contains('/')) {
                const double a = fr.section('/', 0, 0).toDouble();
                const double b = fr.section('/', 1, 1).toDouble();
                if (b > 0) info.fps = QString::number(a / b, 'f', 1) + " fps";
            }
        } else if (t == "audio") {
            info.audio.append({s["index"].toInt(), t, s["codec_name"].toString(),
                               tags["language"].toString(), tags["title"].toString()});
        } else if (t == "subtitle") {
            info.subs.append({s["index"].toInt(), t, s["codec_name"].toString(),
                              tags["language"].toString(), tags["title"].toString()});
        }
    }
    info.valid = (info.width > 0 || !info.audio.isEmpty());

    // Grab thumbnail frame cleanly
    QTemporaryFile tmp(QDir::tempPath() + "/pt-vthumb-XXXXXX.jpg");
    if (tmp.open()) {
        tmp.close();
        QProcess tp;
        const double seek = info.duration > 3.0 ? qMin(3.0, info.duration * 0.15) : 0.0;
        tp.start("ffmpeg", {"-nostdin", "-y", "-v", "error", "-ss", QString::number(seek, 'f', 2),
                            "-i", path, "-vframes", "1", "-vf", "scale=240:-1", tmp.fileName()});
        if (tp.waitForFinished(5000) && tp.exitCode() == 0) {
            info.thumb.load(tmp.fileName());
        }
    }
    return info;
}

struct VideoJob {
    QStringList files;
    QString mode; // transcode, cut, gif, compress, audio, subs, contact
    QString codec = "hevc_nvenc";
    int cq = 24;
    int maxHeight = 0; // 0 = original
    QString audioMode = "copy";
    QString container = "mp4";
    double startSec = 0.0, lenSec = 6.0;
    int gifFps = 15, gifWidth = 640;
    int targetMB = 50;
    int gridN = 4;
    QList<int> selectedStreams;
};

class VideoWorker : public QThread {
    Q_OBJECT
public:
    VideoJob job;
signals:
    void logLine(const QString &line);
    void progressPct(int pct, const QString &label);
    void finishedJob(const QString &lastOutputPath);

private:
    QString lastOut_;

    bool runFfmpeg(const QStringList &args, double totalSec, QString &err) {
        QProcess p;
        QStringList full = {"-nostdin", "-y", "-v", "error", "-progress", "pipe:1"};
        full << args;
        p.start("ffmpeg", full);
        if (!p.waitForStarted(5000)) { err = "ffmpeg failed to start"; return false; }

        QByteArray buf;
        while (p.state() != QProcess::NotRunning) {
            if (isInterruptionRequested()) {
                p.kill(); p.waitForFinished(1000);
                err = "CANCELLED";
                return false;
            }
            if (p.waitForReadyRead(150)) {
                buf += p.readAllStandardOutput();
                while (buf.contains('\n')) {
                    const int nl = buf.indexOf('\n');
                    const QString line = QString::fromUtf8(buf.left(nl)).trimmed();
                    buf.remove(0, nl + 1);
                    if (line.startsWith("out_time_us=") && totalSec > 0.1) {
                        const double cur = line.mid(12).toDouble() / 1e6;
                        const int pct = qBound(0, int(cur * 100.0 / totalSec), 99);
                        emit progressPct(pct, QString("%1 / %2 (%3%)").arg(fmtDuration(cur), fmtDuration(totalSec)).arg(pct));
                    }
                }
            }
        }
        if (p.exitCode() != 0) {
            err = QString::fromUtf8(p.readAllStandardError()).right(1200).trimmed();
            if (err.isEmpty()) err = QString("ffmpeg exit %1").arg(p.exitCode());
            return false;
        }
        return true;
    }

    QString uniqueTarget(const QFileInfo &src, const QString &tag, const QString &ext) {
        for (int n = 0; n < 10000; ++n) {
            const QString num = n ? QString(" (%1)").arg(n) : QString();
            const QString t = src.dir().filePath(QString("%1-%2%3.%4").arg(src.completeBaseName(), tag, num, ext));
            if (!QFileInfo::exists(t)) return t;
        }
        return {};
    }

protected:
    void run() override {
        for (int i = 0; i < job.files.size(); ++i) {
            if (isInterruptionRequested()) break;
            const QString srcPath = job.files[i];
            QFileInfo fi(srcPath);
            emit logLine(pt::tr("▶ Обробка: ", "▶ Processing: ") + fi.fileName());
            const MediaInfo mi = probeMedia(srcPath);
            QString err;

            if (job.mode == "transcode") {
                const QString dst = uniqueTarget(fi, job.codec, job.container);
                QStringList a{"-i", srcPath, "-c:v", job.codec};
                if (job.codec.endsWith("_nvenc")) a << "-preset" << "p5" << "-cq" << QString::number(job.cq);
                else a << "-preset" << "medium" << "-crf" << QString::number(job.cq);
                if (job.maxHeight > 0) a << "-vf" << QString("scale=-2:min(ih\\,%1)").arg(job.maxHeight);
                if (job.audioMode == "mute") a << "-an";
                else if (job.audioMode == "aac") a << "-c:a" << "aac" << "-b:a" << "192k";
                else a << "-c:a" << "copy";
                if (job.container == "mp4") a << "-movflags" << "+faststart";
                a << dst;
                if (runFfmpeg(a, mi.duration, err)) { lastOut_ = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "cut") {
                const QString dst = uniqueTarget(fi, "trim", fi.suffix().isEmpty() ? "mp4" : fi.suffix());
                QStringList a{"-ss", QString::number(job.startSec, 'f', 2), "-i", srcPath,
                              "-t", QString::number(job.lenSec, 'f', 2), "-c", "copy", "-avoid_negative_ts", "make_zero", dst};
                if (runFfmpeg(a, job.lenSec, err)) { lastOut_ = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "gif") {
                const QString dst = uniqueTarget(fi, "clip", "gif");
                const QString vf = QString("fps=%1,scale=%2:-1:flags=lanczos,split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse")
                                       .arg(job.gifFps).arg(job.gifWidth);
                QStringList a{"-ss", QString::number(job.startSec, 'f', 2), "-t", QString::number(job.lenSec, 'f', 2),
                              "-i", srcPath, "-vf", vf, dst};
                if (runFfmpeg(a, job.lenSec, err)) { lastOut_ = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "compress") {
                const double dur = qMax(1.0, mi.duration);
                const qint64 targetBits = qint64(job.targetMB) * 1000LL * 1000LL * 8LL;
                const int audioKbps = mi.audio.isEmpty() ? 0 : 96;
                const int videoKbps = qMax(120, int((targetBits * 0.92) / dur / 1000.0) - audioKbps);
                const QString dst = uniqueTarget(fi, QString("%1mb").arg(job.targetMB), "mp4");
                QStringList a{"-i", srcPath, "-c:v", "libx264", "-b:v", QString("%1k").arg(videoKbps),
                              "-maxrate", QString("%1k").arg(int(videoKbps * 1.25)),
                              "-bufsize", QString("%1k").arg(videoKbps * 2),
                              "-preset", "medium", "-movflags", "+faststart"};
                if (audioKbps > 0) a << "-c:a" << "aac" << "-b:a" << QString("%1k").arg(audioKbps);
                else a << "-an";
                a << dst;
                if (runFfmpeg(a, dur, err)) { lastOut_ = dst; emit logLine("✓ " + dst + " (" + pt::formatBytes(QFileInfo(dst).size()) + ")"); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "audio" || job.mode == "subs") {
                const auto &list = (job.mode == "audio") ? mi.audio : mi.subs;
                static const QHash<QString, QString> subExt{
                    {"subrip", "srt"}, {"ass", "ass"}, {"webvtt", "vtt"}, {"mov_text", "srt"}, {"hdmv_pgs_subtitle", "sup"}
                };
                for (const auto &s : list) {
                    if (!job.selectedStreams.isEmpty() && !job.selectedStreams.contains(s.index)) continue;
                    const QString ext = (job.mode == "audio")
                        ? (s.codec == "aac" ? "m4a" : s.codec == "opus" ? "opus" : s.codec == "flac" ? "flac" : s.codec == "mp3" ? "mp3" : "mka")
                        : subExt.value(s.codec, "mks");
                    const QString tag = QString("%1-%2%3").arg(job.mode).arg(s.index).arg(s.lang.isEmpty() ? QString() : ("-" + s.lang));
                    const QString dst = uniqueTarget(fi, tag, ext);
                    QStringList a{"-i", srcPath, "-map", QString("0:%1").arg(s.index), "-c", "copy", dst};
                    if (runFfmpeg(a, mi.duration, err)) { lastOut_ = dst; emit logLine("✓ " + dst); }
                    else { QFile::remove(dst); emit logLine("✗ " + err); }
                }
            } else if (job.mode == "contact") {
                const int n = qBound(2, job.gridN, 6);
                const int frames = n * n;
                const double fps = frames / qMax(1.0, mi.duration);
                const QString dst = uniqueTarget(fi, QString("sheet-%1x%1").arg(n), "jpg");
                const QString vf = QString("fps=%1,scale=360:-1,tile=%2x%2").arg(fps, 0, 'f', 4).arg(n);
                QStringList a{"-i", srcPath, "-vf", vf, "-frames:v", "1", "-q:v", "2", dst};
                if (runFfmpeg(a, mi.duration, err)) { lastOut_ = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            }
        }
        emit progressPct(100, pt::tr("Завершено", "Completed"));
        emit finishedJob(lastOut_);
    }
};

class VideoStudio : public QWidget {
    Q_OBJECT
    QStringList files_;
    MediaInfo curInfo_;
    QString lastOut_;
    VideoWorker *worker_ = nullptr;

    QStackedWidget *mainStack_ = nullptr;
    QLabel *thumbLbl_ = nullptr, *metaTitle_ = nullptr, *metaDetails_ = nullptr;
    QListWidget *fileList_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QComboBox *codecBox_ = nullptr, *resBox_ = nullptr, *audioBox_ = nullptr, *contBox_ = nullptr;
    QSlider *cqSlider_ = nullptr;
    QLabel *cqVal_ = nullptr;
    QDoubleSpinBox *startSpin_ = nullptr, *lenSpin_ = nullptr;
    QSpinBox *gifFpsSpin_ = nullptr, *gifWidthSpin_ = nullptr, *targetMbSpin_ = nullptr, *gridSpin_ = nullptr;
    QRadioButton *cutRadio_ = nullptr, *gifRadio_ = nullptr;
    QListWidget *streamList_ = nullptr;
    QProgressBar *progBar_ = nullptr;
    QPlainTextEdit *logBox_ = nullptr;
    QPushButton *runBtn_ = nullptr, *cancelBtn_ = nullptr, *revealBtn_ = nullptr, *lookBtn_ = nullptr;

    void loadFiles(const QStringList &paths) {
        for (const QString &p : paths) {
            if (QFileInfo(p).isFile() && !files_.contains(p)) {
                files_ << p;
                fileList_->addItem(QFileInfo(p).fileName());
                fileList_->item(fileList_->count() - 1)->setData(Qt::UserRole, p);
            }
        }
        mainStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        if (!files_.isEmpty() && fileList_->currentRow() < 0) fileList_->setCurrentRow(0);
    }

    void inspectSelected() {
        auto *it = fileList_->currentItem();
        if (!it) return;
        const QString path = it->data(Qt::UserRole).toString();
        curInfo_ = probeMedia(path);
        metaTitle_->setText(QFileInfo(path).fileName());
        if (!curInfo_.thumb.isNull()) thumbLbl_->setPixmap(curInfo_.thumb.scaled(160, 90, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        else thumbLbl_->setPixmap(QIcon::fromTheme("video-x-generic").pixmap(48, 48));
        metaDetails_->setText(QString("%1×%2 · %3 · %4 · %5 · %6  |  Audio: %7 · Subs: %8")
                                  .arg(curInfo_.width).arg(curInfo_.height).arg(curInfo_.vcodec, curInfo_.fps,
                                       fmtDuration(curInfo_.duration), pt::formatBytes(curInfo_.size))
                                  .arg(curInfo_.audio.size()).arg(curInfo_.subs.size()));
        if (curInfo_.duration > 0) {
            startSpin_->setMaximum(qMax(0.0, curInfo_.duration - 0.5));
            lenSpin_->setMaximum(qMax(1.0, curInfo_.duration));
        }
        streamList_->clear();
        for (const auto &s : curInfo_.audio) {
            auto *si = new QListWidgetItem(QIcon::fromTheme("audio-x-generic"),
                QString("[Audio #%1] %2  %3  %4").arg(s.index).arg(s.codec.toUpper(), s.lang, s.title));
            si->setCheckState(Qt::Checked);
            si->setData(Qt::UserRole, s.index);
            si->setData(Qt::UserRole + 1, "audio");
            streamList_->addItem(si);
        }
        for (const auto &s : curInfo_.subs) {
            auto *si = new QListWidgetItem(QIcon::fromTheme("text-x-generic"),
                QString("[Subtitle #%1] %2  %3  %4").arg(s.index).arg(s.codec.toUpper(), s.lang, s.title));
            si->setCheckState(Qt::Checked);
            si->setData(Qt::UserRole, s.index);
            si->setData(Qt::UserRole + 1, "subs");
            streamList_->addItem(si);
        }
    }

    void startJob() {
        if (files_.isEmpty() || worker_) return;
        VideoJob j;
        j.files = files_;
        const int tab = tabs_->currentIndex();
        if (tab == 0) {
            j.mode = "transcode";
            j.codec = codecBox_->currentData().toString();
            j.cq = cqSlider_->value();
            j.maxHeight = resBox_->currentData().toInt();
            j.audioMode = audioBox_->currentData().toString();
            j.container = contBox_->currentText().toLower();
        } else if (tab == 1) {
            j.mode = cutRadio_->isChecked() ? "cut" : "gif";
            j.startSec = startSpin_->value();
            j.lenSec = lenSpin_->value();
            j.gifFps = gifFpsSpin_->value();
            j.gifWidth = gifWidthSpin_->value();
        } else if (tab == 2) {
            j.mode = "compress";
            j.targetMB = targetMbSpin_->value();
        } else if (tab == 3) {
            QList<int> aud, sub;
            for (int i = 0; i < streamList_->count(); ++i) {
                auto *it = streamList_->item(i);
                if (it->checkState() != Qt::Checked) continue;
                if (it->data(Qt::UserRole + 1).toString() == "audio") aud << it->data(Qt::UserRole).toInt();
                else sub << it->data(Qt::UserRole).toInt();
            }
            j.mode = !aud.isEmpty() ? "audio" : "subs";
            j.selectedStreams = !aud.isEmpty() ? aud : sub;
        } else {
            j.mode = "contact";
            j.gridN = gridSpin_->value();
        }

        progBar_->setValue(0);
        progBar_->setFormat(pt::tr("Запуск FFmpeg…", "Starting FFmpeg…"));
        runBtn_->setEnabled(false);
        cancelBtn_->setEnabled(true);
        revealBtn_->setEnabled(false);
        lookBtn_->setEnabled(false);

        worker_ = new VideoWorker;
        worker_->job = j;
        connect(worker_, &VideoWorker::logLine, this, [this](const QString &l) { logBox_->appendPlainText(l); });
        connect(worker_, &VideoWorker::progressPct, this, [this](int pct, const QString &txt) {
            progBar_->setValue(pct); progBar_->setFormat(txt);
        });
        connect(worker_, &VideoWorker::finishedJob, this, [this](const QString &out) {
            lastOut_ = out;
            runBtn_->setEnabled(true);
            cancelBtn_->setEnabled(false);
            revealBtn_->setEnabled(!out.isEmpty());
            lookBtn_->setEnabled(!out.isEmpty());
            worker_->deleteLater();
            worker_ = nullptr;
        });
        worker_->start();
    }

public:
    VideoStudio(const QStringList &initialFiles, int initialTab) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Відеостудія (NVENC / FFmpeg) · KDE PowerToys", "Video Studio (NVENC / FFmpeg) · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("video-x-generic"));
        resize(960, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        auto *addBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати відео…", "Add Video…"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "video-x-generic",
            pt::tr("Відеостудія (NVENC / FFmpeg)", "Video Studio (NVENC / FFmpeg)"),
            pt::tr("Апаратне перекодування NVENC, обрізання, GIF із палітрою, стиснення до розміру, витягування доріжок і аркуші кадрів",
                   "Hardware NVENC transcoding, lossless trim, palette GIFs, target-size compression, audio/subtitle extraction & contact sheets"),
            {addBtn, clearBtn}));

        mainStack_ = new QStackedWidget;
        auto *drop = new pt::DropArea(
            "video-x-generic",
            pt::tr("Перетягніть відеофайли сюди", "Drop video files here"),
            pt::tr("MP4, MKV, WebM, MOV, AVI · Оригінали ніколи не перезаписуються.",
                   "MP4, MKV, WebM, MOV, AVI · Originals are never overwritten."));
        drop->onDropped = [this](const QStringList &p) { loadFiles(p); };
        drop->onClicked = [this] { loadFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати відео", "Select Videos"))); };
        mainStack_->addWidget(drop);

        auto *work = new QWidget;
        auto *wl = new QVBoxLayout(work);
        wl->setContentsMargins(0, 0, 0, 0);
        wl->setSpacing(10);

        // Media info card + queue
        auto *infoCard = pt::makeCard();
        auto *il = new QHBoxLayout(infoCard);
        il->setContentsMargins(12, 10, 12, 10);
        il->setSpacing(12);
        thumbLbl_ = new QLabel;
        thumbLbl_->setFixedSize(160, 90);
        thumbLbl_->setAlignment(Qt::AlignCenter);
        thumbLbl_->setProperty("ptSubtleCard", true);
        auto *metaCol = new QVBoxLayout;
        metaTitle_ = new QLabel; QFont mf = metaTitle_->font(); mf.setBold(true); mf.setPointSize(mf.pointSize() + 1); metaTitle_->setFont(mf);
        metaDetails_ = new QLabel; metaDetails_->setProperty("ptMuted", true); metaDetails_->setWordWrap(true);
        metaCol->addWidget(metaTitle_);
        metaCol->addWidget(metaDetails_);
        metaCol->addStretch();
        fileList_ = new QListWidget;
        fileList_->setMaximumWidth(230);
        fileList_->setMaximumHeight(92);
        il->addWidget(thumbLbl_);
        il->addLayout(metaCol, 1);
        il->addWidget(fileList_);
        wl->addWidget(infoCard);

        // Tool Tabs
        tabs_ = new QTabWidget;

        // Tab 0: Transcode
        auto *t0 = new QWidget;
        auto *f0 = new QFormLayout(t0);
        f0->setContentsMargins(16, 14, 16, 14);
        f0->setSpacing(10);
        codecBox_ = new QComboBox;
        codecBox_->addItem("HEVC / H.265 (NVIDIA NVENC)", "hevc_nvenc");
        codecBox_->addItem("H.264 / AVC (NVIDIA NVENC)", "h264_nvenc");
        codecBox_->addItem("AV1 (NVIDIA NVENC)", "av1_nvenc");
        codecBox_->addItem("H.264 (CPU x264)", "libx264");
        codecBox_->addItem("HEVC / H.265 (CPU x265)", "libx265");
        auto *cqRow = new QHBoxLayout;
        cqSlider_ = new QSlider(Qt::Horizontal); cqSlider_->setRange(16, 36); cqSlider_->setValue(24);
        cqVal_ = new QLabel("24 (Balanced)");
        connect(cqSlider_, &QSlider::valueChanged, this, [this](int v) {
            cqVal_->setText(QString("%1 (%2)").arg(v).arg(v <= 20 ? "High" : v <= 26 ? "Balanced" : "Small"));
        });
        cqRow->addWidget(cqSlider_, 1); cqRow->addWidget(cqVal_);
        resBox_ = new QComboBox;
        resBox_->addItem(pt::tr("Оригінальна роздільність", "Original Resolution"), 0);
        resBox_->addItem("1080p (Full HD)", 1080);
        resBox_->addItem("720p (HD)", 720);
        resBox_->addItem("480p", 480);
        audioBox_ = new QComboBox;
        audioBox_->addItem(pt::tr("Копіювати без перекодування", "Copy original audio"), "copy");
        audioBox_->addItem("AAC 192 kbps", "aac");
        audioBox_->addItem(pt::tr("Без звуку (Mute)", "Remove audio (Mute)"), "mute");
        contBox_ = new QComboBox;
        contBox_->addItems({"MP4", "MKV"});
        f0->addRow(pt::tr("Кодек:", "Codec:"), codecBox_);
        f0->addRow(pt::tr("Якість (CQ / CRF):", "Quality (CQ / CRF):"), cqRow);
        f0->addRow(pt::tr("Роздільність:", "Scale:"), resBox_);
        f0->addRow(pt::tr("Аудіо:", "Audio:"), audioBox_);
        f0->addRow(pt::tr("Контейнер:", "Container:"), contBox_);
        tabs_->addTab(t0, QIcon::fromTheme("video-x-generic"), pt::tr("Перекодування", "Transcode"));

        // Tab 1: Trim & GIF
        auto *t1 = new QWidget;
        auto *f1 = new QFormLayout(t1);
        f1->setContentsMargins(16, 14, 16, 14);
        f1->setSpacing(10);
        auto *modeRow = new QHBoxLayout;
        cutRadio_ = new QRadioButton(pt::tr("Швидке обрізання (без втрат)", "Lossless Trim (MP4/MKV)"));
        gifRadio_ = new QRadioButton(pt::tr("Високоякісний GIF (2-pass palette)", "High-Quality Palette GIF"));
        gifRadio_->setChecked(true);
        modeRow->addWidget(cutRadio_); modeRow->addWidget(gifRadio_); modeRow->addStretch();
        startSpin_ = new QDoubleSpinBox; startSpin_->setRange(0, 86400); startSpin_->setSuffix(" s");
        lenSpin_ = new QDoubleSpinBox; lenSpin_->setRange(0.5, 3600); lenSpin_->setValue(6.0); lenSpin_->setSuffix(" s");
        gifFpsSpin_ = new QSpinBox; gifFpsSpin_->setRange(5, 30); gifFpsSpin_->setValue(15); gifFpsSpin_->setSuffix(" fps");
        gifWidthSpin_ = new QSpinBox; gifWidthSpin_->setRange(240, 1280); gifWidthSpin_->setSingleStep(40); gifWidthSpin_->setValue(640); gifWidthSpin_->setSuffix(" px");
        f1->addRow(pt::tr("Режим:", "Mode:"), modeRow);
        f1->addRow(pt::tr("Початок:", "Start Time:"), startSpin_);
        f1->addRow(pt::tr("Тривалість:", "Duration:"), lenSpin_);
        f1->addRow(pt::tr("GIF FPS:", "GIF FPS:"), gifFpsSpin_);
        f1->addRow(pt::tr("GIF Ширина:", "GIF Width:"), gifWidthSpin_);
        tabs_->addTab(t1, QIcon::fromTheme("edit-cut"), pt::tr("Обрізання / GIF", "Trim && GIF"));

        // Tab 2: Target Size
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(16, 14, 16, 14);
        l2->setSpacing(10);
        auto *presetChips = new QHBoxLayout;
        targetMbSpin_ = new QSpinBox; targetMbSpin_->setRange(2, 4000); targetMbSpin_->setValue(50); targetMbSpin_->setSuffix(" MB");
        for (const auto &[lbl, mb] : QList<QPair<QString, int>>{{"8 MB (Discord)", 8}, {"25 MB", 25}, {"50 MB (Telegram)", 50}, {"100 MB", 100}}) {
            auto *b = new QPushButton(lbl); b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, mb] { targetMbSpin_->setValue(mb); });
            presetChips->addWidget(b);
        }
        presetChips->addStretch();
        l2->addLayout(presetChips);
        auto *f2 = new QFormLayout;
        f2->addRow(pt::tr("Цільовий розмір:", "Target Size:"), targetMbSpin_);
        l2->addLayout(f2);
        l2->addStretch();
        tabs_->addTab(t2, QIcon::fromTheme("archive-insert"), pt::tr("Стиснути до розміру", "Target Size"));

        // Tab 3: Audio & Subtitles
        auto *t3 = new QWidget;
        auto *l3 = new QVBoxLayout(t3);
        l3->setContentsMargins(16, 12, 16, 12);
        l3->addWidget(new QLabel(pt::tr("Позначте доріжки для витягування без втрати якості:", "Check streams to extract losslessly:")));
        streamList_ = new QListWidget;
        l3->addWidget(streamList_, 1);
        tabs_->addTab(t3, QIcon::fromTheme("audio-x-generic"), pt::tr("Аудіо / Субтитри", "Audio && Subs"));

        // Tab 4: Contact Sheet
        auto *t4 = new QWidget;
        auto *f4 = new QFormLayout(t4);
        f4->setContentsMargins(16, 14, 16, 14);
        gridSpin_ = new QSpinBox; gridSpin_->setRange(2, 6); gridSpin_->setValue(4); gridSpin_->setSuffix(" × N");
        f4->addRow(pt::tr("Сітка кадрів:", "Grid Size:"), gridSpin_);
        tabs_->addTab(t4, QIcon::fromTheme("view-grid"), pt::tr("Аркуш кадрів", "Contact Sheet"));

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        wl->addWidget(tabs_, 1);

        // Progress + Log
        progBar_ = new QProgressBar;
        progBar_->setRange(0, 100);
        progBar_->setValue(0);
        progBar_->setFormat(pt::tr("Готово", "Ready"));
        wl->addWidget(progBar_);

        logBox_ = new QPlainTextEdit;
        logBox_->setReadOnly(true);
        logBox_->setMaximumHeight(95);
        wl->addWidget(logBox_);

        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        // Footer
        auto *footer = new QHBoxLayout;
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати в Dolphin", "Reveal Output"));
        revealBtn_->setEnabled(false);
        lookBtn_ = new QPushButton(QIcon::fromTheme("document-preview"), pt::tr("Quick Look", "Quick Look"));
        lookBtn_->setEnabled(false);
        cancelBtn_ = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Скасувати", "Cancel"));
        cancelBtn_->setEnabled(false);
        runBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), pt::tr("Запустити обробку", "Run FFmpeg"));
        runBtn_->setProperty("ptPrimary", true);
        footer->addWidget(revealBtn_);
        footer->addWidget(lookBtn_);
        footer->addStretch();
        footer->addWidget(cancelBtn_);
        footer->addWidget(runBtn_);
        root->addLayout(footer);

        connect(addBtn, &QPushButton::clicked, this, [this] {
            loadFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати відео", "Select Videos")));
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files_.clear(); fileList_->clear(); mainStack_->setCurrentIndex(0);
        });
        connect(fileList_, &QListWidget::currentRowChanged, this, [this] { inspectSelected(); });
        connect(runBtn_, &QPushButton::clicked, this, &VideoStudio::startJob);
        connect(cancelBtn_, &QPushButton::clicked, this, [this] { if (worker_) worker_->requestInterruption(); });
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastOut_); });
        connect(lookBtn_, &QPushButton::clicked, this, [this] {
            if (!lastOut_.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-look", {lastOut_});
        });

        loadFiles(initialFiles);
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        QStringList ps;
        for (const QUrl &u : e->mimeData()->urls()) if (u.isLocalFile()) ps << u.toLocalFile();
        loadFiles(ps);
        e->acceptProposedAction();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-video");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    int tab = 0;
    QStringList files;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--gif" || a == "--cut") tab = 1;
        else if (a == "--compress") tab = 2;
        else if (a == "--audio" || a == "--subs") tab = 3;
        else if (a == "--contact") tab = 4;
        else if (!a.startsWith("--")) files << a;
    }

    VideoStudio w(files, tab);
    w.show();
    return app.exec();
}

#include "main.moc"
