#include <QtWidgets>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <atomic>
#include <memory>
#include <utility>
#include <KZip>
#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/SyntaxHighlighter>
#include <KSyntaxHighlighting/Theme>
#ifdef PT_HAS_PDF
#include <QPdfDocument>
#include <QPdfView>
#endif
#ifdef PT_HAS_MULTIMEDIA
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QVideoWidget>
#endif
#ifdef PT_HAS_QUICK
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickWidget>
#endif
#include "../ui_kit.h"

namespace {

class PictureView : public QWidget {
    QImage img;
public:
    explicit PictureView(QImage image) : img(std::move(image)) {}
    void animate(const QString &path) {
        auto *movie = new QMovie(path, {}, this);
        movie->setScaledSize(img.size());
        connect(movie, &QMovie::frameChanged, this, [this, movie] {
            img = movie->currentImage();
            update();
        });
        movie->start();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        if (img.isNull()) return;
        const QSize s = img.size().scaled(size(), Qt::KeepAspectRatio);
        QRect r(QPoint(), s);
        r.moveCenter(rect().center());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(r, img);
    }
};

class SafeBrowser : public QTextBrowser {
public:
    SafeBrowser() {
        setOpenLinks(false);
        document()->setDocumentMargin(20);
    }
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

// Serialize expensive decoders, including across rapid file/chapter changes.
QThreadPool &previewPool() {
    static QThreadPool pool;
    return pool;
}

class PreviewPanel : public QWidget {
    std::shared_ptr<std::atomic_bool> cancelled;
public:
    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *message = new QLabel(this);

    PreviewPanel() {
        message->setAlignment(Qt::AlignCenter);
        message->setTextFormat(Qt::PlainText);
        message->setWordWrap(true);
        layout->addWidget(message);
    }
    ~PreviewPanel() override {
        if (cancelled) *cancelled = true;
    }

