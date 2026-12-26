#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <utility>
#include "../ui_kit.h"

namespace {

struct MediaStream {
    int index = 0;
    QString type, codec, lang, title;
    bool operator==(const MediaStream &) const = default;
};

struct MediaInfo {
    QString error;
    double duration = 0.0;
    int width = 0, height = 0;
    QString vcodec, fps;
    qint64 size = 0;
    int videoCount = 0, audioCount = 0, attachments = 0, other = 0;
    QList<MediaStream> tracks;
    QImage thumb; // thread-safe QImage (never QPixmap off GUI thread)
};

QString fmtDuration(double sec) {
    const int s = int(qBound(0.0, sec, double(INT_MAX)));
    const int h = s / 3600, m = (s % 3600) / 60, r = s % 60;
    return h > 0 ? QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'))
                 : QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(r, 2, 10, QChar('0'));
}

// Both the inspector and the batch worker run these processes off the GUI thread.
bool waitForProbe(QProcess &process, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (process.state() != QProcess::NotRunning) {
        if (QThread::currentThread()->isInterruptionRequested() || timer.hasExpired(timeoutMs)) {
            process.kill();
            process.waitForFinished(-1);
            return false;
        }
        process.waitForFinished(100);
    }
    return process.error() != QProcess::FailedToStart &&
           process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

MediaInfo probeMedia(const QString &path, bool wantThumb) {
    MediaInfo info;
    const QFileInfo fi(path);
    if (!fi.isFile()) {
        info.error = pt::tr("Файл недоступний.", "File unavailable.");
        return info;
    }
    info.size = fi.size();

    QProcess p;
    p.start("ffprobe", {"-v", "error", "-show_entries",
                        "format=duration:stream=index,codec_type,codec_name,width,height,r_frame_rate:stream_tags=language,title:stream_disposition=attached_pic,timed_thumbnails,still_image",
                        "-of", "json", path});
    if (!waitForProbe(p, 6000)) {
        QString detail = QString::fromUtf8(p.readAllStandardError()).trimmed().right(600);
        if (detail.isEmpty()) detail = p.errorString();
        info.error = pt::tr("Помилка ffprobe: %1", "ffprobe failed: %1").arg(detail);
        return info;
    }
    const auto root = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
    info.duration = root["format"].toObject()["duration"].toString().toDouble();
    if (!std::isfinite(info.duration) || info.duration < 0) info.duration = 0;
    for (const auto &v : root["streams"].toArray()) {
        const auto s = v.toObject();
        const QString t = s["codec_type"].toString();
        const auto disposition = s["disposition"].toObject();
        if (t == "video" && !disposition["attached_pic"].toInt() &&
            !disposition["timed_thumbnails"].toInt() && !disposition["still_image"].toInt()) {
            if (++info.videoCount != 1) continue;
            info.width = s["width"].toInt();
            info.height = s["height"].toInt();
            info.vcodec = s["codec_name"].toString().toUpper();
            const QString fr = s["r_frame_rate"].toString();
            const double b = fr.section('/', 1, 1).toDouble();
            if (b > 0) info.fps = QString::number(fr.section('/', 0, 0).toDouble() / b, 'f', 1) + " fps";
        } else if (t == "audio" || t == "subtitle") {
            const auto tags = s["tags"].toObject();
            info.tracks.append({s["index"].toInt(), t, s["codec_name"].toString(),
                                tags["language"].toString(), tags["title"].toString()});
            if (t == "audio") ++info.audioCount;
        } else if (t == "attachment") {
            ++info.attachments;
        } else {
            ++info.other;
        }
    }
    if (!info.videoCount && info.tracks.isEmpty())
        info.error = pt::tr("Немає відео, аудіо чи субтитрів.", "No video, audio or subtitle streams.");

    if (wantThumb && info.videoCount && !QThread::currentThread()->isInterruptionRequested()) {
        QProcess tp;
        const double seek = info.duration > 3.0 ? qMin(3.0, info.duration * 0.15) : 0.0;
        tp.start("ffmpeg", {"-nostdin", "-n", "-v", "error", "-ss", QString::number(seek, 'f', 2),
                            "-i", path, "-map", "0:V:0", "-frames:v", "1",
                            "-vf", "scale=240:160:force_original_aspect_ratio=decrease",
                            "-c:v", "mjpeg", "-f", "image2pipe", "pipe:1"});
        if (waitForProbe(tp, 5000)) info.thumb.loadFromData(tp.readAllStandardOutput(), "JPG");
    }
    return info;
}

class MediaProbe : public QThread {
public:
    explicit MediaProbe(const QString &path, QObject *parent) : QThread(parent), path_(path) {}
    MediaInfo info;
private:
    QString path_;
    void run() override { info = probeMedia(path_, true); }
};

enum class StreamScope { Checked, Audio, Subtitles, All };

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
    QHash<QString, QList<MediaStream>> selected;
    StreamScope scope = StreamScope::Checked;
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
    int fileIndex_ = 0, streamIndex_ = 0, streamCount_ = 1, outputs_ = 0;

    bool runFfmpeg(QStringList args, double totalSec, QString &err, int basePct = 0, int spanPct = 100) {
        if (isInterruptionRequested()) return false;
        QProcess p;
        args = QStringList{"-nostdin", "-n", "-v", "error", "-abort_on", "empty_output", "-progress", "pipe:1"} + args;
        p.start("ffmpeg", args);

        QByteArray outBuf, errBuf;
        while (p.state() != QProcess::NotRunning) {
            if (isInterruptionRequested()) {
                p.kill();
                p.waitForFinished(-1);
                return false;
            }
            p.waitForReadyRead(100);
            outBuf += p.readAllStandardOutput();
            errBuf += p.readAllStandardError();
            if (errBuf.size() > 8192) errBuf = errBuf.right(4096);
            qsizetype nl;
            while ((nl = outBuf.indexOf('\n')) >= 0) {
                const QByteArray line = outBuf.left(nl);
                outBuf.remove(0, nl + 1);
                if (!line.startsWith("out_time_us=") || totalSec <= 0) continue;
                const double cur = line.mid(12).toLongLong() / 1e6;
                const double local = (basePct + spanPct * qBound(0.0, cur / totalSec, 1.0)) / 100.0;
                const double done = fileIndex_ + (streamIndex_ + local) / streamCount_;
                const int pct = qMin(99, int(100.0 * done / job.files.size()));
                emit progressPct(pct, QString("%1 / %2 (%3%)").arg(fmtDuration(cur), fmtDuration(totalSec)).arg(pct));
            }
        }
        if (isInterruptionRequested()) return false;
        if (p.error() == QProcess::FailedToStart) {
            err = pt::tr("Не вдалося запустити FFmpeg: %1", "Could not start FFmpeg: %1").arg(p.errorString());
            return false;
        }
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            errBuf += p.readAllStandardError();
            err = QString::fromUtf8(errBuf).right(1200).trimmed();
            if (err.isEmpty()) err = pt::tr("Помилка FFmpeg (код %1)", "FFmpeg failed (code %1)").arg(p.exitCode());
            return false;
        }
        return true;
    }

