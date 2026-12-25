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
    QImage thumb; // thread-safe QImage (never QPixmap off GUI thread)
};

QString fmtDuration(double sec) {
    const int s = qMax(0, int(sec));
    const int h = s / 3600, m = (s % 3600) / 60, r = s % 60;
    return h > 0 ? QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'))
                 : QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'));
}

QSet<QString> availableVideoEncoders() {
    static QSet<QString> cached;
    static bool loaded = false;
    if (loaded) return cached;
    loaded = true;
    QProcess p;
    p.start("ffmpeg", {"-hide_banner", "-encoders"});
    if (p.waitForFinished(4000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
        const auto lines = QString::fromUtf8(p.readAllStandardOutput()).split('\n');
        for (const QString &l : lines) {
            const QString t = l.trimmed();
            if (t.startsWith('V')) {
                const QStringList parts = t.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
                if (parts.size() >= 2) cached.insert(parts[1]);
            }
        }
    }
    return cached;
}

bool mp4IncompatibleAudio(const QString &codec) {
    const QString c = codec.toLower();
    return c == "vorbis" || c == "flac" || c == "dts" || c == "truehd" || c.startsWith("pcm_");
}

MediaInfo probeMedia(const QString &path, bool wantThumb = true) {
    MediaInfo info;
    QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return info;
    info.size = fi.size();

    QProcess p;
    p.start("ffprobe", {"-v", "error", "-show_entries",
                        "format=duration:stream=index,codec_type,codec_name,width,height,r_frame_rate:stream_tags=language,title:stream_disposition=attached_pic",
                        "-of", "json", fi.absoluteFilePath()});
    if (!p.waitForFinished(6000)) { p.kill(); p.waitForFinished(500); return info; }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return info;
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

    if (wantThumb && info.width > 0) {
        QTemporaryFile tmp(QDir::tempPath() + "/pt-vthumb-XXXXXX.jpg");
        if (tmp.open()) {
            const QString tmpName = tmp.fileName();
            tmp.close();
            QProcess tp;
            const double seek = info.duration > 3.0 ? qMin(3.0, info.duration * 0.15) : 0.0;
            tp.start("ffmpeg", {"-nostdin", "-y", "-v", "error", "-ss", QString::number(seek, 'f', 2),
                                "-i", fi.absoluteFilePath(), "-map", "0:V:0", "-frames:v", "1", "-vf", "scale=240:-2", tmpName});
            if (!tp.waitForFinished(5000)) { tp.kill(); tp.waitForFinished(500); }
            else if (tp.exitStatus() == QProcess::NormalExit && tp.exitCode() == 0) {
                info.thumb.load(tmpName);
            }
        }
    }
    return info;
}

struct VideoJob {
    QStringList files;
    QString mode; // transcode, cut, gif, compress, streams, contact
    QString codec = "hevc_nvenc";
    int cq = 24;
    int maxHeight = 0;
    QString audioMode = "copy";
    QString container = "mp4";
    double startSec = 0.0, lenSec = 6.0;
    int gifFps = 15, gifWidth = 640;
    int targetMB = 50;
    int gridN = 4;
    QList<int> selectedAudio;
    QList<int> selectedSubs;
    bool extractAllInBatch = false;
};

class VideoWorker : public QThread {
    Q_OBJECT
public:
    VideoJob job;
    QString lastOut;
signals:
    void logLine(const QString &line);
    void progressPct(int pct, const QString &label);

private:
    bool runFfmpeg(const QStringList &args, double totalSec, QString &err, int basePct = 0, int spanPct = 100) {
        QProcess p;
        QStringList full = {"-nostdin", "-y", "-v", "error", "-progress", "pipe:1"};
        full << args;
        p.start("ffmpeg", full);
        if (!p.waitForStarted(5000)) { err = "ffmpeg failed to start (" + p.errorString() + ")"; return false; }

        QByteArray outBuf;
        QByteArray errBuf;
        while (p.state() != QProcess::NotRunning) {
            if (isInterruptionRequested()) {
                p.kill();
                p.waitForFinished(1000);
                err = "CANCELLED";
                return false;
            }
            p.waitForReadyRead(120);
            // Continuously drain BOTH stdout and stderr to prevent 64 KB pipe deadlocks
            outBuf += p.readAllStandardOutput();
            errBuf += p.readAllStandardError();
            if (errBuf.size() > 8192) errBuf = errBuf.right(4096);
            while (outBuf.contains('\n')) {
                const int nl = outBuf.indexOf('\n');
                const QString line = QString::fromUtf8(outBuf.left(nl)).trimmed();
                outBuf.remove(0, nl + 1);
                if (line.startsWith("out_time_us=") && totalSec > 0.1) {
                    const double cur = line.mid(12).toDouble() / 1e6;
                    const int local = qBound(0, int(cur * 100.0 / totalSec), 99);
                    const int pct = qBound(0, basePct + (local * spanPct) / 100, 99);
                    emit progressPct(pct, QString("%1 / %2 (%3%)").arg(fmtDuration(cur), fmtDuration(totalSec)).arg(pct));
                }
            }
        }
        errBuf += p.readAllStandardError();
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            err = QString::fromUtf8(errBuf).right(1200).trimmed();
            if (err.isEmpty()) err = QString("ffmpeg exited abnormally (code %1)").arg(p.exitCode());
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
        lastOut.clear();
        for (int i = 0; i < job.files.size(); ++i) {
            if (isInterruptionRequested()) break;
            const QString srcPath = QFileInfo(job.files[i]).absoluteFilePath();
            QFileInfo fi(srcPath);
            emit logLine(pt::tr("▶ Обробка: ", "▶ Processing: ") + fi.fileName());
            const MediaInfo mi = probeMedia(srcPath, false);
            QString err;

            if (job.mode == "transcode") {
                QString codec = job.codec;
                const auto encs = availableVideoEncoders();
                if (!encs.isEmpty() && !encs.contains(codec)) {
                    codec = codec.contains("264") ? "libx264" : "libx265";
                    emit logLine(pt::tr("⚠ Кодек %1 недоступний — перехід на CPU %2", "⚠ %1 unavailable — falling back to CPU %2").arg(job.codec, codec));
                }
                auto buildTranscodeArgs = [&](const QString &useCodec, const QString &dst) {
                    QStringList a{"-i", srcPath, "-map", "0:V:0", "-map", "0:a?", "-c:v", useCodec, "-pix_fmt", "yuv420p"};
                    if (useCodec.endsWith("_nvenc")) {
                        a << "-preset" << "p5" << "-rc" << "vbr" << "-cq" << QString::number(job.cq) << "-b:v" << "0";
                    } else {
                        a << "-preset" << "medium" << "-crf" << QString::number(job.cq);
                    }
                    if (job.maxHeight > 0) {
                        a << "-vf" << QString("scale=-2:'trunc(min(ih,%1)/2)*2'").arg(job.maxHeight);
                    } else {
                        a << "-vf" << "scale='trunc(iw/2)*2:trunc(ih/2)*2'";
                    }
                    QString effAudio = job.audioMode;
                    if (effAudio == "copy" && job.container == "mp4" && !mi.audio.isEmpty() &&
                        mp4IncompatibleAudio(mi.audio.first().codec)) {
                        effAudio = "aac";
                    }
                    if (effAudio == "mute") a << "-an";
                    else if (effAudio == "aac") a << "-c:a" << "aac" << "-b:a" << "192k";
                    else a << "-c:a" << "copy";
                    if (job.container == "mp4") a << "-movflags" << "+faststart";
                    a << dst;
                    return a;
                };
                QString dst = uniqueTarget(fi, codec, job.container);
                if (runFfmpeg(buildTranscodeArgs(codec, dst), mi.duration, err)) {
                    lastOut = dst; emit logLine("✓ " + dst);
                } else if (codec.endsWith("_nvenc") && err != "CANCELLED") {
                    QFile::remove(dst);
                    const QString cpuCodec = codec.contains("264") ? "libx264" : "libx265";
                    emit logLine(pt::tr("⚠ NVENC не запустився (%1) — повтор на CPU %2…", "⚠ NVENC failed (%1) — retrying with CPU %2…").arg(err.left(100), cpuCodec));
                    dst = uniqueTarget(fi, cpuCodec, job.container);
                    err.clear();
                    if (runFfmpeg(buildTranscodeArgs(cpuCodec, dst), mi.duration, err)) {
                        lastOut = dst; emit logLine("✓ " + dst);
                    } else { QFile::remove(dst); emit logLine("✗ " + err); }
                } else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "cut") {
                const QString dst = uniqueTarget(fi, "trim", fi.suffix().isEmpty() ? "mp4" : fi.suffix());
                QStringList a{"-ss", QString::number(job.startSec, 'f', 2), "-i", srcPath,
                              "-t", QString::number(job.lenSec, 'f', 2), "-map", "0:V:0", "-map", "0:a?",
                              "-c", "copy", "-avoid_negative_ts", "make_zero", dst};
                if (runFfmpeg(a, job.lenSec, err)) { lastOut = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "gif") {
                const QString dst = uniqueTarget(fi, "clip", "gif");
                QTemporaryFile pal(QDir::tempPath() + "/pt-gifpal-XXXXXX.png");
                if (!pal.open()) { emit logLine("✗ Failed to create temp palette"); continue; }
                const QString palPath = pal.fileName();
                pal.close();
                const QString scaleVf = QString("fps=%1,scale=%2:-1:flags=lanczos").arg(job.gifFps).arg(job.gifWidth);
                QStringList p1{"-ss", QString::number(job.startSec, 'f', 2), "-t", QString::number(job.lenSec, 'f', 2),
                               "-i", srcPath, "-vf", scaleVf + ",palettegen=stats_mode=diff", palPath};
                QStringList p2{"-ss", QString::number(job.startSec, 'f', 2), "-t", QString::number(job.lenSec, 'f', 2),
                               "-i", srcPath, "-i", palPath, "-lavfi", scaleVf + " [x]; [x][1:v] paletteuse=dither=bayer:bayer_scale=3", dst};
                if (runFfmpeg(p1, job.lenSec, err, 0, 45) && runFfmpeg(p2, job.lenSec, err, 45, 55)) {
                    lastOut = dst; emit logLine("✓ " + dst + " (" + pt::formatBytes(QFileInfo(dst).size()) + ")");
                } else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "compress") {
                if (mi.duration <= 0.1) {
                    emit logLine(pt::tr("✗ Не вдалося визначити тривалість відео — стиснення до розміру неможливе.",
                                        "✗ Unknown video duration — cannot compute target bitrate."));
                    continue;
                }
                const qint64 targetBits = qint64(job.targetMB) * 1000LL * 1000LL * 8LL;
                const double totalKbps = (targetBits * 0.92) / mi.duration / 1000.0;
                const int audioKbps = mi.audio.isEmpty() ? 0 : (totalKbps < 300 ? 48 : totalKbps < 600 ? 64 : 96);
                const int videoKbps = qMax(80, int(totalKbps) - audioKbps);
                if (totalKbps - audioKbps < 80) {
                    emit logLine(pt::tr("⚠ Відео дуже довге для %1 MB — використано мінімальний бітрейт 80 kbps.",
                                        "⚠ Video is very long for %1 MB — clamping to minimum 80 kbps.").arg(job.targetMB));
                }
                const QString dst = uniqueTarget(fi, QString("%1mb").arg(job.targetMB), "mp4");
                QTemporaryDir passDir(QDir::tempPath() + "/pt-2pass-XXXXXX");
                const QString passLog = passDir.filePath("ffmpeg2pass");
                QStringList p1{"-i", srcPath, "-map", "0:V:0", "-c:v", "libx264", "-pix_fmt", "yuv420p",
                               "-vf", "scale='trunc(iw/2)*2:trunc(ih/2)*2'",
                               "-b:v", QString("%1k").arg(videoKbps), "-pass", "1", "-passlogfile", passLog,
                               "-preset", "medium", "-an", "-f", "null", "/dev/null"};
                QStringList p2{"-i", srcPath, "-map", "0:V:0", "-map", "0:a?", "-c:v", "libx264", "-pix_fmt", "yuv420p",
                               "-vf", "scale='trunc(iw/2)*2:trunc(ih/2)*2'",
                               "-b:v", QString("%1k").arg(videoKbps), "-pass", "2", "-passlogfile", passLog,
                               "-preset", "medium", "-movflags", "+faststart"};
                if (audioKbps > 0) p2 << "-c:a" << "aac" << "-b:a" << QString("%1k").arg(audioKbps);
                else p2 << "-an";
                p2 << dst;
                if (runFfmpeg(p1, mi.duration, err, 0, 45) && runFfmpeg(p2, mi.duration, err, 45, 55)) {
                    lastOut = dst; emit logLine("✓ " + dst + " (" + pt::formatBytes(QFileInfo(dst).size()) + ")");
                } else { QFile::remove(dst); emit logLine("✗ " + err); }
            } else if (job.mode == "streams") {
                static const QHash<QString, QString> subExt{
                    {"subrip", "srt"}, {"ass", "ass"}, {"webvtt", "vtt"}, {"mov_text", "srt"}, {"hdmv_pgs_subtitle", "sup"}
                };
                int extracted = 0;
                for (const auto &s : mi.audio) {
                    if (!job.extractAllInBatch && !job.selectedAudio.contains(s.index)) continue;
                    const QString ext = (s.codec == "aac" ? "m4a" : s.codec == "opus" ? "opus" : s.codec == "flac" ? "flac" : s.codec == "mp3" ? "mp3" : "mka");
                    const QString tag = QString("audio-%1%2").arg(s.index).arg(s.lang.isEmpty() ? QString() : ("-" + s.lang));
                    const QString dst = uniqueTarget(fi, tag, ext);
                    QStringList a{"-i", srcPath, "-map", QString("0:%1").arg(s.index), "-vn", "-sn", "-c:a", "copy", dst};
                    if (runFfmpeg(a, mi.duration, err)) { lastOut = dst; ++extracted; emit logLine("✓ " + dst); }
                    else { QFile::remove(dst); emit logLine("✗ " + err); }
                }
                for (const auto &s : mi.subs) {
                    if (!job.extractAllInBatch && !job.selectedSubs.contains(s.index)) continue;
                    const QString ext = subExt.value(s.codec, "mks");
                    const QString tag = QString("sub-%1%2").arg(s.index).arg(s.lang.isEmpty() ? QString() : ("-" + s.lang));
                    const QString dst = uniqueTarget(fi, tag, ext);
                    // mov_text cannot be stream-copied into .srt; transcode to srt cleanly
                    const QString subCodec = (s.codec == "mov_text") ? QStringLiteral("srt") : QStringLiteral("copy");
                    QStringList a{"-i", srcPath, "-map", QString("0:%1").arg(s.index), "-vn", "-an", "-c:s", subCodec, dst};
                    if (runFfmpeg(a, mi.duration, err)) { lastOut = dst; ++extracted; emit logLine("✓ " + dst); }
                    else { QFile::remove(dst); emit logLine("✗ " + err); }
                }
                if (extracted == 0) {
                    emit logLine(pt::tr("⚠ Доріжок для витягування не знайдено.", "⚠ No matching streams found to extract."));
                }
            } else if (job.mode == "contact") {
                if (mi.duration <= 0.1) {
                    emit logLine(pt::tr("✗ Невідома тривалість відео — неможливо побудувати сітку.", "✗ Unknown duration — cannot build contact sheet."));
                    continue;
                }
                const int n = qBound(2, job.gridN, 6);
                const int frames = n * n;
                const QString dst = uniqueTarget(fi, QString("sheet-%1x%1").arg(n), "jpg");
                const QString vf = QString("fps=%1/%2,scale=360:-2,tile=%3x%3")
                                       .arg(frames).arg(QString::number(mi.duration, 'f', 3)).arg(n);
                QStringList a{"-i", srcPath, "-map", "0:V:0", "-vf", vf, "-frames:v", "1", "-q:v", "2", dst};
                if (runFfmpeg(a, mi.duration, err)) { lastOut = dst; emit logLine("✓ " + dst); }
                else { QFile::remove(dst); emit logLine("✗ " + err); }
            }
        }
        emit progressPct(100, pt::tr("Завершено", "Completed"));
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
    QPushButton *addBtn_ = nullptr, *clearBtn_ = nullptr;
    QPushButton *runBtn_ = nullptr, *cancelBtn_ = nullptr, *revealBtn_ = nullptr, *lookBtn_ = nullptr;

    void loadFiles(const QStringList &paths) {
        if (worker_) return;
        for (const QString &raw : paths) {
            const QFileInfo fi(raw);
            const QString p = fi.absoluteFilePath();
            if (fi.isFile() && !files_.contains(p)) {
                files_ << p;
                fileList_->addItem(fi.fileName());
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
        curInfo_ = probeMedia(path, true);
        metaTitle_->setText(QFileInfo(path).fileName());
        if (!curInfo_.thumb.isNull())
            thumbLbl_->setPixmap(QPixmap::fromImage(curInfo_.thumb).scaled(160, 90, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        else
            thumbLbl_->setPixmap(QIcon::fromTheme("video-x-generic").pixmap(48, 48));
        metaDetails_->setText(QString("%1×%2 · %3 · %4 · %5 · %6  |  Audio: %7 · Subs: %8")
                                  .arg(QString::number(curInfo_.width), QString::number(curInfo_.height),
                                       curInfo_.vcodec, curInfo_.fps, fmtDuration(curInfo_.duration),
                                       pt::formatBytes(curInfo_.size),
                                       QString::number(curInfo_.audio.size()), QString::number(curInfo_.subs.size())));
        if (curInfo_.duration > 0) {
            startSpin_->setMaximum(qMax(0.0, curInfo_.duration - 0.5));
            lenSpin_->setMaximum(qMax(1.0, curInfo_.duration));
        }
        streamList_->clear();
        for (const auto &s : curInfo_.audio) {
            auto *si = new QListWidgetItem(QIcon::fromTheme("audio-x-generic"),
                QString("[Audio #%1] %2  %3  %4").arg(QString::number(s.index), s.codec.toUpper(), s.lang, s.title));
            si->setCheckState(Qt::Checked);
            si->setData(Qt::UserRole, s.index);
            si->setData(Qt::UserRole + 1, "audio");
            streamList_->addItem(si);
        }
        for (const auto &s : curInfo_.subs) {
            auto *si = new QListWidgetItem(QIcon::fromTheme("text-x-generic"),
                QString("[Subtitle #%1] %2  %3  %4").arg(QString::number(s.index), s.codec.toUpper(), s.lang, s.title));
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
            j.mode = "streams";
            for (int i = 0; i < streamList_->count(); ++i) {
                auto *it = streamList_->item(i);
                if (it->checkState() != Qt::Checked) continue;
                if (it->data(Qt::UserRole + 1).toString() == "audio") j.selectedAudio << it->data(Qt::UserRole).toInt();
                else j.selectedSubs << it->data(Qt::UserRole).toInt();
            }
            if (j.selectedAudio.isEmpty() && j.selectedSubs.isEmpty()) {
                logBox_->appendPlainText(pt::tr("⚠ Позначте хоча б одну аудіо- або субтитр-доріжку.", "⚠ Check at least one audio or subtitle stream."));
                return;
            }
            j.extractAllInBatch = (files_.size() > 1);
        } else {
            j.mode = "contact";
            j.gridN = gridSpin_->value();
        }

        progBar_->setValue(0);
        progBar_->setFormat(pt::tr("Запуск FFmpeg…", "Starting FFmpeg…"));
        runBtn_->setEnabled(false);
        addBtn_->setEnabled(false);
        clearBtn_->setEnabled(false);
        cancelBtn_->setEnabled(true);
        revealBtn_->setEnabled(false);
        lookBtn_->setEnabled(false);

        worker_ = new VideoWorker;
        worker_->job = j;
        connect(worker_, &VideoWorker::logLine, this, [this](const QString &l) { logBox_->appendPlainText(l); });
        connect(worker_, &VideoWorker::progressPct, this, [this](int pct, const QString &txt) {
            progBar_->setValue(pct); progBar_->setFormat(txt);
        });
        // Connect cleanup strictly to QThread::finished so deleteLater never races with run() unwinding
        connect(worker_, &QThread::finished, this, [this] {
            if (!worker_) return;
            lastOut_ = worker_->lastOut;
            runBtn_->setEnabled(true);
            addBtn_->setEnabled(true);
            clearBtn_->setEnabled(true);
            cancelBtn_->setEnabled(false);
            revealBtn_->setEnabled(!lastOut_.isEmpty());
            lookBtn_->setEnabled(!lastOut_.isEmpty());
            worker_->deleteLater();
            worker_ = nullptr;
        });
        worker_->start();
    }

public:
    VideoStudio(const QStringList &initialFiles, int initialTab, bool preferCut) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Відеостудія (NVENC / FFmpeg) · KDE PowerToys", "Video Studio (NVENC / FFmpeg) · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("video-x-generic"));
        resize(960, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        addBtn_ = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати відео…", "Add Video…"));
        clearBtn_ = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "video-x-generic",
            pt::tr("Відеостудія (NVENC / FFmpeg)", "Video Studio (NVENC / FFmpeg)"),
            pt::tr("Апаратне перекодування NVENC, обрізання, GIF із палітрою, стиснення до розміру, витягування доріжок і аркуші кадрів",
                   "Hardware NVENC transcoding, lossless trim, palette GIFs, target-size compression, audio/subtitle extraction & contact sheets"),
            {addBtn_, clearBtn_}));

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

        auto *infoCard = pt::makeCard();
        auto *il = new QHBoxLayout(infoCard);
        il->setContentsMargins(12, 10, 12, 10);
        il->setSpacing(12);
        thumbLbl_ = new QLabel;
        thumbLbl_->setFixedSize(160, 90);
        thumbLbl_->setAlignment(Qt::AlignCenter);
        thumbLbl_->setProperty("ptSubtleCard", true);
        auto *metaCol = new QVBoxLayout;
        metaTitle_ = new QLabel; metaTitle_->setProperty("ptSection", true);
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
        if (preferCut) cutRadio_->setChecked(true); else gifRadio_->setChecked(true);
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

        connect(addBtn_, &QPushButton::clicked, this, [this] {
            loadFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати відео", "Select Videos")));
        });
        connect(clearBtn_, &QPushButton::clicked, this, [this] {
            if (worker_) return;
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

    ~VideoStudio() override {
        if (worker_) {
            worker_->disconnect(this);
            worker_->requestInterruption();
            worker_->wait(5000);
            delete worker_;
            worker_ = nullptr;
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (worker_) {
            worker_->requestInterruption();
            worker_->wait(5000);
        }
        QWidget::closeEvent(e);
    }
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
    bool preferCut = false;
    bool endOpts = false;
    QStringList files;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOpts && a == "--") { endOpts = true; continue; }
        if (!endOpts && a == "--action" && i + 1 < argc) {
            const QString act = QString::fromLocal8Bit(argv[++i]).toLower();
            if (act == "nvenc" || act == "transcode") tab = 0;
            else if (act == "gif") { tab = 1; preferCut = false; }
            else if (act == "cut" || act == "trim") { tab = 1; preferCut = true; }
            else if (act == "small" || act == "compress") tab = 2;
            else if (act == "audio" || act == "subs") tab = 3;
            else if (act == "sheet" || act == "contact") tab = 4;
            continue;
        }
        if (!endOpts && a == "--gif") { tab = 1; preferCut = false; }
        else if (!endOpts && a == "--cut") { tab = 1; preferCut = true; }
        else if (!endOpts && a == "--compress") tab = 2;
        else if (!endOpts && (a == "--audio" || a == "--subs")) tab = 3;
        else if (!endOpts && a == "--contact") tab = 4;
        else if (endOpts || !a.startsWith("--")) files << a;
    }

    VideoStudio w(files, tab, preferCut);
    w.show();
    return app.exec();
}

#include "main.moc"