    template<class Load, class Show>
    void load(Load loadData, Show showData) {
        if (cancelled) *cancelled = true;
        cancelled = std::make_shared<std::atomic_bool>(false);
        message->setText(pt::tr("Завантаження…", "Loading…"));
        message->show();
        previewPool().start([stop = cancelled, loadData, showData] {
            if (*stop) return;
            auto result = loadData(*stop);
            // Only the GUI thread accesses the panel or disposes a transferred PDF.
            QMetaObject::invokeMethod(qApp, [stop, showData, result = std::move(result)]() mutable {
                if (!*stop) showData(std::move(result));
            }, Qt::QueuedConnection);
        });
    }
};

constexpr qint64 MiB = 1024 * 1024;

QByteArray epubBytes(KZip &zip, const QString &name, qint64 limit) {
    const auto *entry = zip.directory()->entry(name);
    if (!entry || !entry->isFile()) return {};
    const auto *file = static_cast<const KArchiveFile *>(entry);
    if (file->size() <= 0 || file->size() > limit) return {};
    std::unique_ptr<QIODevice> stream(file->createDevice());
    if (!stream || !stream->isReadable()) return {};
    auto bytes = stream->read(file->size() + 1);
    if (bytes.size() != file->size() || !stream->atEnd()) return {};
    return bytes;
}

// Resolve only archive paths. Never pass an author's URL to the desktop or filesystem.
QString epubPath(const QString &base, const QUrl &ref) {
    if (!ref.isValid() || !ref.isRelative() || !ref.authority().isEmpty()) return {};
    QString path = ref.path();
    if (path.isEmpty()) return base;
    if (path.startsWith('/')) path.remove(0, 1);
    else path.prepend(base.left(base.lastIndexOf('/') + 1));
    path = QDir::cleanPath(path);
    if (path == ".." || path.startsWith("../") || path.startsWith('/') || path.contains('\\') ||
        path.contains(QChar::Null) || path.size() > 1024) return {};
    return path;
}

QStringList epubChapters(KZip &zip) {
    QXmlStreamReader container(epubBytes(zip, "META-INF/container.xml", 64 * 1024));
    container.setEntityExpansionLimit(0);
    QString opf;
    while (!container.atEnd()) {
        container.readNext();
        if (container.isStartElement() && container.name() == u"rootfile") {
            opf = epubPath({}, QUrl(container.attributes().value("full-path").toString()));
            break;
        }
    }
    if (opf.isEmpty()) return {};
    QXmlStreamReader package(epubBytes(zip, opf, MiB));
    package.setEntityExpansionLimit(0);
    QHash<QString, QString> manifest;
    QStringList refs;
    while (!package.atEnd()) {
        package.readNext();
        if (!package.isStartElement()) continue;
        const auto attrs = package.attributes();
        if (package.name() == u"item") {
            const auto type = attrs.value("media-type");
            if (!type.isEmpty() && type != u"application/xhtml+xml" && type != u"text/html") continue;
            const auto path = epubPath(opf, QUrl(attrs.value("href").toString()));
            if (!path.isEmpty()) manifest.insert(attrs.value("id").toString(), path);
        } else if (package.name() == u"itemref") {
            refs << attrs.value("idref").toString();
        }
        if (manifest.size() > 4096 || refs.size() > 4096) return {};
    }
    if (package.hasError()) return {};
    QStringList chapters;
    for (const auto &id : std::as_const(refs)) {
        const auto path = manifest.take(id);
        if (!path.isEmpty()) chapters << path;
    }
    if (chapters.isEmpty()) return {};
    // Some books link to notes or a table of contents outside the spine.
    auto extra = manifest.values();
    extra.sort();
    chapters.append(extra);
    return chapters;
}

struct EpubChapter {
    QStringList chapters;
    QString html;
    QHash<QUrl, QImage> images;
    bool omittedImages = false;
};

QImage epubImage(KZip &zip, const QString &path, qint64 &bytesLeft, qint64 &pixelsLeft) {
    auto bytes = epubBytes(zip, path, qMin<qint64>(bytesLeft, 4 * MiB));
    if (bytes.isEmpty()) return {};
    bytesLeft -= bytes.size();
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto format = reader.format();
    if (format != "png" && format != "jpeg" && format != "webp" && format != "gif") return {};
    const auto size = reader.size();
    const auto pixels = qint64(size.width()) * size.height();
    if (size.isEmpty() || size.width() > 8192 || size.height() > 8192 ||
        pixels > qMin<qint64>(pixelsLeft, 4 * MiB)) return {};
    pixelsLeft -= pixels;
    auto image = reader.read();
    if (image.size() != size) return {};
    return image;
}

EpubChapter readChapter(const QString &file, QString chapter, const std::atomic_bool &stop) {
    KZip zip(file);
    if (QFileInfo(file).size() > 64 * MiB || !zip.open(QIODevice::ReadOnly) || !zip.directory()) return {};
    EpubChapter result;
    if (chapter.isEmpty()) {
        result.chapters = epubChapters(zip);
        if (result.chapters.isEmpty()) return {};
        chapter = result.chapters.first();
    }

    // Keep only passive book markup; in particular do not let QTextDocument
    // resolve original image names, stylesheets or data URLs on the UI thread.
    QXmlStreamReader xml(epubBytes(zip, chapter, 2 * MiB));
    xml.setEntityExpansionLimit(0);
    QXmlStreamWriter out(&result.html);
    static const QSet<QString> tags{"a", "p", "div", "span", "br", "hr", "img", "strong", "b", "u",
        "em", "i", "s", "sub", "sup", "code", "pre", "blockquote", "ol", "ul", "li", "h1", "h2",
        "h3", "h4", "h5", "h6", "table", "tr", "td", "th"};
    qint64 bytesLeft = 12 * MiB, pixelsLeft = 8 * MiB;
    int depth = 0, elements = 0, images = 0;
    while (!xml.atEnd()) {
        if (stop || result.html.size() > 2 * MiB) return {result.chapters};
        xml.readNext();
        if (xml.isCharacters()) {
            out.writeCharacters(xml.text().toString());
        } else if (xml.isStartElement()) {
            if (++elements > 20000 || ++depth > 64) return {result.chapters};
            const auto tag = xml.name().toString().toLower();
            if (tag == "head" || tag == "script" || tag == "style") {
                xml.skipCurrentElement();
                --depth;
                continue;
            }
            const auto attrs = xml.attributes();
            out.writeStartElement(tags.contains(tag) ? tag : QStringLiteral("span"));
            auto id = attrs.value("id");
            if (id.isEmpty() && tag == "a") id = attrs.value("name");
            if (!id.isEmpty()) out.writeAttribute("id", id.toString());
            if (tag == "a" || tag == "img") {
                const QUrl ref(attrs.value(tag == "a" ? "href" : "src").toString());
                const auto path = epubPath(chapter, ref);
                if (path.isEmpty()) continue;
                QUrl url;
                url.setScheme("epub");
                url.setPath("/" + path, QUrl::DecodedMode);
                if (tag == "a") {
                    url.setFragment(ref.fragment(QUrl::FullyDecoded), QUrl::DecodedMode);
                    out.writeAttribute("href", url.toString(QUrl::FullyEncoded));
                } else if (++images <= 64) {
                    if (!result.images.contains(url)) {
                        result.images.insert(url, epubImage(zip, path, bytesLeft, pixelsLeft));
                    }
                    if (!result.images.value(url).isNull()) out.writeAttribute("src", url.toString(QUrl::FullyEncoded));
                    else result.omittedImages = true;
                } else {
                    result.omittedImages = true;
                }
            }
        } else if (xml.isEndElement()) {
            out.writeEndElement();
            --depth;
        }
    }
    if (xml.hasError() || out.hasError()) return {result.chapters};
    return result;
}

class EpubChapterBrowser : public SafeBrowser {
public:
    QHash<QUrl, QImage> images;
    QVariant loadResource(int type, const QUrl &url) override {
        if (type == QTextDocument::ImageResource) return images.value(url);
        return {};
    }
};

class EpubView : public PreviewPanel {
    QString path;
    QStringList chapters;
    QComboBox *combo = new QComboBox(this);
    EpubChapterBrowser *view = new EpubChapterBrowser;