    // FFmpeg writes only inside a private directory on the destination filesystem.
    // The no-replace operation claims the final name and publishes the complete file atomically.
    bool publish(const QFileInfo &src, const QString &tag, const QString &temp, QString &err, qint64 limit = 0) {
        const QFileInfo staged(temp);
        const qint64 size = staged.size();
        if (!staged.isFile() || !size) {
            err = pt::tr("FFmpeg не створив непорожній файл.", "FFmpeg produced no non-empty output.");
            return false;
        }
        if (limit && size > limit) {
            err = pt::tr("Перевищено цільовий розмір (%1 > %2 байт). Файл не збережено. Збільште ліміт.",
                         "Target exceeded (%1 > %2 bytes). Output not saved. Increase the size limit.").arg(size).arg(limit);
            return false;
        }
        const QByteArray from = QFile::encodeName(temp);
        const QString base = src.dir().filePath(src.completeBaseName() + "-" + tag);
        for (int n = 0; n < 10000; ++n) {
            if (isInterruptionRequested()) return false;
            const QString dst = base + (n ? QString(" (%1)").arg(n) : QString()) + "." + staged.suffix();
            const QByteArray to = QFile::encodeName(dst);
            int result = ::renameat2(AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE);
            if (result != 0 && (errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP))
                result = ::link(from.constData(), to.constData());
            if (!result) {
                lastOut = dst;
                ++outputs_;
                emit logLine("✓ " + dst + " (" + pt::formatBytes(size) + ")");
                return true;
            }
            const int code = errno;
            if (code == EEXIST) continue;
            err = pt::tr("Не вдалося зберегти %1: %2", "Could not save %1: %2")
                      .arg(dst, QString::fromLocal8Bit(std::strerror(code)));
            return false;
        }
        err = pt::tr("Немає вільного імені для результату.", "No unused output name available.");
        return false;
    }

    QStringList trackArgs(const MediaInfo &mi) {
        const bool mp4 = job.container == "mp4";
        static const QSet<QString> mp4Audio{"aac", "mp3", "ac3", "eac3", "alac"};
        static const QSet<QString> textSubs{"subrip", "ass", "ssa", "webvtt", "mov_text", "text"};
        static const QSet<QString> mkvSubs{"subrip", "ass", "ssa", "webvtt", "hdmv_pgs_subtitle", "dvd_subtitle", "dvb_subtitle"};
        QStringList args;
        int audio = 0, subs = 0;
        for (const auto &s : mi.tracks) {
            const QString map = QString("0:%1").arg(s.index);
            if (s.type == "audio") {
                if (job.audioMode == "mute") continue;
                const bool convert = job.audioMode == "aac" || (mp4 && !mp4Audio.contains(s.codec));
                const QString spec = QString(":a:%1").arg(audio++);
                args << "-map" << map << ("-c" + spec);
                if (convert) {
                    args << "aac" << ("-b" + spec) << "192k";
                    if (job.audioMode == "copy")
                        emit logLine(pt::tr("Аудіо #%1 (%2) → AAC для MP4.", "Audio #%1 (%2) → AAC for MP4.").arg(s.index).arg(s.codec));
                } else {
                    args << "copy";
                }
            } else {
                QString codec;
                if (mp4 ? s.codec == "mov_text" : mkvSubs.contains(s.codec)) codec = "copy";
                else if (textSubs.contains(s.codec)) codec = mp4 ? "mov_text" : "srt";
                else {
                    emit logLine(pt::tr("Пропущено несумісні субтитри #%1 (%2).",
                                        "Omitting incompatible subtitles #%1 (%2).").arg(s.index).arg(s.codec));
                    continue;
                }
                if (codec != "copy")
                    emit logLine(pt::tr("Субтитри #%1 → %2 (стилі можуть змінитися).",
                                        "Subtitles #%1 → %2 (styling may change).").arg(s.index).arg(codec));
                args << "-map" << map << QString("-c:s:%1").arg(subs++) << codec;
            }
        }
        if (!mp4 && mi.attachments) args << "-map" << "0:t" << "-c:t" << "copy";
        const int omitted = mi.other + (mp4 ? mi.attachments : 0);
        if (omitted)
            emit logLine(pt::tr("Пропущено обкладинки, дані чи вкладення: %1.",
                                "Omitted cover art, data or attachments: %1.").arg(omitted));
        return args;
    }

