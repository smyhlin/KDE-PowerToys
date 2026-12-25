#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <unistd.h>
#include "../theme_i18n.h"

namespace {

constexpr qint64 kLimitBytes = 50000000;

class VideoWorker : public QThread {
    Q_OBJECT
public:
    QStringList files;
    QString action, codec;
    double offset = 0, length = 5;

signals:
    void message(const QString &text);

private:
    bool runCmd(const QString &prog, const QStringList &args, QByteArray &out, QString &err) {
        QProcess p;
        p.start(prog, args);
        if (!p.waitForStarted(5000)) {
            err = prog + ": failed to start";
            return false;
        }
        while (!p.waitForFinished(200)) {
            if (isInterruptionRequested()) {
                p.kill();
                p.waitForFinished(1000);
                err = "CANCELLED";
                return false;
            }
        }
        out = p.readAllStandardOutput();
        if (p.exitCode() != 0) {
            err = QString::fromUtf8(p.readAllStandardError()).right(1200).trimmed();
            if (err.isEmpty()) err = QString("%1 exited with %2").arg(prog).arg(p.exitCode());
            return false;
        }
        return true;
    }

    bool publish(const QString &tmpFile, const QFileInfo &srcInfo) {
        QFileInfo outInfo(tmpFile);
        if (!outInfo.exists() || outInfo.size() == 0) {
            emit message(pt::tr("Помилка: порожній результат.", "Error: empty output."));
            return false;
        }
        for (int n = 0; n < 10000; ++n) {
            const QString num = n ? QString(" (%1)").arg(n) : QString();
            const QString target = srcInfo.dir().filePath(
                QString("%1-%2%3.%4").arg(srcInfo.completeBaseName(), outInfo.completeBaseName(), num, outInfo.suffix()));
            if (::link(tmpFile.toLocal8Bit().constData(), target.toLocal8Bit().constData()) == 0) {
                emit message(pt::tr("Збережено: ", "Saved: ") + target);
                return true;
            }
            if (errno != EEXIST) {
                if (!QFileInfo::exists(target) && QFile::copy(tmpFile, target)) {
                    emit message(pt::tr("Збережено: ", "Saved: ") + target);
                    return true;
                }
            }
        }
        return false;
    }

