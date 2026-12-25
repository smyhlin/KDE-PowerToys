#include <QtWidgets>
#include <QtDBus>
#include <QtConcurrentRun>
#include <QMovie>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <KZip>
#include <LayerShellQt/Window>
#include "../ui_kit.h"

using Layer = LayerShellQt::Window;
constexpr auto service = "local.kdePowerToys.Shelf";
constexpr auto script = "kde-powertoys-shelf";
constexpr auto kwin = "org.kde.KWin";

namespace {

bool isImageExt(const QString &ext) {
    static const QSet<QString> s = {"png", "jpg", "jpeg", "webp", "bmp", "gif", "svg", "tif", "tiff", "avif", "heic", "heif", "ico", "psd", "kra"};
    return s.contains(ext);
}
bool isAnimExt(const QString &ext) {
    return ext == "gif" || ext == "webp";
}
bool isVideoExt(const QString &ext) {
    static const QSet<QString> s = {"mp4", "mkv", "webm", "mov", "avi", "m4v", "flv", "ts", "wmv", "mpg", "mpeg", "ogv"};
    return s.contains(ext);
}
bool isAudioExt(const QString &ext) {
    static const QSet<QString> s = {"mp3", "flac", "ogg", "opus", "wav", "m4a", "aac", "wma"};
    return s.contains(ext);
}
bool isArchiveExt(const QString &ext) {
    static const QSet<QString> s = {"zip", "tar", "gz", "xz", "zst", "bz2", "7z", "rar", "cbz"};
    return s.contains(ext);
}
bool isTextExt(const QString &ext) {
    static const QSet<QString> s = {
        "txt", "md", "markdown", "json", "yaml", "yml", "toml", "ini", "conf", "cfg", "xml", "html", "htm", "css",
        "js", "ts", "jsx", "tsx", "py", "cpp", "cc", "cxx", "c", "h", "hpp", "rs", "go", "sh", "bash", "zsh",
        "cmake", "log", "csv", "tsv", "sql", "desktop", "service", "svg"
    };
    return s.contains(ext);
}

QString formatDuration(double secs) {
    if (secs <= 0.0) return {};
    const int total = qRound(secs);
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0) return QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    return QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
}

struct MediaPreviewData {
    QString path;
    QImage image;
    QString textSnippet;
    QStringList metaBadges;
    bool isDir = false;
    int dirItems = 0;
    int archiveEntries = 0;
    bool isAnimated = false;
};

QImage extractEpubCover(const QString &path) {
    KZip zip(path);
    if (!zip.open(QIODevice::ReadOnly)) return {};
    const auto *root = zip.directory();
    if (!root) return {};
    QStringList candidates;
    std::function<void(const KArchiveDirectory *, const QString &)> walk = [&](const KArchiveDirectory *dir, const QString &prefix) {
        for (const QString &name : dir->entries()) {
            const auto *e = dir->entry(name);
            if (!e) continue;
            const QString full = prefix.isEmpty() ? name : (prefix + "/" + name);
            if (e->isDirectory()) {
                walk(static_cast<const KArchiveDirectory *>(e), full);
            } else {
                const QString low = full.toLower();
                if (low.endsWith(".jpg") || low.endsWith(".jpeg") || low.endsWith(".png") || low.endsWith(".webp")) {
                    if (low.contains("cover")) candidates.prepend(full);
                    else candidates.append(full);
                }
            }
        }
    };
    walk(root, {});
    for (const QString &c : candidates) {
        if (const auto *e = root->entry(c); e && e->isFile()) {
            QImage img = QImage::fromData(static_cast<const KArchiveFile *>(e)->data());
            if (!img.isNull()) return img;
        }
    }
    return {};
}

MediaPreviewData loadPreviewData(const QString &path) {
    MediaPreviewData out;
    out.path = path;
    QFileInfo fi(path);
    if (!fi.exists()) return out;

    if (fi.isDir()) {
        QDir d(path);
        const auto entries = d.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries, QDir::DirsFirst | QDir::Name);
        out.isDir = true;
        out.dirItems = entries.size();
        QStringList lines;
        for (int i = 0; i < qMin(entries.size(), 25); ++i) {
            lines << (entries[i].isDir() ? QStringLiteral("📁 ") : QStringLiteral("📄 ")) + entries[i].fileName();
        }
        if (entries.size() > 25) lines << QString("… +%1").arg(entries.size() - 25);
        out.textSnippet = lines.join('\n');
        return out;
    }

    const QString ext = fi.suffix().toLower();
    out.metaBadges << (ext.isEmpty() ? QStringLiteral("FILE") : ext.toUpper()) << pt::formatBytes(fi.size());

    if (isImageExt(ext)) {
        QImageReader r(path);
        r.setAutoTransform(true);
        const QSize orig = r.size();
        if (orig.isValid()) out.metaBadges << QString("%1×%2").arg(orig.width()).arg(orig.height());
        if (r.supportsAnimation() && isAnimExt(ext) && r.imageCount() > 1) {
            out.isAnimated = true;
        }
        if (ext == "svg") {
            r.setScaledSize(orig.isValid() ? orig.scaled(480, 480, Qt::KeepAspectRatio) : QSize(480, 480));
        } else if (orig.isValid() && (orig.width() > 900 || orig.height() > 900)) {
            r.setScaledSize(orig.scaled(900, 900, Qt::KeepAspectRatio));
        }
        out.image = r.read();
        return out;
    }

    if (isVideoExt(ext)) {
        // Probe metadata
        QProcess fp;
        fp.start("ffprobe", {"-v", "quiet", "-print_format", "json", "-show_format", "-show_streams", path});
        double dur = 0.0;
        if (fp.waitForFinished(2500) && fp.exitCode() == 0) {
            const auto root = QJsonDocument::fromJson(fp.readAllStandardOutput()).object();
            dur = root.value("format").toObject().value("duration").toString().toDouble();
            if (dur > 0) out.metaBadges << formatDuration(dur);
            for (const auto &v : root.value("streams").toArray()) {
                const auto s = v.toObject();
                if (s.value("codec_type").toString() == "video") {
                    const int w = s.value("width").toInt();
                    const int h = s.value("height").toInt();
                    if (w > 0 && h > 0) out.metaBadges << QString("%1×%2").arg(w).arg(h);
                    const QString codec = s.value("codec_name").toString();
                    if (!codec.isEmpty()) out.metaBadges << codec;
                    break;
                }
            }
        }
        // Extract representative frame
        QTemporaryFile tmp(QDir::tempPath() + "/pt-shelf-vid-XXXXXX.jpg");
        tmp.setAutoRemove(true);
        if (tmp.open()) {
            const QString outFile = tmp.fileName();
            tmp.close();
            const double seek = dur > 4.0 ? qMin(dur * 0.15, 10.0) : 0.0;
            QProcess ff;
            ff.start("ffmpeg", {"-y", "-ss", QString::number(seek, 'f', 1), "-i", path,
                                "-frames:v", "1", "-vf", "scale='min(640,iw)':-2", "-q:v", "4", outFile});
            if (ff.waitForFinished(4000) && ff.exitCode() == 0) {
                out.image.load(outFile);
            }
        }
        return out;
    }

    if (isAudioExt(ext)) {
        QProcess fp;
        fp.start("ffprobe", {"-v", "quiet", "-print_format", "json", "-show_format", "-show_streams", path});
        if (fp.waitForFinished(2000) && fp.exitCode() == 0) {
            const auto root = QJsonDocument::fromJson(fp.readAllStandardOutput()).object();
            const double dur = root.value("format").toObject().value("duration").toString().toDouble();
            if (dur > 0) out.metaBadges << formatDuration(dur);
            const auto tags = root.value("format").toObject().value("tags").toObject();
            QStringList info;
            for (const char *rawKey : {"title", "artist", "album", "TITLE", "ARTIST", "ALBUM"}) {
                const QString k = QString::fromLatin1(rawKey);
                const QString val = tags.value(k).toString();
                if (!val.isEmpty()) info << QString("%1: %2").arg(k.toLower(), val);
            }
            if (!info.isEmpty()) out.textSnippet = info.join('\n');
        }
        // Try extracting embedded cover art
        QTemporaryFile tmp(QDir::tempPath() + "/pt-shelf-art-XXXXXX.jpg");
        tmp.setAutoRemove(true);
        if (tmp.open()) {
            const QString outFile = tmp.fileName();
            tmp.close();
            QProcess ff;
            ff.start("ffmpeg", {"-y", "-i", path, "-an", "-vcodec", "mjpeg", "-frames:v", "1", outFile});
            if (ff.waitForFinished(2500) && ff.exitCode() == 0) {
                out.image.load(outFile);
            }
        }
        return out;
    }

    if (ext == "epub") {
        out.image = extractEpubCover(path);
        return out;
    }

    if (ext == "pdf") {
        QTemporaryDir td(QDir::tempPath() + "/pt-shelf-pdf-XXXXXX");
        if (td.isValid()) {
            QProcess pp;
            pp.start("pdftoppm", {"-png", "-f", "1", "-l", "1", "-scale-to", "480", path, td.filePath("p")});
            if (pp.waitForFinished(3500) && pp.exitCode() == 0) {
                const auto pngs = QDir(td.path()).entryList({"p*.png"}, QDir::Files);
                if (!pngs.isEmpty()) out.image.load(td.filePath(pngs.first()));
            }
        }
        return out;
    }

    if (isArchiveExt(ext)) {
        QProcess ls;
        ls.start("bsdtar", {"-tf", path});
        if (ls.waitForFinished(2500) && ls.exitStatus() == QProcess::NormalExit && ls.exitCode() == 0) {
            const QStringList entries = QString::fromUtf8(ls.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
            out.archiveEntries = entries.size();
            QStringList head = entries.mid(0, 22);
            if (entries.size() > 22) head << QString("… +%1").arg(entries.size() - 22);
            out.textSnippet = head.join('\n');
        }
        return out;
    }

    // Text fallback (check first 4 KB for NUL bytes)
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray raw = f.read(4096);
        if (isTextExt(ext) || (!raw.isEmpty() && !raw.contains('\0'))) {
            out.textSnippet = QString::fromUtf8(raw);
            if (fi.size() > 4096) out.textSnippet += QStringLiteral("\n…");
        }
    }
    return out;
}