    bool transcode(const QFileInfo &src, const MediaInfo &mi, const QTemporaryDir &stage, QString &err) {
        const QStringList tracks = trackArgs(mi);
        QString codec = job.codec;
        for (;;) {
            const QString temp = stage.filePath(codec + "." + job.container);
            QStringList args{"-i", src.absoluteFilePath(), "-map", "0:V", "-c:v", codec, "-pix_fmt", "yuv420p"};
            if (codec.endsWith("_nvenc"))
                args << "-preset" << "p5" << "-rc" << "vbr" << "-cq" << QString::number(job.cq) << "-b:v" << "0";
            else
                args << "-preset" << (codec == "libsvtav1" ? "6" : "medium") << "-crf" << QString::number(job.cq);
            if (job.maxHeight > 0)
                args << "-vf" << QString("scale=-2:'trunc(min(ih,%1)/2)*2'").arg(job.maxHeight);
            else
                args << "-vf" << "scale='trunc(iw/2)*2:trunc(ih/2)*2'";
            args << tracks;
            if (job.container == "mp4") args << "-movflags" << "+faststart";
            args << temp;
            if (runFfmpeg(std::move(args), mi.duration, err)) return publish(src, codec, temp, err);
            if (isInterruptionRequested() || !codec.endsWith("_nvenc")) return false;
            codec = codec == "av1_nvenc" ? "libsvtav1" : codec == "h264_nvenc" ? "libx264" : "libx265";
            emit logLine(pt::tr("Помилка NVENC (%1) — повтор на CPU %2…",
                                "NVENC failed (%1) — retrying with CPU %2…").arg(err.left(120), codec));
            err.clear();
        }
    }

    bool compress(const QFileInfo &src, const MediaInfo &mi, const QTemporaryDir &stage, QString &err) {
        if (mi.duration <= 0.1) {
            err = pt::tr("Невідома або замала тривалість для розрахунку бітрейту.",
                         "Duration unknown or too short to compute the target bitrate.");
            return false;
        }
        const qint64 limit = qint64(job.targetMB) * 1000000;
        // A large size limit on a sub-second clip can overflow even the encoder's bit rate.
        const int totalKbps = int(qMin(1000000.0, limit * 8.0 * 0.92 / mi.duration / 1000.0));
        const int audioKbps = totalKbps < 96 * mi.audioCount + 500 ?
                              (totalKbps < 64 * mi.audioCount + 240 ? 48 : 64) : 96;
        const int videoKbps = totalKbps - mi.audioCount * audioKbps;
        if (videoKbps < 80) {
            err = pt::tr("Ліміт %1 МБ замалий для відео й аудіодоріжок (%2). Збільште ліміт.",
                         "%1 MB is too small for the video and %2 audio tracks. Increase the size limit.")
                      .arg(job.targetMB).arg(mi.audioCount);
            return false;
        }
        const QString temp = stage.filePath("compressed.mp4");
        const QStringList common{"-i", src.absoluteFilePath(), "-map", "0:V:0", "-c:v", "libx264", "-pix_fmt", "yuv420p",
                                 "-vf", "scale='trunc(iw/2)*2:trunc(ih/2)*2'", "-b:v", QString("%1k").arg(videoKbps),
                                 "-passlogfile", stage.filePath("ffmpeg2pass"), "-preset", "medium"};
        QStringList first = common;
        first << "-pass" << "1" << "-an" << "-f" << "null" << "-";
        if (!runFfmpeg(std::move(first), mi.duration, err, 0, 45)) return false;
        QStringList second = common;
        second << "-pass" << "2" << "-movflags" << "+faststart";
        if (mi.audioCount) second << "-map" << "0:a" << "-c:a" << "aac" << "-b:a" << QString("%1k").arg(audioKbps);
        second << temp;
        return runFfmpeg(std::move(second), mi.duration, err, 45, 55) &&
               publish(src, QString("%1mb").arg(job.targetMB), temp, err, limit);
    }

    bool extractTrack(const QFileInfo &src, double duration, const MediaStream &s,
                      const QTemporaryDir &stage, QString &err) {
        static const QHash<QString, QString> audioExt{
            {"aac", "m4a"}, {"opus", "opus"}, {"flac", "flac"}, {"mp3", "mp3"}
        };
        static const QHash<QString, QString> subExt{
            {"subrip", "srt"}, {"ass", "ass"}, {"webvtt", "vtt"}, {"mov_text", "srt"}, {"text", "srt"}, {"hdmv_pgs_subtitle", "sup"}
        };
        const bool audio = s.type == "audio";
        const QString ext = audio ? audioExt.value(s.codec, "mka") : subExt.value(s.codec, "mks");
        QString tag = QString(audio ? "audio-%1" : "sub-%1").arg(s.index);
        // Language tags are untrusted metadata, not path components.
        static const QRegularExpression safeLang("\\A[A-Za-z0-9_-]{1,32}\\z");
        if (safeLang.match(s.lang).hasMatch()) tag += "-" + s.lang;
        const QString temp = stage.filePath(tag + "." + ext);
        QStringList args{"-i", src.absoluteFilePath(), "-map", QString("0:%1").arg(s.index),
                         "-c", ext == "srt" && s.codec != "subrip" ? "srt" : "copy"};
        if (ext == "mks" || ext == "mka") args << "-f" << "matroska";
        args << temp;
        return runFfmpeg(std::move(args), duration, err) && publish(src, tag, temp, err);
    }

    bool extract(const QFileInfo &src, const MediaInfo &mi, const QTemporaryDir &stage, QString &err) {
        auto tracks = job.scope == StreamScope::Checked ? job.selected.value(job.files.at(fileIndex_)) : mi.tracks;
        if (job.scope == StreamScope::Audio || job.scope == StreamScope::Subtitles)
            tracks.removeIf([this](const MediaStream &s) { return (s.type == "audio") != (job.scope == StreamScope::Audio); });
        if (tracks.isEmpty()) {
            err = pt::tr("Немає доріжок для витягування.", "No streams to extract.");
            return false;
        }
        streamCount_ = tracks.size();
        for (const auto &s : std::as_const(tracks)) {
            if (isInterruptionRequested()) return false;
            QString detail;
            if (job.scope == StreamScope::Checked && !mi.tracks.contains(s))
                detail = pt::tr("Вибрана доріжка змінилася або відсутня.", "Selected stream changed or is missing.");
            else if (extractTrack(src, mi.duration, s, stage, detail)) {
                ++streamIndex_;
                continue;
            }
            if (isInterruptionRequested()) return false;
            emit logLine(pt::tr("Помилка доріжки #%1: %2", "Stream #%1 failed: %2").arg(s.index).arg(detail));
            ++streamIndex_;
        }
        if (outputs_ == streamCount_) return true;
        err = pt::tr("Витягнуто доріжок: %1 із %2.", "Extracted %1 of %2 streams.").arg(outputs_).arg(streamCount_);
        return false;
    }