    void processOne(const QString &sourcePath) {
        QFileInfo srcInfo(sourcePath);
        emit message(pt::tr("Обробка: ", "Processing: ") + sourcePath);
        QTemporaryDir tmp(srcInfo.dir().filePath(".pt-video-XXXXXX"));
        if (!tmp.isValid()) { emit message("Temp dir error"); return; }

        QByteArray probeOut;
        QString err;
        if (!runCmd("ffprobe", {"-v", "error", "-protocol_whitelist", "file",
                                "-show_entries", "format=duration:stream=index,codec_type,codec_name:stream_disposition=attached_pic",
                                "-of", "json", sourcePath}, probeOut, err)) {
            emit message(err == "CANCELLED" ? pt::tr("Скасовано.", "Cancelled.") : pt::tr("Помилка: ", "Error: ") + err);
            return;
        }

        const auto doc = QJsonDocument::fromJson(probeOut).object();
        const auto streams = doc["streams"].toArray();
        QList<QJsonObject> audio, subs;
        bool hasVideo = false;
        for (const auto &v : streams) {
            const auto s = v.toObject();
            const auto t = s["codec_type"].toString();
            if (t == "audio") audio << s;
            else if (t == "subtitle") subs << s;
            else if (t == "video" && !s["disposition"].toObject()["attached_pic"].toInt()) hasVideo = true;
        }

        auto encode = [&](const QStringList &opts) -> bool {
            QByteArray dummy;
            QStringList args{"-nostdin", "-v", "error", "-y", "-protocol_whitelist", "file", "-i", sourcePath};
            args << opts;
            if (!runCmd("ffmpeg", args, dummy, err)) {
                emit message(err == "CANCELLED" ? pt::tr("Скасовано.", "Cancelled.") : pt::tr("Помилка: ", "Error: ") + err);
                return false;
            }
            return true;
        };

        if (action == "audio" || action == "subs") {
            const auto &tracks = (action == "audio") ? audio : subs;
            if (tracks.isEmpty()) {
                emit message(action == "audio" ? pt::tr("Немає аудіодоріжок.", "No audio streams.")
                                               : pt::tr("Немає субтитрів.", "No subtitle streams."));
                return;
            }
            static const QHash<QString, QString> subExt{
                {"subrip", "srt"}, {"ass", "ass"}, {"webvtt", "vtt"},
                {"mov_text", "srt"}, {"hdmv_pgs_subtitle", "sup"}
            };
            for (const auto &s : tracks) {
                const QString cname = s["codec_name"].toString();
                const QString ext = (action == "audio") ? "mka" : subExt.value(cname, "mks");
                const QString out = tmp.filePath(QString("%1-%2.%3").arg(action).arg(s["index"].toInt()).arg(ext));
                if (!encode({"-map", QString("0:%1").arg(s["index"].toInt()), "-c", cname == "mov_text" ? "srt" : "copy", out})) return;
                publish(out, srcInfo);
            }
            return;
        }

        if (!hasVideo) { emit message(pt::tr("Немає відеодоріжки.", "No video stream.")); return; }
        const QString even = "pad=ceil(iw/2)*2:ceil(ih/2)*2,format=yuv420p";

        if (action == "nvenc") {
            const QString out = tmp.filePath(codec + ".mkv");
            if (encode({"-map", "0:V:0", "-map", "0:a?", "-vf", even, "-c:v", codec,
                        "-preset", "p5", "-cq", "23", "-b:v", "0", "-c:a", "copy", out}))
                publish(out, srcInfo);
        } else if (action == "gif") {
            const QString out = tmp.filePath("clip.gif");
            const QString vf = QString("trim=start=%1:duration=%2,setpts=PTS-STARTPTS,fps=12,"
                                       "scale='min(iw,640)':-1:flags=lanczos,split[a][b];[a]palettegen[p];[b][p]paletteuse")
                                   .arg(offset).arg(length);
            if (encode({"-map", "0:V:0", "-vf", vf, "-loop", "0", out}))
                publish(out, srcInfo);
        } else {
            const double dur = doc["format"].toObject()["duration"].toString().toDouble();
            if (!(dur > 0)) { emit message(pt::tr("Не вдалося визначити тривалість.", "Could not determine duration.")); return; }
            if (action == "sheet") {
                const QString out = tmp.filePath("sheet.jpg");
                const QString vf = QString("fps=16/%1:start_time=0:round=up,scale=320:-2,tile=4x4:padding=4:margin=4").arg(dur);
                if (encode({"-map", "0:V:0", "-vf", vf, "-frames:v", "1", "-q:v", "2", out}))
                    publish(out, srcInfo);
            } else {
                const QString out = tmp.filePath("50MB.mp4");
                qint64 rate = qMin<qint64>(8000000, qint64(kLimitBytes * 8.0 * 0.95 / dur) - (audio.isEmpty() ? 0 : 96000));
                const QStringList sound = audio.isEmpty() ? QStringList{} : QStringList{"-map", "0:a:0", "-c:a", "aac", "-ac", "2", "-b:a", "96k"};
                bool ok = false;
                for (int pass = 0; pass < 3; ++pass) {
                    if (rate < 32000) { emit message(pt::tr("Відео задовге для ліміту 50 МБ.", "Video too long for 50 MB limit.")); return; }
                    const QStringList base{"-map", "0:V:0", "-vf", even, "-c:v", "libx264", "-preset", "fast",
                                           "-b:v", QString::number(rate), "-passlogfile", tmp.filePath("stats")};
                    if (!encode(base + QStringList{"-pass", "1", "-an", "-f", "null", "/dev/null"})) return;
                    if (!encode(base + QStringList{"-pass", "2"} + sound + QStringList{"-movflags", "+faststart", out})) return;
                    const qint64 sz = QFileInfo(out).size();
                    if (sz <= kLimitBytes) { ok = true; break; }
                    rate -= qint64((sz - kLimitBytes * 0.97) * 8.0 / dur);
                }
                if (ok) publish(out, srcInfo);
                else emit message(pt::tr("Не вдалося вкластися в 50 МБ.", "Could not fit within 50 MB."));
            }
        }
    }