QImage makeQuickThumb(const QString &path) {
    QFileInfo fi(path);
    if (!fi.isFile()) return {};
    const QString ext = fi.suffix().toLower();
    if (isImageExt(ext)) {
        QImageReader r(path);
        r.setAutoTransform(true);
        const QSize sz = r.size();
        if (sz.isValid()) r.setScaledSize(sz.scaled(96, 96, Qt::KeepAspectRatio));
        else r.setScaledSize({96, 96});
        return r.read();
    } else if (ext == "epub") {
        const QImage cov = extractEpubCover(path);
        if (!cov.isNull()) return cov.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    } else if (isVideoExt(ext)) {
        QTemporaryFile tmp(QDir::tempPath() + "/pt-shelf-th-XXXXXX.jpg");
        tmp.setAutoRemove(true);
        if (tmp.open()) {
            const QString out = tmp.fileName();
            tmp.close();
            QProcess ff;
            ff.start("ffmpeg", {"-y", "-ss", "1", "-i", path, "-frames:v", "1", "-vf", "scale=96:-2", "-q:v", "6", out});
            if (ff.waitForFinished(2500) && ff.exitStatus() == QProcess::NormalExit && ff.exitCode() == 0) {
                QImage img;
                if (img.load(out)) return img;
            }
        }
    }
    return {};
}

void writePersistentClipboardText(const QString &text) {
    if (auto *cb = QApplication::clipboard()) cb->setText(text);
    QProcess p;
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start("wl-copy", {});
    if (p.waitForStarted(800)) {
        p.write(text.toUtf8());
        p.waitForBytesWritten(800);
        p.closeWriteChannel();
        p.waitForFinished(1000);
    }
}

void writePersistentClipboardImage(const QImage &img) {
    if (img.isNull()) return;
    if (auto *cb = QApplication::clipboard()) cb->setImage(img);
    QByteArray png;
    QBuffer buf(&png);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG")) return;
    QProcess p;
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start("wl-copy", {"--type", "image/png"});
    if (p.waitForStarted(800)) {
        p.write(png);
        p.waitForBytesWritten(1000);
        p.closeWriteChannel();
        p.waitForFinished(1200);
    }
}

struct DroppedPayload {
    QStringList localPaths;
    QStringList remoteUrls;
    QString text;
    QImage image;
};

bool hasSupportedMime(const QMimeData *md) {
    if (!md) return false;
    if (md->hasUrls()) {
        for (const QUrl &u : md->urls()) {
            if (u.isLocalFile() || u.scheme() == "http" || u.scheme() == "https" || u.scheme() == "ftp")
                return true;
        }
    }
    if (md->hasImage()) return true;
    if (md->hasText() && !md->text().trimmed().isEmpty()) return true;
    return false;
}

DroppedPayload extractPayload(const QMimeData *md) {
    DroppedPayload out;
    if (!md) return out;
    if (md->hasUrls()) {
        for (const QUrl &u : md->urls()) {
            if (u.isLocalFile()) out.localPaths << u.toLocalFile();
            else if (u.scheme() == "http" || u.scheme() == "https" || u.scheme() == "ftp")
                out.remoteUrls << u.toString();
        }
    }
    if (out.localPaths.isEmpty() && md->hasImage()) {
        out.image = qvariant_cast<QImage>(md->imageData());
    }
    if (out.localPaths.isEmpty() && out.remoteUrls.isEmpty() && out.image.isNull() && md->hasText()) {
        out.text = md->text();
    }
    return out;
}

QString sanitizeSnippetFilename(const QString &text) {
    QString first = text.trimmed().section('\n', 0, 0).left(40);
    QString clean;
    for (const QChar c : first) {
        if (c.isLetterOrNumber() || c == '-' || c == '_') clean.append(c);
        else if (c.isSpace() && !clean.isEmpty() && !clean.endsWith('-')) clean.append('-');
    }
    while (clean.endsWith('-')) clean.chop(1);
    if (clean.isEmpty()) clean = "snippet-" + QDateTime::currentDateTime().toString("HHmmss");
    return clean + ".txt";
}

// Separate 100%-invisible DragProbe overlay.
// Per Wayland protocol (wl_data_device::start_drag), while an active drag is in
// progress wl_pointer.enter is SUPPRESSED and only wl_data_device.enter fires.
// Conversely, on an empty cursor wl_pointer.enter fires on the very first frame!
// So enterEvent cancels the probe instantly (<1 frame) and the real Shelf window
// is NEVER touched, hidden, masked, or shown on an empty cursor!
class DragProbe : public QWidget {
    Q_OBJECT
    Layer *layer_ = nullptr;
    QTimer timeout_;
    QPoint lastCenter_;
public:
    DragProbe() : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool) {
        setObjectName("ptDragProbe");
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAutoFillBackground(false);
        setStyleSheet("QWidget#ptDragProbe { background: transparent; border: none; }");
        setAcceptDrops(true);
        setFixedSize(260, 260);

        if (QGuiApplication::platformName().startsWith("wayland")) {
            winId();
            layer_ = Layer::get(windowHandle());
            layer_->setLayer(Layer::LayerOverlay);
            layer_->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
            layer_->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
            layer_->setExclusiveZone(-1);
            layer_->setActivateOnShow(false);
        }
        timeout_.setSingleShot(true);
        connect(&timeout_, &QTimer::timeout, this, &QWidget::hide);
    }

    bool active() const { return isVisible() || timeout_.isActive(); }

    void probeAt(const QPoint &center) {
        if (!layer_) return;
        lastCenter_ = center;
        QScreen *screen = QGuiApplication::screenAt(center);
        if (!screen) screen = QGuiApplication::primaryScreen();
        if (!screen) return;
        layer_->setScreen(screen);
        const auto bounds = screen->geometry();
        const QPoint tl = center - bounds.topLeft() - rect().center();
        layer_->setMargins({
            qBound(0, tl.x(), qMax(0, bounds.width() - width())),
            qBound(0, tl.y(), qMax(0, bounds.height() - height())),
            0, 0
        });
        timeout_.start(140);
        show();
    }

signals:
    void dragDetected(const QPoint &center);
    void payloadDroppedEarly(const DroppedPayload &payload, const QPoint &center);

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect(), Qt::transparent);
    }
    void enterEvent(QEnterEvent *) override {
        // Empty cursor (normal pointer hover, NOT a Wayland DnD drag): abort immediately!
        timeout_.stop();
        hide();
    }
    void mouseMoveEvent(QMouseEvent *) override {
        timeout_.stop();
        hide();
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        timeout_.stop();
        if (!hasSupportedMime(e->mimeData())) {
            e->ignore();
            hide();
            return;
        }
        if (e->possibleActions() & Qt::CopyAction) {
            e->setDropAction(Qt::CopyAction);
            e->accept();
        } else {
            e->acceptProposedAction();
        }
        hide();
        emit dragDetected(lastCenter_);
    }
    void dropEvent(QDropEvent *e) override {
        timeout_.stop();
        const DroppedPayload payload = extractPayload(e->mimeData());
        hide();
        if (!payload.localPaths.isEmpty() || !payload.remoteUrls.isEmpty()
            || !payload.image.isNull() || !payload.text.trimmed().isEmpty()) {
            if (e->possibleActions() & Qt::CopyAction) {
                e->setDropAction(Qt::CopyAction);
                e->accept();
            } else {
                e->acceptProposedAction();
            }
            emit payloadDroppedEarly(payload, lastCenter_);
        }
    }
};

} // namespace