    void showChapter(int index, const QString &fragment = {}) {
        const auto name = chapters.value(index);
        view->hide();
        view->clear();
        view->images.clear();
        load([file = path, name](const auto &stop) { return readChapter(file, name, stop); },
             [this, fragment](EpubChapter result) {
            if (!result.chapters.isEmpty()) {
                chapters = std::move(result.chapters);
                QSignalBlocker block(combo);
                for (int i = 0; i < chapters.size(); ++i)
                    combo->addItem(QString("%1 · %2").arg(i + 1).arg(QFileInfo(chapters.at(i)).fileName()));
                combo->show();
            }
            if (result.html.isEmpty()) {
                message->setText(pt::tr("Не вдалося відкрити EPUB або розділ. Перевірте формат і розмір файлу.",
                                        "Cannot open EPUB or chapter. Check the file format and size."));
                return;
            }
            if (result.omittedImages) {
                message->setText(pt::tr("Деякі зображення завеликі або не підтримуються.",
                                        "Some images are too large or unsupported."));
            } else message->hide();
            view->images = std::move(result.images);
            view->setHtml(result.html);
            view->show();
            if (!fragment.isEmpty()) view->scrollToAnchor(fragment);
            else view->verticalScrollBar()->setValue(0);
        });
    }

public:
    explicit EpubView(const QString &file) : path(file) {
        combo->setAccessibleName(pt::tr("Розділ книги", "Book chapter"));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        layout->insertWidget(0, combo);
        layout->addWidget(view, 1);
        combo->hide();
        connect(combo, &QComboBox::currentIndexChanged, this, [this](int index) { showChapter(index); });
        connect(view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
            if (url.scheme() != "epub") return;
            const int index = chapters.indexOf(url.path().mid(1));
            if (index < 0) {
                message->setText(pt::tr("Розділ за посиланням не знайдено.", "Linked chapter not found."));
                message->show();
                return;
            }
            const auto fragment = url.fragment(QUrl::FullyDecoded);
            if (combo->currentIndex() == index) {
                if (fragment.isEmpty()) view->verticalScrollBar()->setValue(0);
                else view->scrollToAnchor(fragment);
                return;
            }
            QSignalBlocker block(combo);
            combo->setCurrentIndex(index);
            showChapter(index, fragment);
        });
        showChapter(0);
    }
};

#ifndef PT_HAS_PDF
QImage pdfFirstPage(const QString &path, const std::atomic_bool &stop) {
    QProcess process;
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start("pdftoppm", {"-png", "-scale-to", "1600", "-f", "1", "-l", "1", "-singlefile", path});
    QDeadlineTimer deadline(8000);
    QByteArray png;
    do {
        process.waitForReadyRead(50);
        if (stop || deadline.hasExpired() || process.bytesAvailable() > 12 * MiB - png.size()) {
            process.kill();
            return {};
        }
        png += process.readAllStandardOutput();
    } while (process.state() != QProcess::NotRunning);
    if (process.error() == QProcess::FailedToStart || process.exitStatus() != QProcess::NormalExit ||
        process.exitCode() != 0) return {};
    return QImage::fromData(png, "PNG");
}
#endif

QWidget *buildPdfView(const QString &path) {
    auto *panel = new PreviewPanel;
    if (QFileInfo(path).size() > 128 * MiB) {
        panel->message->setText(pt::tr("PDF завеликий для перегляду (до 128 МіБ).",
                                       "PDF too large for preview (128 MiB limit)."));
        return panel;
    }
#ifdef PT_HAS_PDF
    panel->load([path](const auto &stop) {
        auto doc = std::make_unique<QPdfDocument>(nullptr);
        // Parent the input to the document so both move to the GUI thread together.
        auto *file = new QFile(path, doc.get());
        if (file->open(QIODevice::ReadOnly) && file->size() <= 128 * MiB) doc->load(file);
        if (stop || doc->status() != QPdfDocument::Status::Ready || doc->pageCount() > 2000)
            return std::unique_ptr<QPdfDocument>{};
        doc->moveToThread(qApp->thread());
        return doc;
    }, [panel](std::unique_ptr<QPdfDocument> doc) {
        if (!doc) {
            panel->message->setText(pt::tr("Не вдалося відкрити PDF. Перевірте формат, пароль і кількість сторінок (до 2000).",
                                           "Cannot open PDF. Check format, password and page count (limit 2,000)."));
            return;
        }
        auto *view = new QPdfView(panel);
        doc->setParent(view);
        view->setDocument(doc.release());
        view->setPageMode(QPdfView::PageMode::MultiPage);
        view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        panel->message->hide();
        panel->layout->addWidget(view);
    });
#else
    panel->load([path](const auto &stop) { return pdfFirstPage(path, stop); }, [panel](QImage image) {
        if (image.isNull()) {
            panel->message->setText(pt::tr("Не вдалося показати PDF. Перевірте файл і наявність pdftoppm (Poppler).",
                                           "Cannot preview PDF. Check the file and install pdftoppm (Poppler)."));
            return;
        }
        panel->message->setText(pt::tr("Показано першу сторінку.", "Showing the first page."));
        panel->layout->addWidget(new PictureView(std::move(image)), 1);
    });
#endif
    return panel;
}

template<class Load>
QWidget *buildListing(Load load) {
    auto *panel = new PreviewPanel;
    panel->load(load, [panel](const QString &listing) {
        auto *text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setPlainText(listing);
        panel->message->hide();
        panel->layout->addWidget(text);
    });
    return panel;
}

QString archiveListing(const QString &path, const std::atomic_bool &stop) {
    QProcess p;
    p.start("bsdtar", {"-tf", path});
    QDeadlineTimer deadline(8000);
    QByteArray listing, error;
    constexpr qsizetype limit = 512 * 1024;
    do {
        p.waitForReadyRead(50);
        listing += p.readAllStandardOutput();
        error += p.readAllStandardError().left(1024 - error.size());
        if (stop || deadline.hasExpired() || listing.size() > limit) {
            p.kill();
            if (stop) return {};
            if (listing.size() > limit)
                return QString::fromUtf8(listing.left(limit)) + pt::tr("\n… Список скорочено", "\n… Listing truncated");
            return pt::tr("Час читання архіву вичерпано.", "Reading the archive timed out.");
        }
    } while (p.state() != QProcess::NotRunning);
    if (p.error() == QProcess::FailedToStart)
        return pt::tr("Не знайдено утиліту bsdtar.", "bsdtar utility is not installed.");
    if (p.exitCode() || p.exitStatus() != QProcess::NormalExit)
        return pt::tr("Не вдалося прочитати архів. %1", "Could not read archive. %1").arg(QString::fromUtf8(error).trimmed());
    return listing.isEmpty() ? pt::tr("Порожній архів", "Empty archive") : QString::fromUtf8(listing);
}

QString folderListing(const QString &path, const std::atomic_bool &stop) {
    if (!QFileInfo(path).isReadable())
        return pt::tr("Немає доступу до теки.", "Cannot read this folder.");
    QDirIterator entries(path, QDir::NoDotAndDotDot | QDir::AllEntries);
    QStringList folders, files;
    while (!stop && entries.hasNext() && folders.size() + files.size() < 2000) {
        const auto item = entries.nextFileInfo();
        if (item.isDir()) folders << item.fileName() + '/';
        else files << item.fileName() + "  ·  " + pt::formatBytes(item.size());
    }
    if (stop) return {};
    if (folders.isEmpty() && files.isEmpty()) return pt::tr("Порожня тека", "Empty folder");
    folders.sort(Qt::CaseInsensitive);
    files.sort(Qt::CaseInsensitive);
    folders.append(files);
    if (entries.hasNext()) folders << pt::tr("… Показано 2000 записів", "… Showing 2,000 entries");
    return folders.join('\n');
}

QWidget *buildFontView(const QString &path) {
    const int handle = QFontDatabase::addApplicationFont(path);
    if (handle < 0) return nullptr;
    const auto fams = QFontDatabase::applicationFontFamilies(handle);
    if (fams.isEmpty()) {
        QFontDatabase::removeApplicationFont(handle);
        return nullptr;
    }
    auto *view = new SafeBrowser;
    QObject::connect(view, &QObject::destroyed, [handle] { QFontDatabase::removeApplicationFont(handle); });
    view->setFont(QFont(fams.first(), 24));
    view->setPlainText(fams.first() + "\n\nЩе й ґедзь дзижчить над їжаком.\n"
                       "АБВГҐДЕЄЖЗИІЇЙКЛМНОПРСТУФХЦЧШЩЬЮЯ\nабвгґдеєжзиіїйклмнопрстуфхцчшщьюя\n\n"
                       "The quick brown fox jumps over the lazy dog.\n0123456789 !? — «»");
    return view;
}

QWidget *buildCodeOrDocView(const QString &path, const QString &ext) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return nullptr;
    const QByteArray raw = f.read(1024 * 1024 + 1);
    if (raw.contains('\0')) return nullptr;
    QString src = QString::fromUtf8(raw.left(1024 * 1024));
    if (raw.size() > 1024 * 1024) src += pt::tr("\n… Показано лише початок файлу", "\n… Truncated at 1 MiB");