    bool processFile(const QFileInfo &src, QString &err) {
        const QString path = src.absoluteFilePath();
        const MediaInfo mi = probeMedia(path, false);
        if (isInterruptionRequested()) return false;
        if (!mi.error.isEmpty()) {
            err = mi.error;
            return false;
        }
        if (job.mode != "streams" && !mi.videoCount) {
            err = pt::tr("Немає відеодоріжки.", "No video stream.");
            return false;
        }
        QTemporaryDir stage(src.dir().filePath(".pt-video-XXXXXX"));
        if (!stage.isValid()) {
            err = pt::tr("Не вдалося створити тимчасову теку: %1", "Cannot create staging directory: %1").arg(stage.errorString());
            return false;
        }
        if (job.mode == "transcode") return transcode(src, mi, stage, err);
        if (job.mode == "compress") return compress(src, mi, stage, err);
        if (job.mode == "streams") return extract(src, mi, stage, err);
        if (job.mode == "contact") {
            if (mi.duration <= 0.1) {
                err = pt::tr("Невідома тривалість відео — неможливо побудувати сітку.",
                             "Unknown duration — cannot build contact sheet.");
                return false;
            }
            const int n = job.gridN;
            const QString temp = stage.filePath("sheet.jpg");
            const QString vf = QString("fps=%1/%2,scale=360:-2,tile=%3x%3")
                                   .arg(n * n).arg(QString::number(mi.duration, 'f', 3)).arg(n);
            return runFfmpeg({"-i", path, "-map", "0:V:0", "-vf", vf, "-frames:v", "1", "-q:v", "2",
                              "-update", "1", temp}, mi.duration, err) &&
                   publish(src, QString("sheet-%1x%1").arg(n), temp, err);
        }
        if (mi.duration > 0 && job.startSec >= mi.duration) {
            err = pt::tr("Початок за межами відео.", "Start time is beyond the video.");
            return false;
        }
        const QString start = QString::number(job.startSec, 'f', 2);
        const QString length = QString::number(job.lenSec, 'f', 2);
        if (job.mode == "cut") {
            static const QSet<QString> containers{"mp4", "mkv", "mov", "webm", "avi", "ts", "m2ts", "mpg", "mpeg", "flv"};
            const QString suffix = src.suffix().toLower();
            const QString ext = containers.contains(suffix) ? suffix : suffix == "m4v" ? "mp4" : "mkv";
            const QString temp = stage.filePath("trim." + ext);
            return runFfmpeg({"-ss", start, "-i", path, "-t", length, "-map", "0", "-c", "copy",
                              "-avoid_negative_ts", "make_zero", temp}, job.lenSec, err) &&
                   publish(src, "trim", temp, err);
        }
        const QString temp = stage.filePath("clip.gif");
        const QString pal = stage.filePath("palette.png");
        const QString scale = QString("fps=%1,scale=%2:-1:flags=lanczos").arg(job.gifFps).arg(job.gifWidth);
        return runFfmpeg({"-ss", start, "-t", length, "-i", path, "-map", "0:V:0", "-vf",
                          scale + ",palettegen=stats_mode=diff", "-frames:v", "1", "-update", "1", pal},
                         job.lenSec, err, 0, 45) &&
               runFfmpeg({"-ss", start, "-t", length, "-i", path, "-i", pal, "-lavfi",
                          "[0:V:0]" + scale + "[x];[x][1:v]paletteuse=dither=bayer:bayer_scale=3", temp},
                         job.lenSec, err, 45, 55) &&
               publish(src, "clip", temp, err);
    }

protected:
    void run() override {
        int succeeded = 0, partial = 0, failed = 0, skipped = 0, cancelled = 0;
        for (fileIndex_ = 0; fileIndex_ < job.files.size(); ++fileIndex_) {
            const QString &path = job.files.at(fileIndex_);
            if (job.mode == "streams" && job.scope == StreamScope::Checked && !job.selected.contains(path)) {
                ++skipped;
                emit logLine(pt::tr("Пропущено (немає вибраних доріжок): %1", "Skipped (no streams selected): %1").arg(path));
                continue;
            }
            if (isInterruptionRequested()) {
                cancelled += job.files.size() - fileIndex_;
                break;
            }
            const QString position = QString("%1 / %2").arg(fileIndex_ + 1).arg(job.files.size());
            emit progressPct(100 * fileIndex_ / job.files.size(), position);
            emit logLine(position + " · " + path);
            streamIndex_ = outputs_ = 0;
            streamCount_ = 1;
            QString err;
            if (processFile(QFileInfo(path), err)) {
                ++succeeded;
            } else if (isInterruptionRequested()) {
                ++cancelled;
                emit logLine(pt::tr("Скасовано: %1 (збережено: %2)", "Cancelled: %1 (outputs saved: %2)").arg(path).arg(outputs_));
            } else if (outputs_) {
                ++partial;
                emit logLine(pt::tr("Частково: %1 — %2", "Partial: %1 — %2").arg(path, err));
            } else {
                ++failed;
                emit logLine(pt::tr("Помилка: %1 — %2", "Failed: %1 — %2").arg(path, err));
            }
        }
        QString status;
        if (cancelled) status = pt::tr("Скасовано", "Cancelled");
        else if (failed && !succeeded && !partial) status = pt::tr("Помилка", "Failed");
        else if (failed || partial) status = pt::tr("Завершено з помилками", "Finished with errors");
        else status = pt::tr("Завершено", "Completed");
        status += pt::tr(" · Успішно: %1", " · OK: %1").arg(succeeded);
        if (partial) status += pt::tr(" · Частково: %1", " · Partial: %1").arg(partial);
        if (failed) status += pt::tr(" · Помилки: %1", " · Failed: %1").arg(failed);
        if (skipped) status += pt::tr(" · Пропущено: %1", " · Skipped: %1").arg(skipped);
        if (cancelled) status += pt::tr(" · Скасовано: %1", " · Cancelled: %1").arg(cancelled);
        emit logLine(status);
    }
};