class Files : public QListWidget {
public:
    enum Roles {
        PathRole = Qt::UserRole,
        IsTextRole = Qt::UserRole + 1,
        TextContentRole = Qt::UserRole + 2,
        IsUrlRole = Qt::UserRole + 3,
    };
    Files() {
        setSelectionMode(ExtendedSelection);
        setDragEnabled(true);
        setAcceptDrops(false);
        setTextElideMode(Qt::ElideMiddle);
        setIconSize({42, 42});
        setSpacing(4);
        setContextMenuPolicy(Qt::CustomContextMenu);
    }
    static QString path(QListWidgetItem *item) { return item ? item->data(PathRole).toString() : QString(); }
    static bool isTextItem(QListWidgetItem *item) { return item && item->data(IsTextRole).toBool(); }
    static bool isUrlItem(QListWidgetItem *item) { return item && item->data(IsUrlRole).toBool(); }
    static QString textContent(QListWidgetItem *item) { return item ? item->data(TextContentRole).toString() : QString(); }
    void setGridView(bool grid) {
        if (grid) {
            setViewMode(QListView::IconMode);
            setResizeMode(QListView::Adjust);
            setIconSize({72, 72});
            setGridSize({118, 112});
            setWordWrap(true);
        } else {
            setViewMode(QListView::ListMode);
            setIconSize({42, 42});
            setGridSize({});
            setWordWrap(false);
        }
    }
    QListWidgetItem *appendPath(const QString &path) {
        for (int i = 0; i < count(); ++i)
            if (Files::path(item(i)) == path) return item(i);
        QFileInfo info(path);
        QIcon icon = icons.icon(info);
        const QString ext = info.suffix().toLower();
        if (info.isFile() && isImageExt(ext)) {
            QImageReader r(path);
            r.setAutoTransform(true);
            const QSize orig = r.size();
            if (orig.isValid()) r.setScaledSize(orig.scaled(96, 96, Qt::KeepAspectRatio));
            else r.setScaledSize({96, 96});
            const QImage thumb = r.read();
            if (!thumb.isNull()) icon = QIcon(QPixmap::fromImage(thumb));
        }
        const QString sub = info.isDir() ? pt::tr("Тека", "Folder") : pt::formatBytes(info.size());
        const QString label = info.fileName() + QString("  ·  %1").arg(sub);
        auto *entry = new QListWidgetItem(icon, label, this);
        entry->setData(PathRole, path);
        entry->setToolTip(path);
        return entry;
    }
    QListWidgetItem *appendTextSnippet(const QString &stagedPath, const QString &text, bool isUrl) {
        QString oneLine = text.trimmed();
        oneLine.replace('\n', ' ');
        oneLine.replace('\r', ' ');
        oneLine = oneLine.simplified();
        const QString preview = oneLine.size() > 48 ? oneLine.left(48) + QStringLiteral("…") : oneLine;
        const QString label = isUrl
            ? QString("%1  ·  URL").arg(preview)
            : QString("“%1”  ·  %2").arg(preview, pt::tr("%1 симв.", "%1 chars").arg(text.size()));
        const QIcon ic = QIcon::fromTheme(isUrl ? "emblem-symbolic-link" : "text-x-generic");
        auto *entry = new QListWidgetItem(ic, label, this);
        entry->setData(PathRole, stagedPath);
        entry->setData(IsTextRole, true);
        entry->setData(TextContentRole, text);
        entry->setData(IsUrlRole, isUrl);
        entry->setToolTip(text.left(500));
        return entry;
    }
    void setThumbnailForPath(const QString &p, const QPixmap &px) {
        if (px.isNull()) return;
        for (int i = 0; i < count(); ++i) {
            if (Files::path(item(i)) == p) {
                item(i)->setIcon(QIcon(px));
                return;
            }
        }
    }
    QMimeData *buildMimeData(const QList<QListWidgetItem *> &items) const {
        if (items.isEmpty()) return nullptr;
        auto *mime = new QMimeData;
        bool hasRealFile = false;
        QList<QUrl> fileUrls;
        QList<QUrl> remoteUrls;
        QStringList texts;
        for (auto *entry : items) {
            if (isUrlItem(entry)) {
                const QString u = textContent(entry).trimmed();
                remoteUrls << QUrl(u);
                texts << u;
            } else if (isTextItem(entry)) {
                texts << textContent(entry);
                if (!path(entry).isEmpty()) fileUrls << QUrl::fromLocalFile(path(entry));
            } else {
                hasRealFile = true;
                fileUrls << QUrl::fromLocalFile(path(entry));
            }
        }
        if (hasRealFile) {
            // Dragging files (or mixed files + snippets): expose file URLs for file drops
            mime->setUrls(fileUrls);
            if (!texts.isEmpty()) mime->setText(texts.join('\n'));
        } else if (!remoteUrls.isEmpty()) {
            // Dragging web links: standard URL + plain text
            mime->setUrls(remoteUrls);
            mime->setText(texts.join('\n'));
        } else if (!texts.isEmpty()) {
            // Pure text snippet(s): expose plain text only so browsers/chats/editors paste text directly
            mime->setText(texts.join('\n'));
        }
        return mime;
    }
    QMimeData *buildAllMimeData() const {
        QList<QListWidgetItem *> all;
        for (int i = 0; i < count(); ++i) all << item(i);
        return buildMimeData(all);
    }
private:
    QFileIconProvider icons;
    void startDrag(Qt::DropActions) override {
        const auto sel = selectedItems();
        auto *mime = buildMimeData(sel);
        if (!mime) return;
        QDrag drag(this);
        drag.setMimeData(mime);
        if (auto *cur = sel.first(); !cur->icon().isNull()) {
            drag.setPixmap(cur->icon().pixmap(48, 48));
        }
        drag.exec(Qt::CopyAction);
    }
};

class DragAllHandle : public QPushButton {
public:
    std::function<QMimeData *()> mimeProvider;
    explicit DragAllHandle(QWidget *parent = nullptr) : QPushButton(parent) {
        setProperty("ptPrimary", true);
        setCursor(Qt::OpenHandCursor);
    }
protected:
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton) pressPos_ = e->pos();
        QPushButton::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if ((e->buttons() & Qt::LeftButton) && (e->pos() - pressPos_).manhattanLength() >= QApplication::startDragDistance()) {
            setDown(false);
            if (auto *mime = mimeProvider ? mimeProvider() : nullptr) {
                QDrag drag(this);
                drag.setMimeData(mime);
                drag.exec(Qt::CopyAction);
            }
            return;
        }
        QPushButton::mouseMoveEvent(e);
    }
private:
    QPoint pressPos_;
};

struct Result { QStringList paths; QString error; };

static Result stage(QStringList sources, QString name, QByteArray format) {
    QTemporaryDir dir(QDir::tempPath() + "/pt-shelf-XXXXXX");
    if (!dir.isValid()) return {{}, dir.errorString()};
    QSet<QString> names;
    auto unique = [&](QString wanted) {
        QFileInfo file(wanted);
        QString suffix = file.suffix().isEmpty() ? QString() : "." + file.suffix();
        QString candidate = wanted;
        for (int i = 2; names.contains(candidate.toCaseFolded()); ++i)
            candidate = file.completeBaseName() + QString(" (%1)").arg(i) + suffix;
        names.insert(candidate.toCaseFolded());
        return candidate;
    };
    Result result;
    if (format == "zip") {
        QString output = dir.filePath("Shelf-Bundle.zip");
        KZip zip(output);
        if (!zip.open(QIODevice::WriteOnly)) return {{}, zip.errorString()};
        for (const auto &source : sources) {
            QFileInfo fi(source);
            if (fi.isDir()) {
                if (!zip.addLocalDirectory(fi.canonicalFilePath(), unique(fi.fileName())))
                    return {{}, source + ": " + zip.errorString()};
            } else {
                if (!zip.addLocalFile(fi.canonicalFilePath(), unique(fi.fileName())))
                    return {{}, source + ": " + zip.errorString()};
            }
        }
        if (!zip.close()) return {{}, zip.errorString()};
        result.paths << output;
    } else if (!name.isEmpty()) {
        QFile file(sources.first());
        if (!file.copy(dir.filePath(name))) return {{}, file.errorString()};
        result.paths << dir.filePath(name);
    } else {
        for (const auto &source : sources) {
            QImageReader reader(source);
            reader.setAutoTransform(true);
            const auto image = reader.read();
            if (image.isNull()) return {{}, source + ": " + reader.errorString()};
            QString output = dir.filePath(unique(QFileInfo(source).completeBaseName() + "." + QString::fromLatin1(format)));
            QImageWriter writer(output, format);
            if (!writer.write(image)) return {{}, writer.errorString()};
            result.paths << output;
        }
    }
    dir.setAutoRemove(false);
    return result;
}

