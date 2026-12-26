#include <QtWidgets>
#include <QtDBus>
#include <QtConcurrentRun>
#include <QMovie>
#include <QImageReader>
#include <QImageWriter>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <memory>
#include <KZip>
#include <LayerShellQt/Window>
#include "../ui_kit.h"
#include "../clipboard.h"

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

QString stagingTemplate() {
    auto root = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (root.isEmpty()) root = QDir::tempPath();
    return QDir(root).filePath("pt-shelf-XXXXXX");
}

constexpr auto snippetMime = "application/x-kde-powertoys-shelf-snippets+json";

bool isWebLink(const QUrl &url) {
    return url.isValid() && !url.host().isEmpty()
        && (url.scheme() == "http" || url.scheme() == "https" || url.scheme() == "ftp");
}

QString unsupportedContent() {
    return pt::tr("Перетягніть локальні файли, теки, зображення, текст або посилання HTTP(S)/FTP. Можна також вставити через Ctrl+V.",
                  "Drop local files, folders, images, text or HTTP(S)/FTP links, or paste with Ctrl+V.");
}

// A URI list often comes with the same paths or URLs in text/plain. Keep
// independent text without creating an extra snippet for those aliases.
QString distinctText(const QMimeData *md, const QList<QUrl> &urls) {
    if (!md->hasText()) return {};
    const QString text = md->text();
    if (urls.isEmpty()) return text;
    QSet<QString> aliases;
    for (const auto &url : urls) {
        aliases.insert(url.toString());
        aliases.insert(url.toString(QUrl::FullyEncoded));
        if (url.isLocalFile()) aliases.insert(url.toLocalFile());
    }
    auto lines = text.split('\n');
    if (!lines.removeIf([&](const QString &line) { return aliases.contains(line.trimmed()); }))
        return text;
    return lines.join('\n');
}

bool hasSupportedMime(const QMimeData *md) {
    if (!md) return false;
    if (md->hasImage()) return true;
    const auto urls = md->urls();
    for (const auto &url : urls) {
        if (url.isLocalFile() || isWebLink(url)) return true;
    }
    return !distinctText(md, urls).trimmed().isEmpty();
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
    void dragDetected(QDropEvent *event, const QPoint &center);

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
        emit dragDetected(e, lastCenter_);
        hide();
    }
    void dragMoveEvent(QDragMoveEvent *e) override {
        if (!e->possibleActions().testFlag(Qt::CopyAction)) {
            e->ignore();
            return;
        }
        e->setDropAction(Qt::CopyAction);
        e->accept();
    }
    void dropEvent(QDropEvent *e) override {
        timeout_.stop();
        emit dragDetected(e, lastCenter_);
        hide();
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
        setAccessibleName(pt::tr("Вміст полиці", "Shelf items"));
        setDragDropMode(DragOnly);
        setMovement(QListView::Static);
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
            setGridSize({qMax(118, fontMetrics().height() * 6), 84 + fontMetrics().lineSpacing() * 2});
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
            if (Files::path(item(i)) == path) return nullptr;
        QFileInfo info(path);
        QIcon icon = icons.icon(info);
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
        entry->setToolTip(Qt::convertFromPlainText(text.left(500)));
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
        QList<QUrl> urls;
        QStringList texts;
        QJsonArray snippets;
        for (auto *entry : items) {
            if (isUrlItem(entry)) {
                const QString link = textContent(entry).trimmed();
                urls << QUrl(link);
                texts << link;
            } else {
                const QString file = path(entry);
                urls << QUrl::fromLocalFile(file);
                if (isTextItem(entry)) {
                    const QString text = textContent(entry);
                    texts << text;
                    snippets.append(QJsonObject{{"path", file}, {"text", text}});
                } else {
                    texts << file;
                }
            }
        }
        // Mixed selections offer every file and link to URI consumers. Pure
        // snippets stay plain text so editors don't insert temporary paths.
        if (snippets.size() != items.size()) mime->setUrls(urls);
        mime->setText(texts.join('\n'));
        if (!snippets.isEmpty() && items.size() > 1) {
            // Preserve snippet boundaries and identify their temporary file
            // aliases on a round trip, without requiring other apps to know it.
            mime->setData(snippetMime, QJsonDocument(snippets).toJson(QJsonDocument::Compact));
        }
        return mime;
    }
    std::function<void(const QList<QUrl> &)> exported;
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
        const auto urls = mime->urls();
        if (drag.exec(Qt::CopyAction) == Qt::CopyAction) exported(urls);
    }
};