    if (ext == "md" || ext == "markdown" || ext == "mdown") {
        auto *view = new SafeBrowser;
        view->document()->setMarkdown(src, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
        return view;
    }

    auto *edit = new QPlainTextEdit;
    edit->setReadOnly(true);
    edit->setLineWrapMode(QPlainTextEdit::NoWrap);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setPlainText(src);

    static KSyntaxHighlighting::Repository repo;
    const auto def = repo.definitionForFileName(path);
    const bool likelyMinified = (src.size() > 20000 && src.count('\n') < 10);
    if (def.isValid() && !likelyMinified) {
        auto *hl = new KSyntaxHighlighting::SyntaxHighlighter(edit->document());
        hl->setDefinition(def);
        const bool dark = pt::isDark(edit->palette());
        hl->setTheme(repo.defaultTheme(dark ? KSyntaxHighlighting::Repository::DarkTheme
                                            : KSyntaxHighlighting::Repository::LightTheme));
    }
    return edit;
}

QWidget *buildPreview(const QString &path) {
    const QFileInfo fi(path);
    if (fi.isDir())
        return buildListing([path](const auto &stop) { return folderListing(path, stop); });
    if (!fi.isFile()) return nullptr;
    const QString fn = fi.fileName().toLower();
    const QString ext = fi.suffix().toLower();
    if (ext == "epub") return new EpubView(path);
    if (ext == "pdf") return buildPdfView(path);
    if (QStringList{"ttf", "otf", "ttc", "woff", "woff2"}.contains(ext)) return buildFontView(path);
    if (QStringList{"zip", "rar", "7z", "tar", "tgz", "tbz2", "txz", "tzst", "jar", "cbz", "cbr"}.contains(ext) ||
        fn.endsWith(".tar.gz") || fn.endsWith(".tar.xz") || fn.endsWith(".tar.bz2") || fn.endsWith(".tar.zst"))
        return buildListing([path](const auto &stop) { return archiveListing(path, stop); });
#ifdef PT_HAS_QUICK
    if (QStringList{"gltf", "glb", "obj", "stl", "fbx", "dae", "ply"}.contains(ext)) {
        auto *view = new QQuickWidget;
        view->setResizeMode(QQuickWidget::SizeRootObjectToView);
        view->rootContext()->setContextProperty("modelFile", QUrl::fromLocalFile(path));
        view->rootContext()->setContextProperty("modelError", pt::tr("Не вдалося показати 3D-модель.", "Could not preview this 3D model."));
        auto *comp = new QQmlComponent(view->engine(), view);
        comp->setData(R"QML(
            import QtQuick
            import QtQuick3D
            import QtQuick3D.AssetUtils
            Item {
                View3D {
                    anchors.fill: parent
                    environment: SceneEnvironment { backgroundMode: SceneEnvironment.Color; clearColor: "#232629" }
                    PerspectiveCamera { id: cam; z: 350; clipNear: 0.1; clipFar: 5000 }
                    DirectionalLight { eulerRotation: Qt.vector3d(-35,-35,0); ambientColor: "#888888" }
                    Node {
                        id: pivot
                        property real size: Math.max(mesh.bounds.maximum.minus(mesh.bounds.minimum).length(), 0.0001)
                        scale: Qt.vector3d(1,1,1).times(200 / size)
                        RuntimeLoader { id: mesh; source: modelFile; position: bounds.maximum.plus(bounds.minimum).times(-0.5) }
                    }
                }
                Text {
                    anchors.centerIn: parent
                    visible: mesh.status === RuntimeLoader.Error
                    color: "white"
                    text: modelError
                }
                MouseArea {
                    anchors.fill: parent
                    property point last
                    onPressed: m => last = Qt.point(m.x, m.y)
                    onPositionChanged: m => { pivot.eulerRotation.y += m.x - last.x; pivot.eulerRotation.x += m.y - last.y; last = Qt.point(m.x, m.y) }
                    onWheel: w => cam.z = Math.max(10, Math.min(2500, cam.z * Math.pow(0.999, w.angleDelta.y)))
                }
            }
        )QML", QUrl());
        if (comp->status() == QQmlComponent::Ready && !comp->isError()) {
            if (QObject *obj = comp->create()) {
                view->setContent(QUrl(), comp, obj);
                return view;
            }
        }
        delete view;
    }
#endif
    const QString mime = QMimeDatabase().mimeTypeForFile(path).name();
    if (mime.startsWith("image/") || ext == "psd" || ext == "svg") {
        auto *panel = new PreviewPanel;
        panel->load([path](const auto &stop) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize size = reader.size();
            const QSize limit(2400, 2400);
            if (!size.isEmpty() && (reader.format() == "svg" || size.expandedTo(limit) != limit))
                reader.setScaledSize(size.scaled(limit, Qt::KeepAspectRatio).expandedTo({1, 1}));
            QImage image = stop ? QImage() : reader.read();
            return std::make_pair(std::move(image), reader.errorString());
        }, [panel, path, ext](auto result) {
            if (result.first.isNull()) {
                panel->message->setText(pt::tr("Не вдалося показати зображення. %1", "Could not preview image. %1").arg(result.second));
                return;
            }
            auto *view = new PictureView(std::move(result.first));
            panel->message->hide();
            panel->layout->addWidget(view);
            if (ext == "gif") view->animate(path);
        });
        return panel;
    }
#ifdef PT_HAS_MULTIMEDIA
    if (mime.startsWith("video/") || mime.startsWith("audio/")) {
        auto *panel = new QWidget;
        auto *lay = new QVBoxLayout(panel);
        // Create player BEFORE vid so Qt destroys player before QVideoWidget
        auto *player = new QMediaPlayer(panel);
        player->setAudioOutput(new QAudioOutput(player));
        if (mime.startsWith("video/")) {
            auto *vid = new QVideoWidget(panel);
            lay->addWidget(vid, 1);
            player->setVideoOutput(vid);
            QObject::connect(panel, &QObject::destroyed, player, [player] {
                player->stop();
                player->setVideoOutput(nullptr);
            });
        } else {
            auto *ic = new QLabel;
            ic->setAlignment(Qt::AlignCenter);
            ic->setPixmap(QIcon::fromTheme("audio-x-generic").pixmap(96, 96));
            lay->addStretch();
            lay->addWidget(ic);
            lay->addStretch();
        }
        auto *ctrl = new QHBoxLayout;
        auto *error = new QLabel;
        error->setTextFormat(Qt::PlainText);
        error->setWordWrap(true);
        error->hide();
        lay->addWidget(error);
        auto *play = new QPushButton(pt::tr("Відтворити", "Play"));
        auto *seek = new QSlider(Qt::Horizontal);
        seek->setAccessibleName(pt::tr("Позиція відтворення", "Playback position"));
        seek->setSingleStep(5000);
        seek->setPageStep(30000);
        seek->setEnabled(false);
        auto *time = new QLabel;
        const auto updateTime = [time, player] {
            const auto stamp = [](qint64 ms) {
                return QString("%1:%2").arg(ms / 60000).arg(ms / 1000 % 60, 2, 10, QChar('0'));
            };
            time->setText(stamp(player->position()) + " / " + stamp(player->duration()));
        };
        QObject::connect(player, &QMediaPlayer::positionChanged, time, updateTime);
        QObject::connect(player, &QMediaPlayer::durationChanged, time, updateTime);
        updateTime();
        QObject::connect(player, &QMediaPlayer::seekableChanged, seek, &QSlider::setEnabled);
        auto playbackFailed = [error, play, seek](const QString &detail) {
            error->setText(pt::tr("Відтворення неможливе. Перевірте доступ до файлу та наявність кодеків. %1",
                                  "Playback failed. Check file access and installed codecs. %1").arg(detail));
            error->show();
            play->setEnabled(false);
            seek->setEnabled(false);
        };
        QObject::connect(player, &QMediaPlayer::errorOccurred, panel,
                         [playbackFailed](QMediaPlayer::Error code, const QString &detail) {
            if (code != QMediaPlayer::NoError) playbackFailed(detail);
        });
        QObject::connect(player, &QMediaPlayer::mediaStatusChanged, panel,
                         [player, playbackFailed](QMediaPlayer::MediaStatus status) {
            if (status == QMediaPlayer::InvalidMedia) playbackFailed(player->errorString());
        });
        ctrl->addWidget(play);
        ctrl->addWidget(seek, 1);
        ctrl->addWidget(time);
        lay->addLayout(ctrl);
        QObject::connect(play, &QPushButton::clicked, player, [player] {
            if (player->isPlaying()) player->pause(); else player->play();
        });
        QObject::connect(player, &QMediaPlayer::playingChanged, play, [play](bool on) {
            play->setText(on ? pt::tr("Пауза", "Pause") : pt::tr("Відтворити", "Play"));
        });
        QObject::connect(player, &QMediaPlayer::durationChanged, seek, [seek](qint64 d) { seek->setMaximum(int(d)); });
        QObject::connect(player, &QMediaPlayer::positionChanged, seek, [seek](qint64 p) {
            if (!seek->isSliderDown()) {
                QSignalBlocker b(seek);
                seek->setValue(int(p));
            }
        });
        QObject::connect(seek, &QSlider::valueChanged, player, [player](int pos) { player->setPosition(pos); });
        player->setSource(QUrl::fromLocalFile(path));
        player->play();
        return panel;
    }
#endif
    return buildCodeOrDocView(path, ext);
}