class Shelf : public QWidget {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "local.kdePowerToys.Shelf")
    Files *files = new Files;
    QStackedWidget *dropArea = new QStackedWidget;
    QFrame *panel = new QFrame(this);
    QFrame *previewCard = nullptr;
    QLabel *previewTitle = nullptr;
    QHBoxLayout *previewBadges = nullptr;
    QStackedWidget *previewStack = nullptr;
    QLabel *previewImg = nullptr;
    QPlainTextEdit *previewText = nullptr;
    QLabel *previewEmpty = nullptr;
    QPushButton *previewQuickLookBtn = nullptr;
    QPushButton *previewStudioBtn = nullptr;
    QPushButton *previewCopyImgBtn = nullptr;
    QPushButton *previewRevealBtn = nullptr;
    QMovie *previewMovie = nullptr;
    QString previewCurrentPath;
    QString previewCurrentText;
    QImage previewCurrentImage;
    QLabel *status = new QLabel;
    QLabel *counterBadge = new QLabel("0");
    DragAllHandle *dragAllBtn = nullptr;
    DragProbe *dragProbe = nullptr;
    Layer *layer = nullptr;
    QPoint layerOffset{0, 0};
    QPoint dragAnchor;
    bool movingWindow = false;
    bool watching = false;
    QStringList staged;
    QList<QFutureWatcher<QImage> *> thumbWatchers;
    QFutureWatcher<Result> worker;
    QFutureWatcher<MediaPreviewData> previewWorker;
    QTimer previewDebounce;
    QString pendingPreviewPath;
    QDBusInterface scripting{kwin, "/Scripting", "org.kde.kwin.Scripting"};
    QDBusServiceWatcher compositor{kwin, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForRegistration};

    void installGesture() {
        if (!watching || !layer) return;
        QString path = QCoreApplication::applicationDirPath() + "/../share/kde-powertoys/shelf/shake.js";
        // Always reload script on watch() so updated shake.js takes effect immediately
        QDBusReply<bool> loaded = scripting.call("isScriptLoaded", QString(script));
        if (loaded.value()) scripting.call("unloadScript", QString(script));
        QDBusReply<int> id = scripting.call("loadScript", path, QString(script));
        if (!id.isValid() || id.value() < 0) return;
        scripting.asyncCall("start");
    }
    void position(QPoint center) {
        if (!layer) return;
        QScreen *screen = QGuiApplication::screenAt(center);
        if (!screen) screen = QGuiApplication::primaryScreen();
        if (!screen) return;
        layer->setScreen(screen);
        auto bounds = screen->geometry();
        auto topLeft = center - bounds.topLeft() - rect().center();
        layerOffset = {qBound(0, topLeft.x(), qMax(0, bounds.width() - width())),
                       qBound(0, topLeft.y(), qMax(0, bounds.height() - height()))};
        layer->setMargins({layerOffset.x(), layerOffset.y(), 0, 0});
        update();
    }
    void clampLayerMargins() {
        if (!layer) return;
        QScreen *scr = layer->screen() ? layer->screen() : QGuiApplication::primaryScreen();
        if (!scr) return;
        auto bounds = scr->geometry();
        layerOffset.setX(qBound(0, layerOffset.x(), qMax(0, bounds.width() - width())));
        layerOffset.setY(qBound(0, layerOffset.y(), qMax(0, bounds.height() - height())));
        layer->setMargins({layerOffset.x(), layerOffset.y(), 0, 0});
        update();
    }
    void pruneUnusedStaged() {
        QSet<QString> usedDirs;
        for (int i = 0; i < files->count(); ++i) {
            usedDirs.insert(QFileInfo(Files::path(files->item(i))).absolutePath());
        }
        QStringList kept;
        for (const QString &d : staged) {
            if (usedDirs.contains(d)) kept << d;
            else QDir(d).removeRecursively();
        }
        staged = kept;
    }
    void add(const QStringList &paths) {
        if (paths.isEmpty()) return;
        files->clearSelection();
        int skipped = 0;
        QListWidgetItem *lastAdded = nullptr;
        for (const auto &path : paths) {
            QFileInfo info(path);
            if (info.exists() && info.isReadable()) {
                const QString abs = info.absoluteFilePath();
                lastAdded = files->appendPath(abs);
                const QString ext = info.suffix().toLower();
                if (info.isFile() && (isVideoExt(ext) || ext == "epub")) {
                    auto *w = new QFutureWatcher<QImage>(this);
                    thumbWatchers.append(w);
                    connect(w, &QFutureWatcher<QImage>::finished, this, [this, w, abs] {
                        thumbWatchers.removeAll(w);
                        const QImage img = w->result();
                        if (!img.isNull()) files->setThumbnailForPath(abs, QPixmap::fromImage(img));
                        w->deleteLater();
                    });
                    w->setFuture(QtConcurrent::run(makeQuickThumb, abs));
                }
            } else {
                ++skipped;
            }
        }
        if (lastAdded) {
            files->setCurrentItem(lastAdded);
            lastAdded->setSelected(true);
        }
        syncEmptyState();
        updatePreviewForSelection();
        if (skipped) status->setText(pt::tr("Пропущено недоступних: %1", "Skipped unavailable items: %1").arg(skipped));
    }
    void addTextOrUrl(const QString &text, bool isUrl) {
        if (text.trimmed().isEmpty()) return;
        QTemporaryDir dir(QDir::tempPath() + "/pt-shelf-txt-XXXXXX");
        if (!dir.isValid()) return;
        const QString out = dir.filePath(isUrl ? QStringLiteral("link.txt") : sanitizeSnippetFilename(text));
        QFile f(out);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QDir(dir.path()).removeRecursively();
            return;
        }
        f.write(text.toUtf8());
        f.close();
        dir.setAutoRemove(false);
        staged << dir.path();
        files->clearSelection();
        auto *entry = files->appendTextSnippet(out, text, isUrl);
        files->setCurrentItem(entry);
        entry->setSelected(true);
        syncEmptyState();
        updatePreviewForSelection();
        status->setText(isUrl ? pt::tr("Посилання додано на полицю — перетягніть у будь-яку програму.", "Link added to shelf — drag into any app.")
                              : pt::tr("Текстовий фрагмент додано на полицю — перетягніть у текстове поле або теку.", "Text snippet added — drag into any text box or folder."));
    }
    void addDroppedImage(const QImage &img) {
        if (img.isNull()) return;
        QTemporaryDir dir(QDir::tempPath() + "/pt-shelf-img-XXXXXX");
        if (!dir.isValid()) return;
        const QString out = dir.filePath(
            QString("image-%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")));
        if (img.save(out, "PNG")) {
            dir.setAutoRemove(false);
            staged << dir.path();
            add({out});
            status->setText(pt::tr("Зображення додано на полицю.", "Image added onto shelf."));
        }
    }
    bool ingestPayload(const DroppedPayload &p) {
        if (!p.localPaths.isEmpty()) { add(p.localPaths); return true; }
        if (!p.image.isNull()) { addDroppedImage(p.image); return true; }
        if (!p.remoteUrls.isEmpty()) {
            for (const QString &u : p.remoteUrls) addTextOrUrl(u, true);
            return true;
        }
        if (!p.text.trimmed().isEmpty()) {
            const QString t = p.text.trimmed();
            const bool looksUrl = !t.contains('\n') && !t.contains(' ') &&
                                  (t.startsWith("http://") || t.startsWith("https://"));
            addTextOrUrl(p.text, looksUrl);
            return true;
        }
        return false;
    }
    void pasteFromClipboard() {
        auto *cb = QApplication::clipboard();
        if (!cb) return;
        if (!ingestPayload(extractPayload(cb->mimeData()))) {
            status->setText(pt::tr("У буфері обміну немає файлів, зображень або тексту.", "No files, images, or text in clipboard."));
        }
    }
    void launchQuickLook(const QString &p) {
        if (p.isEmpty()) return;
        QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-look", {p});
    }
    QString studioBinaryFor(QListWidgetItem *item, QString &labelOut) const {
        if (Files::isTextItem(item)) {
            labelOut = pt::tr("Smart Text", "Smart Text");
            return "pt-typos";
        }
        const QString p = Files::path(item);
        QFileInfo fi(p);
        const QString ext = fi.suffix().toLower();
        if (isImageExt(ext)) { labelOut = pt::tr("Image Studio", "Image Studio"); return "pt-images"; }
        if (isVideoExt(ext)) { labelOut = pt::tr("Video Studio", "Video Studio"); return "pt-video"; }
        if (ext == "epub") { labelOut = pt::tr("EPUB Studio", "EPUB Studio"); return "pt-books"; }
        if (isArchiveExt(ext)) { labelOut = pt::tr("Archive Explorer", "Archive Explorer"); return "pt-archive"; }
        labelOut = pt::tr("File Hub", "File Hub");
        return "pt-files";
    }
    void stopPreviewMovie() {
        if (previewMovie) {
            previewMovie->stop();
            previewImg->setMovie(nullptr);
            delete previewMovie;
            previewMovie = nullptr;
        }
    }
    void clearPreviewBadges() {
        while (auto *it = previewBadges->takeAt(0)) {
            delete it->widget();
            delete it;
        }
    }
    void updatePreviewForSelection() {
        QListWidgetItem *activeItem = nullptr;
        if (auto *cur = files->currentItem(); cur && cur->isSelected()) {
            activeItem = cur;
        } else if (!files->selectedItems().isEmpty()) {
            activeItem = files->selectedItems().first();
        } else if (files->count() > 0) {
            activeItem = files->item(0);
        }

        const QString target = Files::path(activeItem);
        if (!activeItem || target.isEmpty()) {
            previewCurrentPath.clear();
            previewCurrentText.clear();
            previewCurrentImage = {};
            stopPreviewMovie();
            clearPreviewBadges();
            previewTitle->setText(pt::tr("Попередній перегляд", "Media Preview"));
            previewEmpty->setText(pt::tr("Оберіть файл або текст для перегляду\nабо натисніть Space для Quick Look",
                                         "Select any file or text to preview\nor press Space for Quick Look"));
            previewStack->setCurrentIndex(2);
            previewQuickLookBtn->setEnabled(false);
            previewStudioBtn->setEnabled(false);
            previewCopyImgBtn->setVisible(false);
            previewRevealBtn->setEnabled(false);
            return;
        }

        if (target == previewCurrentPath) return;
        previewCurrentPath = target;
        previewCurrentImage = {};
        previewCurrentText.clear();
        stopPreviewMovie();
        clearPreviewBadges();

        QString studioLbl;
        studioBinaryFor(activeItem, studioLbl);
        previewStudioBtn->setText(studioLbl);
        previewStudioBtn->setEnabled(true);

        if (Files::isTextItem(activeItem)) {
            const bool isUrl = Files::isUrlItem(activeItem);
            const QString txt = Files::textContent(activeItem);
            previewCurrentText = txt;
            previewTitle->setText(isUrl ? pt::tr("Вебпосилання", "Web Link") : pt::tr("Текстовий фрагмент", "Text Snippet"));
            previewTitle->setToolTip(txt.left(500));
            previewBadges->addWidget(pt::makeBadge(isUrl ? "URL" : "TEXT", "ptBadgeAccent"));
            previewBadges->addWidget(pt::makeBadge(pt::tr("%1 симв.", "%1 chars").arg(txt.size())));
            const int words = txt.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).size();
            previewBadges->addWidget(pt::makeBadge(pt::tr("%1 слів", "%1 words").arg(words)));
            previewBadges->addStretch();
            previewText->setPlainText(txt);
            previewStack->setCurrentIndex(1);
            previewQuickLookBtn->setEnabled(true);
            previewRevealBtn->setEnabled(true);
            previewCopyImgBtn->setText(pt::tr("Копіювати текст", "Copy Text"));
            previewCopyImgBtn->setVisible(true);
            return;
        }

        QFileInfo fi(target);
        previewTitle->setText(fi.fileName());
        previewTitle->setToolTip(target);
        previewQuickLookBtn->setEnabled(true);
        previewRevealBtn->setEnabled(true);
        previewCopyImgBtn->setText(pt::tr("Копіювати фото", "Copy Image"));
        previewCopyImgBtn->setVisible(false);

        previewEmpty->setText(pt::tr("Завантаження перегляду…", "Loading preview…"));
        previewStack->setCurrentIndex(2);
        pendingPreviewPath = target;
        previewDebounce.start(90);
    }
    void applyPreviewResult(const MediaPreviewData &d) {
        if (d.path != previewCurrentPath) return;
        clearPreviewBadges();
        QStringList badges = d.metaBadges;
        if (d.isDir) {
            badges.prepend(pt::tr("%1 об'єктів", "%1 items").arg(d.dirItems));
            badges.prepend(pt::tr("Тека", "Folder"));
        }
        if (d.isAnimated) badges << pt::tr("Анімація", "Animated");
        if (d.archiveEntries > 0) badges << pt::tr("%1 файлів", "%1 entries").arg(d.archiveEntries);
        for (int i = 0; i < badges.size(); ++i) {
            previewBadges->addWidget(pt::makeBadge(badges[i], i == 0 ? "ptBadgeAccent" : "ptBadge"));
        }
        previewBadges->addStretch();

        const QSize boxSize = QSize(qMax(220, previewStack->width() - 16), qMax(180, previewStack->height() - 16));
        if (d.isAnimated) {
            stopPreviewMovie();
            previewMovie = new QMovie(d.path, {}, this);
            if (previewMovie->isValid()) {
                const QSize scaled = d.image.isNull() ? boxSize : d.image.size().scaled(boxSize, Qt::KeepAspectRatio);
                previewMovie->setScaledSize(scaled);
                previewImg->setMovie(previewMovie);
                previewMovie->start();
                previewCurrentImage = d.image;
                previewCopyImgBtn->setVisible(!d.image.isNull());
                previewStack->setCurrentIndex(0);
                return;
            }
            stopPreviewMovie();
        }
        if (!d.image.isNull()) {
            previewCurrentImage = d.image;
            previewCopyImgBtn->setVisible(true);
            previewImg->setPixmap(pt::compositeOnCheckerboard(d.image, boxSize));
            previewStack->setCurrentIndex(0);
            return;
        }
        if (!d.textSnippet.isEmpty()) {
            previewText->setPlainText(d.textSnippet);
            previewStack->setCurrentIndex(1);
            return;
        }
        previewEmpty->setText(pt::tr("Натисніть «Quick Look (Space)»\nдля повного перегляду файлу.",
                                     "Click “Quick Look (Space)”\nfor full media/document preview."));
        previewStack->setCurrentIndex(2);
    }
    void syncEmptyState() {
        const int total = files->count();
        qint64 bytes = 0;
        for (int i = 0; i < total; ++i) {
            QFileInfo fi(Files::path(files->item(i)));
            if (fi.isFile()) bytes += fi.size();
        }
        dropArea->setCurrentIndex(total > 0 ? 1 : 0);
        counterBadge->setText(total > 0 ? QString("%1 · %2").arg(total).arg(pt::formatBytes(bytes)) : QStringLiteral("0"));
        dragAllBtn->setEnabled(total > 0);
        dragAllBtn->setText(total > 0
            ? pt::tr("Потягніть усі (%1)", "Drag All (%1) Out").arg(total)
            : pt::tr("Перетягування", "Drag Out"));
    }
    void transform(QByteArray format) {
        QStringList sources;
        for (auto *item : files->selectedItems()) {
            const QString p = Files::path(item);
            if (!format.isEmpty() && format != "zip") {
                if (!QFileInfo(p).isFile() || !isImageExt(QFileInfo(p).suffix().toLower())) continue;
            }
            sources << p;
        }
        if (sources.isEmpty()) return;
        QString name;
        if (format.isEmpty()) {
            if (QFileInfo(sources.first()).isDir()) {
                status->setText(pt::tr("Перейменування копії підтримується для файлів.", "Rename Copy works on files."));
                return;
            }
            name = QInputDialog::getText(this, pt::tr("Перейменувати копію", "Rename Copy"),
                                         pt::tr("Нове ім’я копії:", "New copy filename:"), QLineEdit::Normal,
                                         QFileInfo(sources.first()).fileName());
            if (name.isEmpty()) return;
            if (name == "." || name == ".." || name.contains('/') || name.contains(QChar::Null)) {
                status->setText(pt::tr("Вкажіть ім’я файлу без шляху.", "Enter a filename without path separators."));
                return;
            }
        }
        status->setText(pt::tr("Готую копії…", "Preparing staged copies…"));
        panel->setEnabled(false);
        worker.setFuture(QtConcurrent::run(stage, sources, name, format));
    }
    void paintEvent(QPaintEvent *) override {
        // Always clear outer transparent corners with CompositionMode_Source so Wayland never shows black artifacts
        QPainter p(this);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect(), Qt::transparent);
    }
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        panel->setGeometry(rect());
        if (!previewCurrentImage.isNull() && !previewMovie && previewStack && previewStack->currentIndex() == 0) {
            const QSize boxSize = QSize(qMax(220, previewStack->width() - 16), qMax(180, previewStack->height() - 16));
            previewImg->setPixmap(pt::compositeOnCheckerboard(previewCurrentImage, boxSize));
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && e->position().y() <= 54) {
            movingWindow = true;
            dragAnchor = e->pos();
            if (!layer && windowHandle()) windowHandle()->startSystemMove();
        }
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (movingWindow && layer && e->buttons().testFlag(Qt::LeftButton)) {
            QScreen *scr = layer->screen() ? layer->screen() : QGuiApplication::primaryScreen();
            if (!scr) return;
            auto bounds = scr->geometry();
            const QPoint delta = e->pos() - dragAnchor;
            if (delta.isNull()) return;
            layerOffset += delta;
            layerOffset.setX(qBound(0, layerOffset.x(), qMax(0, bounds.width() - width())));
            layerOffset.setY(qBound(0, layerOffset.y(), qMax(0, bounds.height() - height())));
            layer->setMargins({layerOffset.x(), layerOffset.y(), 0, 0});
            update();
        }
    }
    void mouseReleaseEvent(QMouseEvent *) override { movingWindow = false; }
    void dragEnterEvent(QDragEnterEvent *event) override {
        if (event->source() == files || event->source() == dragAllBtn || !hasSupportedMime(event->mimeData()) || worker.isRunning()) return;
        if (event->possibleActions() & Qt::CopyAction) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->acceptProposedAction();
        }
        panel->setProperty("dropHover", true);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
    }
    void dragLeaveEvent(QDragLeaveEvent *) override {
        panel->setProperty("dropHover", false);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
    }
    void dropEvent(QDropEvent *event) override {
        dragLeaveEvent(nullptr);
        if (!ingestPayload(extractPayload(event->mimeData()))) {
            status->setText(pt::tr("Непідтримуваний вміст перетягування.", "Unsupported drop content."));
            return;
        }
        if (event->possibleActions() & Qt::CopyAction) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->acceptProposedAction();
        }
    }
    void revealAt(std::optional<QPoint> center = std::nullopt, bool focusOnShow = false) {
        if (layer) layer->setActivateOnShow(focusOnShow);
        if (center.has_value()) position(*center);
        panel->show();
        show();
        update();
        if (!layer) {
            raise();
            activateWindow();
        }
    }
    bool eventFilter(QObject *watched, QEvent *ev) override {
        if (watched == previewImg && ev->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->button() == Qt::LeftButton && !previewCurrentPath.isEmpty()) {
                launchQuickLook(previewCurrentPath);
                return true;
            }
        }
        return QWidget::eventFilter(watched, ev);
    }
    void closeEvent(QCloseEvent *event) override {
        if (worker.isRunning()) { event->ignore(); return; }
        stopPreviewMovie();
        QWidget::closeEvent(event);
        if (!watching) QCoreApplication::quit();
    }