class DragAllHandle : public QPushButton {
public:
    std::function<QMimeData *()> mimeProvider;
    std::function<void(const QList<QUrl> &)> exported;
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
                const auto urls = mime->urls();
                if (drag.exec(Qt::CopyAction) == Qt::CopyAction) exported(urls);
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
    QTemporaryDir dir(stagingTemplate());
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
    QPushButton *previewToggle = nullptr;
    QPushButton *copyPathsBtn = nullptr;
    QPushButton *clearBtn = nullptr;
    QPushButton *prBtn = nullptr;
    QLabel *previewTitle = nullptr;
    QLabel *previewMeta = nullptr;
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
    QStringList pendingPaths;
    bool copyBusy = false;
    bool closePending = false;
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
    // A recipient can consume a URI after a drop returns or Shelf closes.
    // Release only published directories to the session, never on cancel.
    void keepPaths(const QStringList &paths) {
        for (const auto &path : paths) staged.removeAll(QFileInfo(path).absolutePath());
    }
    void keepUrls(const QList<QUrl> &urls) {
        for (const auto &url : urls)
            if (url.isLocalFile()) staged.removeAll(QFileInfo(url.toLocalFile()).absolutePath());
    }
    void pruneUnusedStaged() {
        QSet<QString> usedDirs;
        for (const auto &path : std::as_const(pendingPaths)) usedDirs.insert(QFileInfo(path).absolutePath());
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
    struct AddResult {
        QListWidgetItem *last = nullptr;
        int added = 0;
        int unavailable = 0;
        int duplicates = 0;
        int unsupported = 0;
        int failedWrites = 0;
        bool invalidImage = false;

        void record(QListWidgetItem *entry) {
            if (entry) {
                last = entry;
                ++added;
            } else {
                ++failedWrites;
            }
        }
    };
    bool finishAdding(const AddResult &result) {
        if (result.last) {
            syncEmptyState();
            files->setCurrentItem(result.last, QItemSelectionModel::ClearAndSelect);
            files->setFocus();
        }
        QStringList messages;
        if (result.added)
            messages << pt::tr("Додано: %1", "Added: %1").arg(result.added);
        if (result.unavailable)
            messages << pt::tr("Недоступні файли: %1. Перевірте шлях і права читання.",
                               "Unavailable files: %1. Check paths and read permissions.").arg(result.unavailable);
        if (result.duplicates)
            messages << pt::tr("Уже на полиці: %1", "Already on shelf: %1").arg(result.duplicates);
        if (result.unsupported)
            messages << pt::tr("Пропущено посилань: %1. Використовуйте локальні файли або HTTP(S)/FTP.",
                               "Skipped links: %1. Use local files or HTTP(S)/FTP.").arg(result.unsupported);
        if (result.invalidImage)
            messages << pt::tr("Не вдалося прочитати зображення. Спробуйте файл PNG.",
                               "Cannot read image. Try a PNG file.");
        if (result.failedWrites)
            messages << pt::tr("Не збережено: %1. Перевірте вільне місце та доступ до тимчасової теки.",
                               "Failed to save: %1. Check free space and temporary folder permissions.").arg(result.failedWrites);
        status->setText(messages.isEmpty() ? unsupportedContent() : messages.join(" · "));
        return result.added > 0;
    }
    void addPath(const QString &path, AddResult &result) {
        QFileInfo info(path);
        if (!info.exists() || !info.isReadable() || (!info.isFile() && !info.isDir())) {
            ++result.unavailable;
            return;
        }
        const QString abs = info.absoluteFilePath();
        auto *entry = files->appendPath(abs);
        if (!entry) {
            ++result.duplicates;
            return;
        }
        result.record(entry);
        const QString ext = info.suffix().toLower();
        if (info.isFile() && (isImageExt(ext) || isVideoExt(ext) || ext == "epub")) {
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
    }
    void add(const QStringList &paths) {
        if (paths.isEmpty()) return;
        AddResult result;
        for (const auto &path : paths) addPath(path, result);
        finishAdding(result);
    }
    QString stageDrop(const QString &name, const auto &write) {
        QTemporaryDir dir(stagingTemplate());
        if (!dir.isValid()) return {};
        const QString out = dir.filePath(name);
        QSaveFile file(out);
        if (!file.open(QIODevice::WriteOnly) || !write(file) || !file.commit()) return {};
        dir.setAutoRemove(false);
        staged << dir.path();
        return out;
    }
    QListWidgetItem *addTextOrUrl(const QString &text, bool isUrl) {
        const QString name = isUrl ? QStringLiteral("link.txt") : sanitizeSnippetFilename(text);
        const QString out = stageDrop(name, [&text](QIODevice &file) {
            const QByteArray bytes = text.toUtf8();
            return file.write(bytes) == bytes.size();
        });
        return out.isEmpty() ? nullptr : files->appendTextSnippet(out, text, isUrl);
    }
    QListWidgetItem *addDroppedImage(const QImage &image) {
        const QString name = QString("image-%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
        const QString out = stageDrop(name, [&image](QIODevice &file) { return image.save(&file, "PNG"); });
        if (out.isEmpty()) return nullptr;
        auto *item = files->appendPath(out);
        if (item) item->setIcon(QIcon(QPixmap::fromImage(image.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
        return item;
    }
    bool ingestPayload(const QMimeData *md) {
        AddResult result;
        if (!md) return finishAdding(result);
        const auto urls = md->urls();
        QSet<QString> snippetFiles;
        if (md->hasFormat(snippetMime)) {
            const auto snippets = QJsonDocument::fromJson(md->data(snippetMime)).array();
            for (const auto &snippet : snippets) {
                const auto obj = snippet.toObject();
                const QString text = obj.value("text").toString();
                const QString path = obj.value("path").toString();
                if (path.isEmpty() || text.trimmed().isEmpty()) continue;
                snippetFiles.insert(path);
                result.record(addTextOrUrl(text, false));
            }
        }
        for (const auto &url : urls) {
            if (url.isLocalFile() && QDir::isAbsolutePath(url.toLocalFile())) {
                const QString path = url.toLocalFile();
                if (!snippetFiles.contains(path)) addPath(path, result);
            } else if (isWebLink(url)) {
                result.record(addTextOrUrl(url.toString(QUrl::FullyEncoded), true));
            } else {
                ++result.unsupported;
            }
        }
        if (md->hasImage()) {
            const auto image = qvariant_cast<QImage>(md->imageData());
            if (image.isNull()) result.invalidImage = true;
            else result.record(addDroppedImage(image));
        }
        if (snippetFiles.isEmpty()) {
            const QString text = distinctText(md, urls);
            const QString trimmed = text.trimmed();
            if (!trimmed.isEmpty())
                result.record(addTextOrUrl(text, isWebLink(QUrl(trimmed, QUrl::StrictMode))));
        }
        return finishAdding(result);
    }
    void pasteFromClipboard() {
        if (worker.isRunning()) return;
        if (auto *cb = QApplication::clipboard()) ingestPayload(cb->mimeData());
    }
    void copyData(const QByteArray &data, const QString &type, const QString &message, QStringList paths = {}) {
        if (copyBusy) {
            status->setText(pt::tr("Зачекайте завершення копіювання.", "Wait for the current copy to finish."));
            return;
        }
        copyBusy = true;
        pendingPaths = std::move(paths);
        status->setText(pt::tr("Копіювання…", "Copying…"));
        pt::writeClipboardData(this, data, type, [this, message](bool ok) {
            copyBusy = false;
            if (ok) keepPaths(pendingPaths);
            pendingPaths.clear();
            pruneUnusedStaged();
            status->setText(ok ? message : pt::copyError());
            if (closePending) close();
        });
    }
    void copyItems(bool all) {
        std::unique_ptr<QMimeData> mime(all ? files->buildAllMimeData() : files->buildMimeData(files->selectedItems()));
        if (!mime) return;
        const auto urls = mime->urls();
        const auto message = pt::tr("Вміст скопійовано.", "Copied to clipboard.");
        if (urls.isEmpty()) return copyData(mime->text().toUtf8(), {}, message);
        QStringList paths;
        QByteArray data;
        for (const auto &url : urls) {
            if (url.isLocalFile()) {
                const auto path = url.toLocalFile();
                if (!QFileInfo::exists(path)) {
                    status->setText(pt::tr("Файл більше не існує: ", "File no longer exists: ") + path);
                    return;
                }
                paths << path;
            }
            data += url.toEncoded() + "\r\n";
        }
        if (paths.isEmpty()) return copyData(mime->text().toUtf8(), {}, message);
        copyData(data, "text/uri-list", message, paths);
    }
    void launchTool(const QString &bin, const QStringList &paths) {
        QProcess process;
        process.setProgram(QCoreApplication::applicationDirPath() + "/" + bin);
        if (bin == "pt-typos") {
            // Open the staged snippet as stdin before detaching. Clearing the
            // shelf cannot invalidate the open descriptor or alter the clipboard.
            process.setStandardInputFile(paths.first());
            process.setArguments({"--stdin"});
        } else {
            process.setArguments(paths);
        }
        if (!process.startDetached()) {
            status->setText(pt::tr("Не вдалося запустити %1.", "Could not start %1.").arg(bin));
        } else if (bin != "pt-typos") {
            keepPaths(paths);
        }
    }
    void launchQuickLook(const QString &p) {
        if (!p.isEmpty()) launchTool("pt-look", {p});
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
    void updatePreviewForSelection() {
        QListWidgetItem *activeItem = nullptr;
        if (auto *cur = files->currentItem(); cur && cur->isSelected()) {
            activeItem = cur;
        } else if (!files->selectedItems().isEmpty()) {
            activeItem = files->selectedItems().first();
        }

        const QString target = Files::path(activeItem);
        if (!activeItem || target.isEmpty()) {
            previewDebounce.stop();
            previewCurrentPath.clear();
            previewCurrentText.clear();
            previewCurrentImage = {};
            stopPreviewMovie();
            previewMeta->clear();
            previewTitle->setText(pt::tr("Попередній перегляд", "Media Preview"));
            previewTitle->setToolTip({});
            previewEmpty->setText(pt::tr("Виберіть об’єкт для перегляду.", "Select an item to preview."));
            previewStack->setCurrentIndex(2);
            previewQuickLookBtn->setEnabled(false);
            previewStudioBtn->setEnabled(false);
            previewCopyImgBtn->setVisible(false);
            previewRevealBtn->setEnabled(false);
            return;
        }

        if (target == previewCurrentPath) return;
        previewDebounce.stop();
        previewCurrentPath = target;
        previewCurrentImage = {};
        previewCurrentText.clear();
        stopPreviewMovie();
        previewMeta->clear();

        QString studioLbl;
        studioBinaryFor(activeItem, studioLbl);
        previewStudioBtn->setText(studioLbl);
        previewStudioBtn->setEnabled(true);

        if (Files::isTextItem(activeItem)) {
            const bool isUrl = Files::isUrlItem(activeItem);
            const QString txt = Files::textContent(activeItem);
            previewCurrentText = txt;
            previewTitle->setText(isUrl ? pt::tr("Вебпосилання", "Web Link") : pt::tr("Текстовий фрагмент", "Text Snippet"));
            previewTitle->setToolTip(Qt::convertFromPlainText(txt.left(500)));
            previewMeta->setText(pt::tr("%1 симв.", "%1 chars").arg(txt.size()));
            previewText->setPlainText(txt);
            previewStack->setCurrentIndex(1);
            previewQuickLookBtn->setEnabled(true);
            previewRevealBtn->setEnabled(true);
            previewCopyImgBtn->setText(pt::tr("Копіювати текст", "Copy Text"));
            previewCopyImgBtn->setToolTip({});
            previewCopyImgBtn->setVisible(true);
            return;
        }

        QFileInfo fi(target);
        previewTitle->setText(fi.fileName());
        previewTitle->setToolTip(target);
        previewQuickLookBtn->setEnabled(true);
        previewRevealBtn->setEnabled(true);
        previewCopyImgBtn->setText(pt::tr("Копія перегляду", "Copy Preview"));
        previewCopyImgBtn->setToolTip(pt::tr("Копіювати зменшене зображення перегляду.", "Copy the scaled preview image."));
        previewCopyImgBtn->setVisible(false);

        previewEmpty->setText(pt::tr("Завантаження перегляду…", "Loading preview…"));
        previewStack->setCurrentIndex(2);
        if (!previewCard->isHidden()) {
            pendingPreviewPath = target;
            previewDebounce.start(90);
        }
    }
    void applyPreviewResult(const MediaPreviewData &d) {
        if (d.path != previewCurrentPath || previewCard->isHidden() || !isVisible()) return;
        QStringList badges = d.metaBadges;
        if (d.isDir) {
            badges.prepend(pt::tr("%1 об'єктів", "%1 items").arg(d.dirItems));
            badges.prepend(pt::tr("Тека", "Folder"));
        }
        if (d.isAnimated) badges << pt::tr("Анімація", "Animated");
        if (d.archiveEntries > 0) badges << pt::tr("%1 файлів", "%1 entries").arg(d.archiveEntries);
        previewMeta->setText(badges.join(" · "));

        const QSize boxSize = (previewStack->size() - QSize(16, 16)).expandedTo(QSize(1, 1));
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
        previewEmpty->setText(pt::tr("Натисніть Space у списку, щоб відкрити Quick Look.",
                                     "Press Space in the list to open Quick Look."));
        previewStack->setCurrentIndex(2);
    }
    void syncEmptyState() {
        const int total = files->count();
        qint64 bytes = 0;
        bool hasFiles = false;
        for (int i = 0; i < total; ++i) {
            if (!Files::isTextItem(files->item(i))) hasFiles = true;
            QFileInfo fi(Files::path(files->item(i)));
            if (fi.isFile()) bytes += fi.size();
        }
        dropArea->setCurrentIndex(total > 0 ? 1 : 0);
        prBtn->setEnabled(hasFiles);
        clearBtn->setEnabled(total > 0);
        copyPathsBtn->setEnabled(total > 0);
        previewToggle->setEnabled(total > 0);
        previewCard->setVisible(total > 0 && previewToggle->isChecked());
        counterBadge->setText(total > 0 ? QString("%1 · %2").arg(total).arg(pt::formatBytes(bytes)) : QStringLiteral("0"));
        dragAllBtn->setEnabled(total > 0);
        if (isVisible()) {
            fitPanel();
            clampLayerMargins();
        }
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
    bool canCopy(QDropEvent *event) {
        event->ignore();
        if (event->source() == files || event->source() == dragAllBtn) return false;
        if (worker.isRunning()) {
            status->setText(pt::tr("Дочекайтеся завершення копіювання й повторіть спробу.",
                                   "Wait for the current copy to finish, then try again."));
            return false;
        }
        if (!event->possibleActions().testFlag(Qt::CopyAction)) {
            status->setText(pt::tr("Полиця лише копіює. Утримуйте Ctrl або скопіюйте й вставте через Ctrl+V.",
                                   "Shelf only copies. Hold Ctrl while dragging, or copy and paste with Ctrl+V."));
            return false;
        }
        return true;
    }
    bool prepareDrop(QDropEvent *event) {
        if (!canCopy(event)) return false;
        if (!hasSupportedMime(event->mimeData())) {
            status->setText(unsupportedContent());
            return false;
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return true;
    }
    void dragEnterEvent(QDragEnterEvent *event) override {
        if (!prepareDrop(event)) return;
        panel->setProperty("dropHover", true);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
    }
    void dragMoveEvent(QDragMoveEvent *event) override {
        if (!canCopy(event)) return;
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
    void dragLeaveEvent(QDragLeaveEvent *) override {
        panel->setProperty("dropHover", false);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
    }
    void dropEvent(QDropEvent *event) override {
        dragLeaveEvent(nullptr);
        if (!canCopy(event) || !ingestPayload(event->mimeData())) return;
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
    void fitPanel(QScreen *target = nullptr) {
        if (!target) target = screen();
        const bool preview = !previewCard->isHidden();
        QSize size = preview ? QSize(860, 520) : QSize(640, 440);
        size = size.expandedTo(panel->minimumSizeHint());
        if (target) size = size.boundedTo(target->availableGeometry().size());
        setFixedSize(size);
    }
    void revealAt(std::optional<QPoint> center = std::nullopt, bool focusOnShow = false) {
        closePending = false;
        if (layer) layer->setActivateOnShow(focusOnShow);
        fitPanel(center ? QGuiApplication::screenAt(*center) : nullptr);
        if (center.has_value()) position(*center);
        panel->show();
        show();
        updatePreviewForSelection();
        if (focusOnShow) dropArea->currentWidget()->setFocus();
        update();
        if (!layer) {
            raise();
            activateWindow();
        }
    }
    bool eventFilter(QObject *watched, QEvent *ev) override {
        if (watched == previewStack && ev->type() == QEvent::Resize &&
            !previewCurrentImage.isNull() && previewStack->currentIndex() == 0) {
            const auto size = (previewStack->size() - QSize(16, 16)).expandedTo(QSize(1, 1));
            if (previewMovie) previewMovie->setScaledSize(previewCurrentImage.size().scaled(size, Qt::KeepAspectRatio));
            else previewImg->setPixmap(pt::compositeOnCheckerboard(previewCurrentImage, size));
        }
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
        if (worker.isRunning() || copyBusy) {
            closePending = true;
            event->ignore();
            return;
        }
        closePending = false;
        previewDebounce.stop();
        previewCurrentPath.clear();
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
        panel->setObjectName("shelfPanel");
        panel->setGeometry(rect());
        panel->setStyleSheet(QStringLiteral(R"(
            QFrame#shelfPanel {
                background: palette(window);
                border: 1px solid palette(mid);
                border-radius: 14px;
            }
            QFrame#shelfPanel[dropHover="true"] {
                border: 2px solid palette(highlight);
            }
        )"));

        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(16, 14, 16, 12);
        layout->setSpacing(10);

        // Header bar (draggable to move floating shelf)
        auto *header = new QHBoxLayout;
        header->setSpacing(8);
        auto *ic = new QLabel;
        ic->setPixmap(QIcon::fromTheme("folder-open").pixmap(24, 24));
        header->addWidget(ic);
        auto *title = new QLabel(pt::tr("Полиця", "Drag Shelf"));
        title->setProperty("ptSection", true);
        header->addWidget(title);
        counterBadge->setProperty("ptBadgeAccent", true);
        header->addWidget(counterBadge);
        header->addStretch();

        previewToggle = new QPushButton(QIcon::fromTheme("view-preview"), pt::tr("Перегляд", "Preview"));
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
        pasteBtn->setToolTip(pt::tr("Вставити з буфера обміну (Ctrl+V)", "Paste from clipboard (Ctrl+V)"));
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
        closeBtn->setAccessibleName(closeBtn->toolTip());
        closeBtn->setFocusPolicy(Qt::StrongFocus);
        connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);
        header->addWidget(closeBtn);
        layout->addLayout(header);

        // Center splitter: File list/drop zone + Rich Media Preview Pane
        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        files->setMinimumWidth(150);
        auto *empty = new pt::DropArea(
            "document-import",
            pt::tr("Перетягніть сюди файли, текст або посилання", "Drop files, text or links here"),
            pt::tr("Натисніть, щоб додати файли, або вставте з буфера (Ctrl+V).",
                   "Click to add files or paste from the clipboard (Ctrl+V)."));
        empty->setAcceptDrops(false); // Bubble all drops (files, text, URLs, images) to Shelf::dropEvent
        empty->onClicked = [this] { add(QFileDialog::getOpenFileNames(this, pt::tr("Додати файли", "Add Files"))); };

        dropArea->addWidget(empty);
        dropArea->addWidget(files);
        splitter->addWidget(dropArea);

        // Right Preview Card
        previewCard = pt::makeCard(nullptr, true);
        auto *pvLay = new QVBoxLayout(previewCard);
        pvLay->setContentsMargins(12, 10, 12, 10);
        pvLay->setSpacing(8);

        auto *pvHead = new QHBoxLayout;
        previewTitle = new QLabel(pt::tr("Попередній перегляд", "Media Preview"));
        previewTitle->setProperty("ptSection", true);
        previewTitle->setTextFormat(Qt::PlainText);
        previewTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        pvHead->addWidget(previewTitle, 1);
        pvLay->addLayout(pvHead);

        previewMeta = new QLabel;
        previewMeta->setProperty("ptMuted", true);
        previewMeta->setTextFormat(Qt::PlainText);
        previewMeta->setWordWrap(true);
        pvLay->addWidget(previewMeta);

        previewStack = new QStackedWidget;
        previewStack->installEventFilter(this);
        previewImg = new QLabel;
        previewImg->setAlignment(Qt::AlignCenter);
        previewImg->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        previewImg->setCursor(Qt::PointingHandCursor);
        previewImg->installEventFilter(this);
        previewImg->setToolTip(pt::tr("Клікніть або натисніть Space для повного Quick Look",
                                      "Click or press Space for full-size Quick Look preview"));

        previewText = new QPlainTextEdit;
        previewText->setReadOnly(true);
        previewText->setAcceptDrops(false);
        previewText->setAccessibleName(pt::tr("Перегляд тексту", "Text preview"));
        previewText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

        previewEmpty = new QLabel;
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
        previewQuickLookBtn = new QPushButton(QIcon::fromTheme("quickopen"), "Quick Look");
        previewQuickLookBtn->setToolTip(pt::tr("Швидкий перегляд (Space)", "Quick Look (Space)"));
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
            launchTool(bin, {previewCurrentPath});
        });

        previewCopyImgBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копія перегляду", "Copy Preview"));
        previewCopyImgBtn->setProperty("ptChip", true);
        previewCopyImgBtn->setVisible(false);
        connect(previewCopyImgBtn, &QPushButton::clicked, this, [this] {
            if (!previewCurrentText.isEmpty())
                return copyData(previewCurrentText.toUtf8(), {}, pt::tr("Текст скопійовано.", "Text copied."));
            if (previewCurrentImage.isNull()) return;
            QByteArray png;
            QBuffer buffer(&png);
            if (!buffer.open(QIODevice::WriteOnly) || !previewCurrentImage.save(&buffer, "PNG")) {
                status->setText(pt::tr("Не вдалося створити PNG.", "Could not create the PNG."));
                return;
            }
            copyData(png, "image/png", pt::tr("Перегляд скопійовано.", "Preview copied."));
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
            stopPreviewMovie();
            previewCurrentPath.clear();
            fitPanel();
            updatePreviewForSelection();
            clampLayerMargins();
        });

        // Row 1: Primary Drag-All Handle + Transform Actions
        auto *row1 = new QHBoxLayout;
        row1->setSpacing(6);
        dragAllBtn = new DragAllHandle;
        dragAllBtn->setText(pt::tr("Перетягти все", "Drag All"));
        dragAllBtn->setIcon(QIcon::fromTheme("transform-move"));
        dragAllBtn->mimeProvider = [this] { return files->buildAllMimeData(); };
        dragAllBtn->setToolTip(pt::tr("Перетягніть усе в іншу програму або натисніть, щоб скопіювати.",
                                      "Drag everything into another app or click to copy all."));
        dragAllBtn->exported = files->exported = [this](const QList<QUrl> &urls) { keepUrls(urls); };
        connect(dragAllBtn, &QPushButton::clicked, this, [this] { copyItems(true); });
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
        copyPathsBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати шляхи", "Copy Paths"));
        copyPathsBtn->setProperty("ptChip", true);
        connect(copyPathsBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (auto *it : files->selectedItems()) ps << Files::path(it);
            if (ps.isEmpty()) for (int i = 0; i < files->count(); ++i) ps << Files::path(files->item(i));
            if (ps.isEmpty()) return;
            copyData(ps.join('\n').toUtf8(), {}, pt::tr("Скопійовано шляхів: %1", "Copied %1 path(s).").arg(ps.size()), ps);
        });
        prBtn = new QPushButton(QIcon::fromTheme("edit-rename"), "PowerRename");
        prBtn->setProperty("ptChip", true);
        connect(prBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (int i = 0; i < files->count(); ++i) {
                if (!Files::isTextItem(files->item(i))) ps << Files::path(files->item(i));
            }
            if (!ps.isEmpty()) launchTool("pt-rename", ps);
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
        clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-list"), pt::tr("Очистити", "Clear All"));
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
        auto *spaceSc = new QShortcut(QKeySequence(Qt::Key_Space), files);
        spaceSc->setContext(Qt::WidgetShortcut);
        auto *copySc = new QShortcut(QKeySequence::Copy, files);
        copySc->setContext(Qt::WidgetShortcut);
        connect(copySc, &QShortcut::activated, this, [this] { copyItems(false); });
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
                        [this, p] {
                if (QDesktopServices::openUrl(QUrl::fromLocalFile(p))) keepPaths({p});
                else status->setText(pt::tr("Не вдалося відкрити файл.", "Could not open the file."));
            });
            m.addAction(QIcon::fromTheme("document-open-folder"), pt::tr("Показати в Dolphin", "Reveal in Dolphin"),
                        [p] { pt::revealInDolphin(p); });
            m.addSeparator();
            if (isTxt) {
                m.addAction(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"), [this, txt] {
                    copyData(txt.toUtf8(), {}, pt::tr("Текст скопійовано.", "Text copied."));
                });
                if (isUrl) {
                    m.addAction(QIcon::fromTheme("internet-web-browser"), pt::tr("Відкрити в браузері", "Open Link in Browser"),
                                [txt] { QDesktopServices::openUrl(QUrl(txt.trimmed())); });
                }
            }
            m.addAction(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати шлях", "Copy Path"), [this, p] {
                copyData(p.toUtf8(), {}, pt::tr("Шлях скопійовано.", "Path copied."), {p});
            });
            QString studioLbl;
            const QString bin = studioBinaryFor(it, studioLbl);
            m.addAction(QIcon::fromTheme("applications-graphics"),
                        pt::tr("Відкрити в %1", "Open in %1").arg(studioLbl), [this, p, bin] {
                launchTool(bin, {p});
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
            const auto selected = files->selectedItems();
            const int n = selected.size();
            const bool singleFile = n == 1 && QFileInfo(Files::path(selected.first())).isFile();
            bool anyImage = false;
            for (auto *it : selected) {
                if (isImageExt(QFileInfo(Files::path(it)).suffix().toLower())) { anyImage = true; break; }
            }
            renameBtn->setEnabled(singleFile);
            convertBtn->setEnabled(anyImage);
            zipBtn->setEnabled(n > 0);
            removeBtn->setEnabled(n > 0);
            updatePreviewForSelection();
            status->setText(n ? pt::tr("Вибрано: %1 · Space — перегляд · Ctrl+C — копіювати",
                                       "Selected: %1 · Space to preview · Ctrl+C to copy").arg(n)
                              : pt::tr("Прибирання з полиці не видаляє оригіналів.", "Removing items leaves originals untouched."));
        };
        connect(files, &QListWidget::itemSelectionChanged, this, update);
        connect(files, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *, QListWidgetItem *) {
            updatePreviewForSelection();
        });
        syncEmptyState();
        update();

        connect(&worker, &QFutureWatcher<Result>::finished, this, [this] {
            panel->setEnabled(true);
            if (closePending) QTimer::singleShot(0, this, &QWidget::close);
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
            // Borrow the probe's event synchronously so it reports the actual
            // staging result to the source, including an early button release.
            connect(dragProbe, &DragProbe::dragDetected, this, [this](QDropEvent *event, const QPoint &center) {
                const bool dropping = event->type() == QEvent::Drop;
                revealAt(center, dropping);
                if (dropping) dropEvent(event);
                else prepareDrop(event);
            }, Qt::DirectConnection);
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