class Viewer : public QMainWindow {
    QStringList paths;
    int index = 0;
    QAction *backAct = nullptr;
    QAction *nextAct = nullptr;
    std::shared_ptr<std::atomic_bool> scanning;

    void updateNavigation() {
        backAct->setEnabled(index > 0);
        nextAct->setEnabled(index + 1 < paths.size());
        if (paths.isEmpty()) {
            statusBar()->clearMessage();
            return;
        }
        const QFileInfo fi(paths.at(index));
        QString status = QString("%1 / %2").arg(index + 1).arg(paths.size());
        if (fi.isFile()) status += " · " + QLocale().formattedDataSize(fi.size());
        statusBar()->showMessage(status + " · " + fi.fileName());
    }

    void showMsg(const QString &msg) {
        auto *l = new QLabel(msg);
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(true);
        setCentralWidget(l);
    }

    void step(int delta) {
        if (delta && (index + delta < 0 || index + delta >= paths.size())) return;
        index += delta;
        updateNavigation();
        if (paths.isEmpty()) {
            showMsg(pt::tr("Виберіть файл для швидкого перегляду", "Select a file for Quick Look preview"));
            return;
        }
        const QString p = paths[index];
        const QFileInfo fi(p);
        setWindowTitle(fi.fileName() + " — " + pt::tr("Швидкий перегляд", "Quick Look"));
        if (auto *w = buildPreview(p)) setCentralWidget(w);
        else showMsg(pt::tr("Попередній перегляд цього формату недоступний.", "Preview unavailable for this file format."));
    }