public:
    Shelf() : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint) {
        setWindowTitle(pt::tr("Кишеня для файлів · KDE PowerToys", "Universal Drag Shelf · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("folder-open"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAutoFillBackground(false);
        setAcceptDrops(true);
        setFixedSize(860, 520);

        const bool dark = pt::isDark(palette());
        const QColor bg = dark ? palette().color(QPalette::Window) : QColor("#fcfcfc");
        const QColor border = dark ? QColor(255, 255, 255, 42) : QColor(0, 0, 0, 38);
        panel->setObjectName("shelfPanel");
        panel->setGeometry(rect());
        panel->setStyleSheet(QString(R"(
            QFrame#shelfPanel {
                background: %1;
                border: 1.5px solid %2;
                border-radius: 14px;
            }
            QFrame#shelfPanel[dropHover="true"] {
                border: 2px solid palette(highlight);
            }
        )").arg(bg.name(QColor::HexArgb), border.name(QColor::HexArgb)));

        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(16, 14, 16, 12);
        layout->setSpacing(10);

        // Header bar (draggable to move floating shelf)
        auto *header = new QHBoxLayout;
        header->setSpacing(8);
        auto *ic = new QLabel;
        ic->setPixmap(QIcon::fromTheme("folder-open").pixmap(24, 24));
        header->addWidget(ic);
        auto *title = new QLabel("<b>" + pt::tr("Кишеня для файлів (Drag Shelf)", "Universal Drag Shelf") + "</b>");
        header->addWidget(title);
        counterBadge->setProperty("ptBadgeAccent", true);
        header->addWidget(counterBadge);
        header->addStretch();

        auto *previewToggle = new QPushButton(QIcon::fromTheme("view-preview"), pt::tr("Перегляд", "Preview"));
        previewToggle->setProperty("ptChip", true);
        previewToggle->setCheckable(true);
        previewToggle->setChecked(true);
        header->addWidget(previewToggle);

        auto *gridBtn = new QPushButton(QIcon::fromTheme("view-grid"), pt::tr("Сітка", "Grid"));
        gridBtn->setProperty("ptChip", true);
        gridBtn->setCheckable(true);
        connect(gridBtn, &QPushButton::toggled, this, [this](bool on) { files->setGridView(on); });
        header->addWidget(gridBtn);

        auto *pasteBtn = new QPushButton(QIcon::fromTheme("edit-paste"), pt::tr("Вставити", "Paste"));
        pasteBtn->setToolTip(pt::tr("Вставити файли або знімок із буфера обміну (Ctrl+V)", "Paste files or screenshot from clipboard (Ctrl+V)"));
        connect(pasteBtn, &QPushButton::clicked, this, &Shelf::pasteFromClipboard);
        header->addWidget(pasteBtn);

        auto *addBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Додати…", "Add…"));
        connect(addBtn, &QPushButton::clicked, this, [this] {
            add(QFileDialog::getOpenFileNames(this, pt::tr("Додати файли", "Add Files")));
        });
        header->addWidget(addBtn);

        auto *closeBtn = new QToolButton;
        closeBtn->setIcon(QIcon::fromTheme("window-close"));
        closeBtn->setToolTip(pt::tr("Сховати полицю (Esc)", "Hide shelf (Esc)"));
        closeBtn->setAutoRaise(true);
        connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);
        header->addWidget(closeBtn);
        layout->addLayout(header);

        // Center splitter: File list/drop zone + Rich Media Preview Pane
        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        auto *empty = new pt::DropArea(
            "document-import",
            pt::tr("Перетягніть файли, теки, текст або посилання сюди", "Drop files, folders, text, or links here"),
            pt::tr("З Dolphin, Ark, браузера чи редактора, або вставте з буфера (Ctrl+V). Натисніть Space для Quick Look.",
                   "From Dolphin, Ark, browsers, or editors, or press Ctrl+V to paste files/images/text. Press Space anytime for Quick Look."));
        empty->setAcceptDrops(false); // Bubble all drops (files, text, URLs, images) to Shelf::dropEvent
        empty->onClicked = [this] { add(QFileDialog::getOpenFileNames(this, pt::tr("Додати файли", "Add Files"))); };

        dropArea->addWidget(empty);
        dropArea->addWidget(files);
        splitter->addWidget(dropArea);

        // Right Preview Card
        previewCard = pt::makeCard(nullptr, true);
        previewCard->setMinimumWidth(290);
        auto *pvLay = new QVBoxLayout(previewCard);
        pvLay->setContentsMargins(12, 10, 12, 10);
        pvLay->setSpacing(8);

        auto *pvHead = new QHBoxLayout;
        previewTitle = new QLabel(pt::tr("Попередній перегляд", "Media Preview"));
        previewTitle->setProperty("ptSection", true);
        previewTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        pvHead->addWidget(previewTitle, 1);
        pvLay->addLayout(pvHead);

        previewBadges = new QHBoxLayout;
        previewBadges->setSpacing(5);
        pvLay->addLayout(previewBadges);

        previewStack = new QStackedWidget;
        previewImg = new QLabel;
        previewImg->setAlignment(Qt::AlignCenter);
        previewImg->setMinimumHeight(180);
        previewImg->setCursor(Qt::PointingHandCursor);
        previewImg->installEventFilter(this);
        previewImg->setToolTip(pt::tr("Клікніть або натисніть Space для повного Quick Look",
                                      "Click or press Space for full-size Quick Look preview"));

        previewText = new QPlainTextEdit;
        previewText->setReadOnly(true);
        QFont mf = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mf.setPointSize(qMax(9, mf.pointSize() - 1));
        previewText->setFont(mf);

        previewEmpty = new QLabel(pt::tr("Оберіть файл для перегляду\nабо натисніть Space для Quick Look",
                                         "Select any file to preview\nor press Space for Quick Look"));
        previewEmpty->setAlignment(Qt::AlignCenter);
        previewEmpty->setWordWrap(true);
        previewEmpty->setProperty("ptMuted", true);

        previewStack->addWidget(previewImg);
        previewStack->addWidget(previewText);
        previewStack->addWidget(previewEmpty);
        previewStack->setCurrentIndex(2);
        pvLay->addWidget(previewStack, 1);

        // Preview quick action bar
        auto *pvBtns1 = new QHBoxLayout;
        pvBtns1->setSpacing(6);
        previewQuickLookBtn = new QPushButton(QIcon::fromTheme("quickopen"), pt::tr("Quick Look (Space)", "Quick Look (Space)"));
        previewQuickLookBtn->setProperty("ptPrimary", true);
        previewQuickLookBtn->setEnabled(false);
        connect(previewQuickLookBtn, &QPushButton::clicked, this, [this] { launchQuickLook(previewCurrentPath); });

        previewRevealBtn = new QPushButton(QIcon::fromTheme("document-open-folder"), pt::tr("Показати", "Reveal"));
        previewRevealBtn->setEnabled(false);
        connect(previewRevealBtn, &QPushButton::clicked, this, [this] { pt::revealInDolphin(previewCurrentPath); });
        pvBtns1->addWidget(previewQuickLookBtn, 1);
        pvBtns1->addWidget(previewRevealBtn);
        pvLay->addLayout(pvBtns1);

        auto *pvBtns2 = new QHBoxLayout;
        pvBtns2->setSpacing(6);
        previewStudioBtn = new QPushButton(QIcon::fromTheme("applications-graphics"), pt::tr("Студія", "Open Studio"));
        previewStudioBtn->setProperty("ptChip", true);
        previewStudioBtn->setEnabled(false);
        connect(previewStudioBtn, &QPushButton::clicked, this, [this] {
            if (previewCurrentPath.isEmpty()) return;
            QListWidgetItem *item = nullptr;
            for (int i = 0; i < files->count(); ++i) {
                if (Files::path(files->item(i)) == previewCurrentPath) { item = files->item(i); break; }
            }
            if (!item) return;
            QString lbl;
            const QString bin = studioBinaryFor(item, lbl);
            if (Files::isTextItem(item)) {
                writePersistentClipboardText(Files::textContent(item));
                QProcess::startDetached(QCoreApplication::applicationDirPath() + "/" + bin, {});
            } else {
                QProcess::startDetached(QCoreApplication::applicationDirPath() + "/" + bin, {previewCurrentPath});
            }
        });

        previewCopyImgBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати фото", "Copy Image"));
        previewCopyImgBtn->setProperty("ptChip", true);
        previewCopyImgBtn->setVisible(false);
        connect(previewCopyImgBtn, &QPushButton::clicked, this, [this] {
            if (!previewCurrentText.isEmpty()) {
                writePersistentClipboardText(previewCurrentText);
                status->setText(pt::tr("Текст скопійовано в буфер обміну.", "Text copied to clipboard."));
                return;
            }
            if (previewCurrentImage.isNull()) return;
            writePersistentClipboardImage(previewCurrentImage);
            status->setText(pt::tr("Зображення скопійовано в буфер обміну.", "Image copied to clipboard."));
        });
        pvBtns2->addWidget(previewStudioBtn, 1);
        pvBtns2->addWidget(previewCopyImgBtn);
        pvLay->addLayout(pvBtns2);

        splitter->addWidget(previewCard);
        splitter->setStretchFactor(0, 3);
        splitter->setStretchFactor(1, 2);
        splitter->setSizes({490, 330});
        layout->addWidget(splitter, 1);

        connect(previewToggle, &QPushButton::toggled, this, [this](bool on) {
            previewCard->setVisible(on);
            setFixedSize(on ? 860 : 620, on ? 520 : 440);
            clampLayerMargins();
        });

        // Row 1: Primary Drag-All Handle + Transform Actions
        auto *row1 = new QHBoxLayout;
        row1->setSpacing(6);
        dragAllBtn = new DragAllHandle;
        dragAllBtn->setIcon(QIcon::fromTheme("transform-move"));
        dragAllBtn->mimeProvider = [this] { return files->buildAllMimeData(); };
        row1->addWidget(dragAllBtn);

        auto *renameBtn = new QPushButton(QIcon::fromTheme("edit-rename"), pt::tr("Копія з іменем…", "Rename Copy…"));
        connect(renameBtn, &QPushButton::clicked, this, [this] { transform({}); });
        row1->addWidget(renameBtn);

        auto *convertBtn = new QPushButton(QIcon::fromTheme("image-x-generic"), pt::tr("Конвертувати", "Convert"));
        auto *convMenu = new QMenu(convertBtn);
        for (QByteArray format : {QByteArray("png"), QByteArray("webp"), QByteArray("jpg"), QByteArray("avif")})
            if (QImageWriter::supportedImageFormats().contains(format))
                convMenu->addAction(QString::fromLatin1(format.toUpper()), [this, format] { transform(format); });
        convertBtn->setMenu(convMenu);
        row1->addWidget(convertBtn);

        auto *zipBtn = new QPushButton(QIcon::fromTheme("application-zip"), pt::tr("У ZIP", "Pack ZIP"));
        connect(zipBtn, &QPushButton::clicked, this, [this] { transform("zip"); });
        row1->addWidget(zipBtn);
        row1->addStretch();
        layout->addLayout(row1);

        // Row 2: Secondary actions & Remove / Clear (zero clipping even when Preview is collapsed)
        auto *row2 = new QHBoxLayout;
        row2->setSpacing(6);
        auto *copyPathsBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати шляхи", "Copy Paths"));
        copyPathsBtn->setProperty("ptChip", true);
        connect(copyPathsBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (auto *it : files->selectedItems()) ps << Files::path(it);
            if (ps.isEmpty()) for (int i = 0; i < files->count(); ++i) ps << Files::path(files->item(i));
            if (ps.isEmpty()) return;
            writePersistentClipboardText(ps.join('\n'));
            status->setText(pt::tr("Скопійовано шляхів: %1", "Copied %1 path(s).").arg(ps.size()));
        });
        auto *prBtn = new QPushButton(QIcon::fromTheme("edit-rename"), "PowerRename");
        prBtn->setProperty("ptChip", true);
        connect(prBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (int i = 0; i < files->count(); ++i) {
                if (!Files::isTextItem(files->item(i))) ps << Files::path(files->item(i));
            }
            if (!ps.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-rename", ps);
        });
        auto *removeBtn = new QPushButton(QIcon::fromTheme("list-remove"), pt::tr("Прибрати", "Remove"));
        removeBtn->setProperty("ptChip", true);
        removeBtn->setShortcut(QKeySequence::Delete);
        connect(removeBtn, &QPushButton::clicked, this, [this] {
            qDeleteAll(files->selectedItems());
            pruneUnusedStaged();
            syncEmptyState();
            updatePreviewForSelection();
        });
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-list"), pt::tr("Очистити", "Clear All"));
        clearBtn->setProperty("ptChip", true);
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files->clear();
            pruneUnusedStaged();
            syncEmptyState();
            updatePreviewForSelection();
        });

        row2->addWidget(copyPathsBtn);
        row2->addWidget(prBtn);
        row2->addStretch();
        row2->addWidget(removeBtn);
        row2->addWidget(clearBtn);
        layout->addLayout(row2);

        status->setProperty("ptMuted", true);
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        layout->addWidget(status);

        // Shortcuts: Esc hides, Space opens Quick Look, Ctrl+V pastes clipboard image/files
        auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        connect(esc, &QShortcut::activated, this, &QWidget::close);
        auto *spaceSc = new QShortcut(QKeySequence(Qt::Key_Space), this);
        connect(spaceSc, &QShortcut::activated, this, [this] { launchQuickLook(previewCurrentPath); });
        auto *pasteSc = new QShortcut(QKeySequence::Paste, this);
        connect(pasteSc, &QShortcut::activated, this, &Shelf::pasteFromClipboard);

        // Double-click item -> Quick Look
        connect(files, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *it) {
            if (it) launchQuickLook(Files::path(it));
        });

        // Right-click item context menu
        connect(files, &QListWidget::customContextMenuRequested, this, [this](const QPoint &ptPos) {
            auto *it = files->itemAt(ptPos);
            if (!it) return;
            const QString p = Files::path(it);
            const bool isTxt = Files::isTextItem(it);
            const bool isUrl = Files::isUrlItem(it);
            const QString txt = Files::textContent(it);
            QMenu m(this);
            m.addAction(QIcon::fromTheme("quickopen"), pt::tr("Швидкий перегляд (Space)", "Quick Look (Space)"),
                        [this, p] { launchQuickLook(p); });
            m.addAction(QIcon::fromTheme("document-open"), pt::tr("Відкрити у програмі", "Open with Default App"),
                        [p] { QDesktopServices::openUrl(QUrl::fromLocalFile(p)); });
            m.addAction(QIcon::fromTheme("document-open-folder"), pt::tr("Показати в Dolphin", "Reveal in Dolphin"),
                        [p] { pt::revealInDolphin(p); });
            m.addSeparator();
            if (isTxt) {
                m.addAction(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"), [this, txt] {
                    writePersistentClipboardText(txt);
                    status->setText(pt::tr("Текст скопійовано.", "Text copied."));
                });
                if (isUrl) {
                    m.addAction(QIcon::fromTheme("internet-web-browser"), pt::tr("Відкрити в браузері", "Open Link in Browser"),
                                [txt] { QDesktopServices::openUrl(QUrl(txt.trimmed())); });
                }
            }
            m.addAction(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати шлях", "Copy Path"), [this, p] {
                writePersistentClipboardText(p);
                status->setText(pt::tr("Шлях скопійовано.", "Path copied."));
            });
            QString studioLbl;
            const QString bin = studioBinaryFor(it, studioLbl);
            m.addAction(QIcon::fromTheme("applications-graphics"),
                        pt::tr("Відкрити в %1", "Open in %1").arg(studioLbl), [isTxt, txt, p, bin] {
                if (isTxt) {
                    writePersistentClipboardText(txt);
                    QProcess::startDetached(QCoreApplication::applicationDirPath() + "/" + bin, {});
                } else {
                    QProcess::startDetached(QCoreApplication::applicationDirPath() + "/" + bin, {p});
                }
            });
            m.addSeparator();
            m.addAction(QIcon::fromTheme("list-remove"), pt::tr("Прибрати з полиці", "Remove from Shelf"), [this, p] {
                for (int i = 0; i < files->count(); ++i) {
                    if (Files::path(files->item(i)) == p) { delete files->takeItem(i); break; }
                }
                pruneUnusedStaged();
                syncEmptyState();
                updatePreviewForSelection();
            });
            m.exec(files->viewport()->mapToGlobal(ptPos));
        });

        auto update = [=, this] {
            const int n = files->selectedItems().size();
            const bool singleFile = (n == 1 && QFileInfo(Files::path(files->selectedItems().first())).isFile());
            bool anyImage = false;
            for (auto *it : files->selectedItems()) {
                if (isImageExt(QFileInfo(Files::path(it)).suffix().toLower())) { anyImage = true; break; }
            }
            renameBtn->setEnabled(singleFile);
            convertBtn->setEnabled(anyImage);
            zipBtn->setEnabled(n > 0);
            removeBtn->setEnabled(n > 0);
            syncEmptyState();
            updatePreviewForSelection();
            status->setText(n ? pt::tr("Виділено: %1 · Space — Quick Look · Перетягніть у будь-яку програму.",
                                       "Selected: %1 · Press Space for Quick Look · Drag items or “Drag All Out” into any app.").arg(n)
                              : pt::tr("Кидайте файли або тисніть Ctrl+V — оригінали ніколи не змінюються.",
                                       "Drop files/folders or press Ctrl+V — originals are never modified."));
        };
        connect(files, &QListWidget::itemSelectionChanged, this, update);
        connect(files, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *, QListWidgetItem *) {
            updatePreviewForSelection();
        });
        update();

        connect(&worker, &QFutureWatcher<Result>::finished, this, [this] {
            panel->setEnabled(true);
            auto result = worker.result();
            if (result.paths.isEmpty()) {
                status->setText(pt::tr("Не вдалося створити копію.", "Failed to stage copy."));
                QMessageBox::warning(this, windowTitle(), result.error);
                return;
            }
            staged << QFileInfo(result.paths.first()).absolutePath();
            add(result.paths);
        });

        previewDebounce.setSingleShot(true);
        connect(&previewDebounce, &QTimer::timeout, this, [this] {
            if (!pendingPreviewPath.isEmpty() && pendingPreviewPath == previewCurrentPath) {
                previewWorker.setFuture(QtConcurrent::run(loadPreviewData, pendingPreviewPath));
            }
        });
        connect(&previewWorker, &QFutureWatcher<MediaPreviewData>::finished, this, [this] {
            applyPreviewResult(previewWorker.result());
        });

        if (QGuiApplication::platformName().startsWith("wayland")) {
            winId();
            layer = Layer::get(windowHandle());
            layer->setLayer(Layer::LayerOverlay);
            layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
            layer->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
            layer->setExclusiveZone(-1);
            layer->setActivateOnShow(false);
            if (auto *scr = QGuiApplication::primaryScreen()) {
                position(scr->availableGeometry().center());
            }

            dragProbe = new DragProbe();
            connect(dragProbe, &DragProbe::dragDetected, this, [this](const QPoint &center) {
                revealAt(center, false);
            });
            connect(dragProbe, &DragProbe::payloadDroppedEarly, this, [this](const DroppedPayload &payload, const QPoint &center) {
                revealAt(center, true);
                ingestPayload(payload);
            });
        }
        connect(&compositor, &QDBusServiceWatcher::serviceRegistered, this, &Shelf::installGesture);
    }
    ~Shelf() override {
        previewDebounce.stop();
        stopPreviewMovie();
        worker.disconnect(this);
        previewWorker.disconnect(this);
        if (worker.isRunning()) worker.waitForFinished();
        if (previewWorker.isRunning()) previewWorker.waitForFinished();
        for (auto *w : thumbWatchers) {
            w->disconnect(this);
            if (w->isRunning()) w->waitForFinished();
        }
        delete dragProbe;
        if (watching) scripting.call("unloadScript", QString(script));
        for (auto &dir : staged) QDir(dir).removeRecursively();
    }