class VideoStudio : public QWidget {
    Q_OBJECT
    QStringList files_;
    QList<MediaStream> shownTracks_;
    QHash<QString, QList<MediaStream>> selected_;
    QString lastOut_;
    VideoWorker *worker_ = nullptr;
    MediaProbe *probe_ = nullptr;
    bool probePending_ = false;
    bool closing_ = false;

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
    QComboBox *scope_ = nullptr;
    QProgressBar *progBar_ = nullptr;
    QPlainTextEdit *logBox_ = nullptr;
    QPushButton *addBtn_ = nullptr, *clearBtn_ = nullptr;
    QPushButton *runBtn_ = nullptr, *cancelBtn_ = nullptr, *revealBtn_ = nullptr, *lookBtn_ = nullptr;

    void updateActions() {
        const bool busy = worker_ != nullptr;
        tabs_->setEnabled(!busy);
        fileList_->setEnabled(!busy);
        addBtn_->setEnabled(!busy);
        clearBtn_->setEnabled(!busy && !files_.isEmpty());
        const auto count = tabs_->currentIndex() == 3 && scope_->currentIndex() == int(StreamScope::Checked)
            ? selected_.size() : files_.size();
        runBtn_->setText(pt::tr("Обробити (%1)", "Run (%1)").arg(count));
        runBtn_->setEnabled(!busy && count > 0);
        runBtn_->setVisible(!busy);
        cancelBtn_->setVisible(busy);
        cancelBtn_->setEnabled(busy);
        progBar_->setVisible(busy);
        revealBtn_->setVisible(!lastOut_.isEmpty());
        lookBtn_->setVisible(!lastOut_.isEmpty());
        revealBtn_->setToolTip(lastOut_);
        lookBtn_->setToolTip(lastOut_);
    }

    void loadFiles(const QStringList &paths) {
        if (worker_ || closing_) return;
        for (const QString &raw : paths) {
            const QFileInfo fi(raw);
            const QString p = fi.absoluteFilePath();
            if (fi.isFile() && !files_.contains(p)) {
                files_ << p;
                fileList_->addItem(fi.fileName());
                fileList_->item(fileList_->count() - 1)->setData(Qt::UserRole, p);
                fileList_->item(fileList_->count() - 1)->setToolTip(p);
            }
        }
        mainStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        if (!files_.isEmpty() && fileList_->currentRow() < 0) fileList_->setCurrentRow(0);
        updateActions();
    }

    QString currentPath() const {
        const auto *it = fileList_->currentItem();
        return it ? it->data(Qt::UserRole).toString() : QString();
    }

    void updateStreamChecks() {
        const auto scope = StreamScope(scope_->currentIndex());
        const auto checked = selected_.value(currentPath());
        const QSignalBlocker block(streamList_);
        for (int i = 0; i < shownTracks_.size(); ++i) {
            const auto &track = shownTracks_.at(i);
            const bool included = scope == StreamScope::Checked ? checked.contains(track)
                                : scope == StreamScope::All || ((scope == StreamScope::Audio) == (track.type == "audio"));
            streamList_->item(i)->setCheckState(included ? Qt::Checked : Qt::Unchecked);
        }
    }