    void run() override {
        for (const auto &f : files) {
            if (isInterruptionRequested()) break;
            processOne(f);
        }
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QCommandLineParser parser;
    QCommandLineOption actOpt("action", "Action", "name", "nvenc");
    parser.addOption(actOpt);
    parser.addPositionalArgument("files", "Video files", "[files...]");
    parser.process(app);

    QWidget win;
    win.setWindowTitle(pt::tr("Відео · KDE PowerToys", "Video · KDE PowerToys"));
    win.resize(600, 380);
    auto *form = new QFormLayout(&win);
    QStringList files;
    for (const auto &f : parser.positionalArguments()) files << QFileInfo(f).absoluteFilePath();

    auto *pick = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати відео…", "Choose Videos…"));
    form->addRow(pick);

    auto *action = new QComboBox;
    action->addItem(pt::tr("Перекодувати через NVIDIA NVENC → MKV", "Transcode via NVIDIA NVENC → MKV"), "nvenc");
    action->addItem(pt::tr("Витягти всі аудіодоріжки без перекодування", "Extract all audio streams losslessly"), "audio");
    action->addItem(pt::tr("Витягти всі доріжки субтитрів", "Extract all subtitle streams"), "subs");
    action->addItem(pt::tr("Створити GIF · 12 кадрів/с", "Create GIF · 12 fps"), "gif");
    action->addItem(pt::tr("Стиснути до 50 МБ · MP4", "Compress to 50 MB · MP4"), "small");
    action->addItem(pt::tr("Створити аркуш кадрів · 4 × 4, JPEG", "Create 4×4 contact sheet · JPEG"), "sheet");
    action->setCurrentIndex(qMax(0, action->findData(parser.value(actOpt))));
    form->addRow(pt::tr("Дія", "Action"), action);

    auto *codec = new QComboBox;
    codec->addItems({"h264_nvenc", "hevc_nvenc", "av1_nvenc"});
    form->addRow(pt::tr("Кодек", "Codec"), codec);

    auto *startSpin = new QDoubleSpinBox; startSpin->setRange(0, 86400);
    auto *lenSpin = new QDoubleSpinBox; lenSpin->setRange(0.1, 60); lenSpin->setValue(5);
    form->addRow(pt::tr("Початок, с", "Start, s"), startSpin);
    form->addRow(pt::tr("Тривалість, с", "Duration, s"), lenSpin);

    auto *log = new QPlainTextEdit; log->setReadOnly(true);
    form->addRow(log);

    auto *go = new QPushButton(QIcon::fromTheme("media-playback-start"),
                               pt::tr("Зберегти поруч з оригіналами", "Save Next to Originals"));
    form->addRow(go);

    auto updateRows = [&] {
        const auto k = action->currentData().toString();
        form->setRowVisible(codec, k == "nvenc");
        form->setRowVisible(startSpin, k == "gif");
        form->setRowVisible(lenSpin, k == "gif");
    };
    auto updateFiles = [&] {
        log->setPlainText(files.join('\n'));
        go->setEnabled(!files.isEmpty());
    };
    QObject::connect(action, &QComboBox::currentIndexChanged, &win, updateRows);
    QObject::connect(pick, &QPushButton::clicked, &win, [&] {
        const auto chosen = QFileDialog::getOpenFileNames(&win, pt::tr("Виберіть відео", "Choose Videos"));
        if (!chosen.isEmpty()) { files = chosen; updateFiles(); }
    });

    VideoWorker *worker = nullptr;
    QObject::connect(go, &QPushButton::clicked, &win, [&] {
        if (worker) { worker->requestInterruption(); go->setEnabled(false); return; }
        worker = new VideoWorker;
        worker->files = files;
        worker->action = action->currentData().toString();
        worker->codec = codec->currentText();
        worker->offset = startSpin->value();
        worker->length = lenSpin->value();
        QObject::connect(worker, &VideoWorker::message, log, &QPlainTextEdit::appendPlainText);
        QObject::connect(worker, &QThread::finished, &win, [&] {
            worker->deleteLater();
            worker = nullptr;
            for (QWidget *w : std::initializer_list<QWidget *>{pick, action, codec, startSpin, lenSpin}) w->setEnabled(true);
            go->setText(pt::tr("Зберегти поруч з оригіналами", "Save Next to Originals"));
            go->setEnabled(true);
        });
        for (QWidget *w : std::initializer_list<QWidget *>{pick, action, codec, startSpin, lenSpin}) w->setEnabled(false);
        go->setText(pt::tr("Скасувати", "Cancel"));
        worker->start();
    });

    updateRows();
    updateFiles();
    win.show();
    return app.exec();
}

#include "main.moc"