    bool eventFilter(QObject *, QEvent *ev) override {
        if (ev->type() == QEvent::KeyPress && isActiveWindow() && !QApplication::activePopupWidget()) {
            auto *key = static_cast<QKeyEvent *>(ev);
            if (key->modifiers() != Qt::NoModifier) return false;
            const int k = key->key();
            if (k == Qt::Key_Space && (qobject_cast<QAbstractButton *>(focusWidget()) ||
                                      qobject_cast<QComboBox *>(focusWidget()))) return false;
            if (k == Qt::Key_Space || k == Qt::Key_Escape) { close(); return true; }
            if (k == Qt::Key_Left || k == Qt::Key_Right) {
                if (auto *fw = QApplication::focusWidget()) {
                    if (qobject_cast<QAbstractSlider *>(fw) || qobject_cast<QComboBox *>(fw)) return false;
                    if (auto *area = qobject_cast<QAbstractScrollArea *>(fw))
                        if (area->horizontalScrollBar()->maximum() > 0) return false;
                }
                step(k == Qt::Key_Left ? -1 : 1);
                return true;
            }
        }
        return false;
    }

public:
    explicit Viewer(const QStringList &initial) {
        resize(920, 680);
        setWindowTitle(pt::tr("Швидкий перегляд · KDE PowerToys", "Quick Look · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("document-preview"));
        auto *tb = addToolBar(pt::tr("Навігація", "Navigation"));
        tb->setMovable(false);
        auto *open = tb->addAction(QIcon::fromTheme("document-open"), pt::tr("Вибрати файл…", "Open File…"), [this] {
            const auto f = QFileDialog::getOpenFileNames(this, pt::tr("Файли", "Files"));
            if (!f.isEmpty()) load(f);
        });
        open->setShortcut(QKeySequence::Open);
        backAct = tb->addAction(QIcon::fromTheme("go-previous"), pt::tr("Назад", "Back"), [this] { step(-1); });
        nextAct = tb->addAction(QIcon::fromTheme("go-next"), pt::tr("Далі", "Next"), [this] { step(1); });
        backAct->setShortcut(QKeySequence::Back);
        nextAct->setShortcut(QKeySequence::Forward);
        statusBar()->addPermanentWidget(new QLabel(pt::tr("Пробіл / Esc — закрити", "Space / Esc — close")));
        qApp->installEventFilter(this);
        load(initial);
    }

    ~Viewer() override {
        if (scanning) *scanning = true;
    }

    void load(const QStringList &input) {
        if (scanning) *scanning = true;
        paths.clear();
        for (const auto &raw : input) {
            const QString p = raw.startsWith("file://") ? QUrl(raw).toLocalFile() : raw;
            if (QFileInfo::exists(p)) paths << QFileInfo(p).absoluteFilePath();
        }
        index = 0;
        step(0);
        if (paths.size() != 1 || !QFileInfo(paths.first()).isFile()) return;
        // Display the requested file first; scanning its siblings can be slow on a mount.
        scanning = std::make_shared<std::atomic_bool>(false);
        previewPool().start([this, stop = scanning, first = paths.first()] {
            QDirIterator entries(QFileInfo(first).absolutePath(), QDir::Files);
            QStringList siblings;
            while (!*stop && entries.hasNext()) siblings << entries.next();
            if (*stop) return;
            siblings.sort(Qt::CaseInsensitive);
            const int pos = siblings.indexOf(first);
            if (pos < 0 || *stop) return;
            QMetaObject::invokeMethod(qApp, [this, stop, pos, siblings = std::move(siblings)]() mutable {
                if (*stop) return;
                paths = std::move(siblings);
                index = pos;
                updateNavigation();
            }, Qt::QueuedConnection);
        });
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-look");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);
    previewPool().setMaxThreadCount(1);
    int result;
    {
        Viewer viewer(app.arguments().mid(1));
        viewer.show();
        result = app.exec();
    }
    previewPool().clear();
    previewPool().waitForDone();
    return result;
}