public slots:
    Q_SCRIPTABLE void open(const QStringList &paths) { revealAt(std::nullopt, true); add(paths); }
    Q_SCRIPTABLE void watch() { watching = true; installGesture(); }
    Q_SCRIPTABLE void stopWatch() {
        if (watching) scripting.call("unloadScript", QString(script));
        watching = false;
        if (dragProbe) dragProbe->hide();
        if (!isVisible()) close();
    }
    Q_SCRIPTABLE void shake(const QString &x, const QString &y) {
        if (!watching || isVisible() || !dragProbe || dragProbe->active()) return;
        dragProbe->probeAt(QPoint(x.toInt(), y.toInt()));
    }
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-shelf");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);
    app.setQuitOnLastWindowClosed(false);
    auto args = app.arguments().mid(1);
    auto bus = QDBusConnection::sessionBus();
    bool watch = args == QStringList{"--watch"};
    bool stop = args == QStringList{"--stop-watch"};
    if (!watch && !stop) {
        for (auto &arg : args) {
            if (arg.startsWith("file://")) arg = QUrl(arg).toLocalFile();
            arg = QFileInfo(arg).absoluteFilePath();
        }
    }
    if (bus.isConnected() && !bus.registerService(service)) {
        QDBusInterface remote(service, "/Shelf", service, bus);
        auto reply = watch ? remote.call("watch") : stop ? remote.call("stopWatch") : remote.call("open", args);
        return reply.type() == QDBusMessage::ErrorMessage ? 1 : 0;
    }
    if (stop) return 0;
    Shelf shelf;
    bus.registerObject("/Shelf", &shelf, QDBusConnection::ExportScriptableSlots);
    if (watch) shelf.watch(); else shelf.open(args);
    return app.exec();
}

#include "main.moc"