    void inspectSelected() {
        const QString path = currentPath();
        streamList_->clear();
        shownTracks_.clear();
        metaTitle_->setText(QFileInfo(path).fileName());
        metaTitle_->setToolTip(path);
        metaDetails_->setText(pt::tr("Зчитування доріжок…", "Reading streams…"));
        thumbLbl_->setPixmap(QIcon::fromTheme("video-x-generic").pixmap(48, 48));
        if (probe_) {
            probePending_ = true;
            probe_->requestInterruption();
            return;
        }
        if (path.isEmpty() || closing_) return;
        probePending_ = false;
        probe_ = new MediaProbe(path, this);
        connect(probe_, &QThread::finished, this, [this] {
            auto *finished = probe_;
            probe_ = nullptr;
            finished->deleteLater();
            if (closing_) {
                if (!worker_) close();
                return;
            }
            if (probePending_) {
                inspectSelected();
                return;
            }
            const auto &info = finished->info;
            if (!info.error.isEmpty()) {
                metaDetails_->setText(info.error);
                return;
            }
            if (!info.thumb.isNull())
                thumbLbl_->setPixmap(QPixmap::fromImage(info.thumb).scaled(160, 90, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            QStringList details;
            if (info.videoCount) {
                details << QString("%1×%2").arg(info.width).arg(info.height);
                if (!info.vcodec.isEmpty()) details << info.vcodec;
                if (!info.fps.isEmpty()) details << info.fps;
            }
            if (info.duration > 0) details << fmtDuration(info.duration);
            details << pt::formatBytes(info.size) << pt::tr("Аудіо: %1", "Audio: %1").arg(info.audioCount)
                    << pt::tr("Субтитри: %1", "Subs: %1").arg(info.tracks.size() - info.audioCount);
            metaDetails_->setText(details.join(" · "));
            shownTracks_ = info.tracks;
            for (const auto &s : std::as_const(shownTracks_)) {
                const bool audio = s.type == "audio";
                const QString label = audio ? pt::tr("Аудіо", "Audio") : pt::tr("Субтитри", "Subtitle");
                new QListWidgetItem(QIcon::fromTheme(audio ? "audio-x-generic" : "text-x-generic"),
                    QString("[%1 #%2] %3  %4  %5").arg(label, QString::number(s.index), s.codec.toUpper(), s.lang, s.title), streamList_);
            }
            updateStreamChecks();
        });
        probe_->start();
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
            j.scope = StreamScope(scope_->currentIndex());
            if (j.scope == StreamScope::Checked) j.selected = selected_;
        } else {
            j.mode = "contact";
            j.gridN = gridSpin_->value();
        }

        lastOut_.clear();
        logBox_->clear();
        logBox_->show();
        progBar_->setValue(0);
        progBar_->setFormat(pt::tr("Запуск FFmpeg…", "Starting FFmpeg…"));
        worker_ = new VideoWorker;
        updateActions();
        worker_->job = std::move(j);
        connect(worker_, &VideoWorker::logLine, this, [this](const QString &l) { logBox_->appendPlainText(l); });
        connect(worker_, &VideoWorker::progressPct, this, [this](int pct, const QString &txt) {
            if (cancelBtn_->isEnabled()) {
                progBar_->setValue(pct);
                progBar_->setFormat(txt);
            }
        });
        // Connect cleanup strictly to QThread::finished so deleteLater never races with run() unwinding
        connect(worker_, &QThread::finished, this, [this] {
            if (!worker_) return;
            lastOut_ = worker_->lastOut;
            worker_->deleteLater();
            worker_ = nullptr;
            updateActions();
            if (closing_ && !probe_) close();
        });
        worker_->start();
    }

public:
    VideoStudio(const QStringList &initialFiles, int initialTab, bool preferCut, StreamScope scope) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Відеостудія · KDE PowerToys", "Video Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("video-x-generic"));
        resize(960, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        addBtn_ = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати відео…", "Add Video…"));
        clearBtn_ = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "video-x-generic",
            pt::tr("Відеостудія", "Video Studio"),
            pt::tr("Копії зберігаються поруч з оригіналами.", "Copies are saved next to the originals."),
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
        metaTitle_->setTextFormat(Qt::PlainText);
        metaTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        metaDetails_->setTextFormat(Qt::PlainText);
        metaDetails_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        metaCol->addWidget(metaTitle_);
        metaCol->addWidget(metaDetails_);
        metaCol->addStretch();
        fileList_ = new QListWidget;
        fileList_->setMaximumWidth(230);
        fileList_->setMaximumHeight(92);
        fileList_->setAccessibleName(pt::tr("Черга відео", "Video queue"));
        fileList_->setContextMenuPolicy(Qt::ActionsContextMenu);
        auto *remove = fileList_->addAction(QIcon::fromTheme("list-remove"), pt::tr("Вилучити з черги", "Remove from Queue"));
        remove->setShortcut(QKeySequence::Delete);
        remove->setShortcutContext(Qt::WidgetShortcut);
        connect(remove, &QAction::triggered, this, [this] {
            const int row = fileList_->currentRow();
            if (worker_ || row < 0) return;
            if (files_.size() == 1) return clearBtn_->click();
            selected_.remove(files_.takeAt(row));
            delete fileList_->takeItem(row);
            updateActions();
        });
        il->addWidget(thumbLbl_);
        il->addLayout(metaCol, 1);
        il->addWidget(fileList_);
        wl->addWidget(infoCard);

        tabs_ = new QTabWidget;
        tabs_->setUsesScrollButtons(true);
        const auto hint = [](const QString &text) {
            auto *label = new QLabel(text);
            label->setWordWrap(true);
            label->setProperty("ptMuted", true);
            return label;
        };

        // Tab 0: Transcode
        auto *t0 = new QWidget;
        auto *f0 = new QFormLayout(t0);
        f0->setContentsMargins(16, 14, 16, 14);
        f0->setSpacing(10);
        f0->setRowWrapPolicy(QFormLayout::WrapLongRows);
        codecBox_ = new QComboBox;
        codecBox_->addItem("HEVC / H.265 (NVIDIA NVENC)", "hevc_nvenc");
        codecBox_->addItem("H.264 / AVC (NVIDIA NVENC)", "h264_nvenc");
        codecBox_->addItem("AV1 (NVIDIA NVENC)", "av1_nvenc");
        codecBox_->addItem("H.264 (CPU x264)", "libx264");
        codecBox_->addItem("HEVC / H.265 (CPU x265)", "libx265");
        auto *cqRow = new QHBoxLayout;
        cqSlider_ = new QSlider(Qt::Horizontal); cqSlider_->setRange(16, 36); cqSlider_->setValue(24);
        cqSlider_->setAccessibleName(pt::tr("Якість", "Quality"));
        cqVal_ = new QLabel;
        const auto qualityText = [this](int v) {
            const QString label = v <= 20 ? pt::tr("Вища якість", "Higher quality")
                                : v <= 26 ? pt::tr("Баланс", "Balanced") : pt::tr("Менший файл", "Smaller file");
            cqVal_->setText(QString("%1 · %2").arg(v).arg(label));
        };
        connect(cqSlider_, &QSlider::valueChanged, this, qualityText);
        qualityText(cqSlider_->value());
        cqRow->addWidget(cqSlider_, 1); cqRow->addWidget(cqVal_);
        resBox_ = new QComboBox;
        resBox_->addItem(pt::tr("Оригінальна роздільність", "Original Resolution"), 0);
        resBox_->addItem("1080p (Full HD)", 1080);
        resBox_->addItem("720p (HD)", 720);
        resBox_->addItem("480p", 480);
        audioBox_ = new QComboBox;
        audioBox_->addItem(pt::tr("Копіювати (для MP4 за потреби AAC)", "Copy (AAC when needed for MP4)"), "copy");
        audioBox_->addItem("AAC 192 kbps", "aac");
        audioBox_->addItem(pt::tr("Без звуку (Mute)", "Remove audio (Mute)"), "mute");
        contBox_ = new QComboBox;
        contBox_->addItems({"MP4", "MKV"});
        f0->addRow(pt::tr("Кодек:", "Codec:"), codecBox_);
        f0->addRow(pt::tr("Якість (CQ / CRF):", "Quality (CQ / CRF):"), cqRow);
        f0->addRow(pt::tr("Роздільність:", "Scale:"), resBox_);
        f0->addRow(pt::tr("Аудіо:", "Audio:"), audioBox_);
        f0->addRow(pt::tr("Контейнер:", "Container:"), contBox_);
        f0->addRow(hint(pt::tr("Усі відео й сумісні субтитри. Стилі субтитрів можуть змінитися. Без обкладинок і даних; вкладення лише для MKV.",
                               "All videos and compatible subtitles. Subtitle styling may change. No cover art or data; attachments only in MKV.")));
        tabs_->addTab(t0, QIcon::fromTheme("video-x-generic"), pt::tr("Перекодування", "Transcode"));

        // Tab 1: Trim & GIF
        auto *t1 = new QWidget;
        auto *f1 = new QFormLayout(t1);
        f1->setContentsMargins(16, 14, 16, 14);
        f1->setSpacing(10);
        f1->setRowWrapPolicy(QFormLayout::WrapLongRows);
        auto *modeRow = new QHBoxLayout;
        cutRadio_ = new QRadioButton(pt::tr("Обрізати", "Trim"));
        gifRadio_ = new QRadioButton("GIF");
        if (preferCut) cutRadio_->setChecked(true); else gifRadio_->setChecked(true);
        modeRow->addWidget(cutRadio_); modeRow->addWidget(gifRadio_); modeRow->addStretch();
        // One batch range must not be clamped to the most recently inspected file.
        startSpin_ = new QDoubleSpinBox; startSpin_->setRange(0, INT_MAX); startSpin_->setSuffix(" s");
        lenSpin_ = new QDoubleSpinBox; lenSpin_->setRange(0.5, INT_MAX); lenSpin_->setValue(6.0); lenSpin_->setSuffix(" s");
        gifFpsSpin_ = new QSpinBox; gifFpsSpin_->setRange(5, 30); gifFpsSpin_->setValue(15); gifFpsSpin_->setSuffix(" fps");
        gifWidthSpin_ = new QSpinBox; gifWidthSpin_->setRange(240, 1280); gifWidthSpin_->setSingleStep(40); gifWidthSpin_->setValue(640); gifWidthSpin_->setSuffix(" px");
        f1->addRow(pt::tr("Режим:", "Mode:"), modeRow);
        f1->addRow(pt::tr("Початок:", "Start Time:"), startSpin_);
        f1->addRow(pt::tr("Тривалість:", "Duration:"), lenSpin_);
        f1->addRow(pt::tr("GIF FPS:", "GIF FPS:"), gifFpsSpin_);
        f1->addRow(pt::tr("GIF Ширина:", "GIF Width:"), gifWidthSpin_);
        auto *modeHint = hint({});
        f1->addRow(modeHint);
        const auto showGifOptions = [this, modeHint](bool gif) {
            gifWidthSpin_->setEnabled(gif);
            gifFpsSpin_->setEnabled(gif);
            modeHint->setText(gif ? pt::tr("GIF: лише перше відео, без звуку.", "GIF uses the first video only, without audio.")
                : pt::tr("Копіює всі доріжки без перекодування. Початок може зміститися до попереднього ключового кадру.",
                         "Copies all streams without re-encoding. The clip may start at an earlier keyframe."));
        };
        connect(gifRadio_, &QRadioButton::toggled, this, showGifOptions);
        showGifOptions(gifRadio_->isChecked());
        tabs_->addTab(t1, QIcon::fromTheme("edit-cut"), pt::tr("Обрізання / GIF", "Trim && GIF"));

        // Tab 2: Target Size
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(16, 14, 16, 14);
        l2->setSpacing(10);
        auto *presetChips = new QHBoxLayout;
        targetMbSpin_ = new QSpinBox; targetMbSpin_->setRange(2, 4000); targetMbSpin_->setValue(50); targetMbSpin_->setSuffix(" MB");
        for (int mb : {8, 25, 50, 100}) {
            auto *b = new QPushButton(QString("%1 MB").arg(mb)); b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, mb] { targetMbSpin_->setValue(mb); });
            presetChips->addWidget(b);
        }
        presetChips->addStretch();
        l2->addLayout(presetChips);
        auto *f2 = new QFormLayout;
        f2->addRow(pt::tr("Цільовий розмір:", "Target Size:"), targetMbSpin_);
        l2->addLayout(f2);
        l2->addWidget(hint(pt::tr("MP4: перше відео й усі аудіодоріжки (AAC), без інших доріжок і вкладень. Файл зберігається лише в межах ліміту (1 МБ = 1 000 000 байт).",
                                  "MP4: first video and all audio tracks (AAC), no other streams or attachments. Saved only within the limit (1 MB = 1,000,000 bytes).")));
        l2->addStretch();
        tabs_->addTab(t2, QIcon::fromTheme("archive-insert"), pt::tr("Стиснути до розміру", "Target Size"));

        // Tab 3: Audio & Subtitles
        auto *t3 = new QWidget;
        auto *l3 = new QVBoxLayout(t3);
        l3->setContentsMargins(16, 12, 16, 12);
        scope_ = new QComboBox;
        scope_->setAccessibleName(pt::tr("Витягти доріжки", "Extract streams"));
        scope_->addItems({pt::tr("Лише позначені доріжки", "Checked streams only"),
                          pt::tr("Усе аудіо з усіх файлів", "All audio from all files"),
                          pt::tr("Усі субтитри з усіх файлів", "All subtitles from all files"),
                          pt::tr("Усе аудіо й субтитри з усіх файлів", "All audio and subtitles from all files")});
        scope_->setCurrentIndex(int(scope));
        l3->addWidget(scope_);
        auto *streamHint = hint({});
        l3->addWidget(streamHint);
        streamList_ = new QListWidget;
        streamList_->setAccessibleName(pt::tr("Доріжки вибраного файлу", "Selected file streams"));
        const auto updateScope = [this, streamHint](int mode) {
            const bool checked = mode == int(StreamScope::Checked);
            streamHint->setText(checked
                ? pt::tr("Виберіть файл угорі й позначте його доріжки. Файли без позначок пропускаються. Текст MP4 перетворюється на SRT.",
                         "Choose a file above and check its tracks. Unchecked files are skipped. MP4 text becomes SRT.")
                : pt::tr("Щоб змінити позначки, виберіть «Лише позначені доріжки». Текст MP4 перетворюється на SRT.",
                         "Choose “Checked streams only” to change individual selections. MP4 text becomes SRT."));
            streamList_->setEnabled(checked);
            updateStreamChecks();
        };
        connect(scope_, &QComboBox::currentIndexChanged, this, updateScope);
        updateScope(scope_->currentIndex());
        connect(streamList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
            const QString path = currentPath();
            const auto &track = shownTracks_.at(streamList_->row(item));
            auto &tracks = selected_[path];
            if (item->checkState() == Qt::Checked) tracks.append(track);
            else tracks.removeOne(track);
            if (tracks.isEmpty()) selected_.remove(path);
            updateActions();
        });
        l3->addWidget(streamList_, 1);
        tabs_->addTab(t3, QIcon::fromTheme("audio-x-generic"), pt::tr("Аудіо / Субтитри", "Audio && Subs"));

        // Tab 4: Contact Sheet
        auto *t4 = new QWidget;
        auto *f4 = new QFormLayout(t4);
        f4->setContentsMargins(16, 14, 16, 14);
        gridSpin_ = new QSpinBox; gridSpin_->setRange(2, 6); gridSpin_->setValue(4);
        f4->addRow(pt::tr("Кадрів на сторону:", "Frames per side:"), gridSpin_);
        auto *sheetHint = hint({});
        const auto showGrid = [sheetHint](int n) {
            sheetHint->setText(pt::tr("JPEG · %1 × %1 · Кадрів: %2", "JPEG · %1 × %1 · %2 frames").arg(n).arg(n * n));
        };
        connect(gridSpin_, &QSpinBox::valueChanged, this, showGrid);
        showGrid(gridSpin_->value());
        f4->addRow(sheetHint);
        tabs_->addTab(t4, QIcon::fromTheme("view-grid"), pt::tr("Аркуш кадрів", "Contact Sheet"));

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        wl->addWidget(tabs_, 1);

        progBar_ = new QProgressBar;
        progBar_->setRange(0, 100);
        progBar_->setValue(0);
        wl->addWidget(progBar_);

        logBox_ = new QPlainTextEdit;
        logBox_->setReadOnly(true);
        logBox_->setMaximumHeight(95);
        logBox_->setAccessibleName(pt::tr("Результати обробки", "Processing results"));
        logBox_->hide();
        wl->addWidget(logBox_);

        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        auto *footer = new QHBoxLayout;
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати в Dolphin", "Reveal Output"));
        lookBtn_ = new QPushButton(QIcon::fromTheme("document-preview"), pt::tr("Перегляд", "Quick Look"));
        cancelBtn_ = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Скасувати", "Cancel"));
        runBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), QString());
        runBtn_->setProperty("ptPrimary", true);
        footer->addWidget(revealBtn_);
        footer->addWidget(lookBtn_);
        footer->addStretch();
        footer->addWidget(cancelBtn_);
        footer->addWidget(runBtn_);
        wl->addLayout(footer);
        addBtn_->setShortcut(QKeySequence::Open);
        connect(tabs_, &QTabWidget::currentChanged, this, &VideoStudio::updateActions);
        connect(scope_, &QComboBox::currentIndexChanged, this, &VideoStudio::updateActions);

        connect(addBtn_, &QPushButton::clicked, this, [this] {
            loadFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати відео", "Select Videos")));
        });
        connect(clearBtn_, &QPushButton::clicked, this, [this] {
            if (worker_) return;
            files_.clear();
            selected_.clear();
            fileList_->clear();
            lastOut_.clear();
            logBox_->clear();
            logBox_->hide();
            updateActions();
            mainStack_->setCurrentIndex(0);
        });
        connect(fileList_, &QListWidget::currentRowChanged, this, [this] { inspectSelected(); });
        connect(runBtn_, &QPushButton::clicked, this, &VideoStudio::startJob);
        connect(cancelBtn_, &QPushButton::clicked, this, [this] {
            if (!worker_) return;
            cancelBtn_->setEnabled(false);
            progBar_->setFormat(pt::tr("Скасування…", "Cancelling…"));
            worker_->requestInterruption();
        });
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastOut_); });
        connect(lookBtn_, &QPushButton::clicked, this, [this] {
            if (!QFileInfo(lastOut_).isFile() ||
                !QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-look", {lastOut_}))
                logBox_->appendPlainText(pt::tr("Не вдалося відкрити результат для перегляду.", "Could not open the output in Quick Look."));
        });

        loadFiles(initialFiles);
    }

    ~VideoStudio() override {
        if (probe_) probe_->requestInterruption();
        if (worker_) {
            worker_->requestInterruption();
            worker_->wait();
            delete worker_;
        }
        if (probe_) probe_->wait();
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (worker_ || probe_) {
            closing_ = true;
            setEnabled(false);
            if (worker_) worker_->requestInterruption();
            if (probe_) probe_->requestInterruption();
            e->ignore();
            return;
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
    bool preferCut = true;
    StreamScope scope = StreamScope::Checked;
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
            else if (act == "audio" || act == "subs") {
                tab = 3;
                scope = act == "audio" ? StreamScope::Audio : StreamScope::Subtitles;
            }
            else if (act == "sheet" || act == "contact") tab = 4;
            continue;
        }
        if (!endOpts && a == "--gif") { tab = 1; preferCut = false; }
        else if (!endOpts && a == "--cut") { tab = 1; preferCut = true; }
        else if (!endOpts && a == "--compress") tab = 2;
        else if (!endOpts && (a == "--audio" || a == "--subs")) {
            tab = 3;
            scope = a == "--audio" ? StreamScope::Audio : StreamScope::Subtitles;
        }
        else if (!endOpts && a == "--contact") tab = 4;
        else if (endOpts || !a.startsWith("--")) files << a;
    }

    VideoStudio w(files, tab, preferCut, scope);
    w.show();
    return app.exec();
}

#include "main.moc"
