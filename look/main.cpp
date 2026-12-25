#include <QtWidgets>
#include <QDomDocument>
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
#include "../theme_i18n.h"

namespace {

class PictureView : public QWidget {
    QImage img;
public:
    explicit PictureView(const QString &path) {
        QImageReader r(path);
        r.setAutoTransform(true);
        if (r.format() == "svg") r.setScaledSize(r.size().scaled(2400, 2400, Qt::KeepAspectRatio));
        img = r.read();
    }
    bool valid() const { return !img.isNull(); }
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

class EpubChapterBrowser : public SafeBrowser {
public:
    QString bookPath, chapterName;
    QVariant loadResource(int type, const QUrl &url) override {
        if (type == QTextDocument::ImageResource && url.isRelative()) {
            KZip zip(bookPath);
            if (zip.open(QIODevice::ReadOnly)) {
                const QString dir = QFileInfo(chapterName).path();
                const QString target = QDir::cleanPath((dir == "." || dir.isEmpty()) ? url.path() : dir + "/" + url.path());
                if (const auto *e = zip.directory()->entry(target); e && e->isFile())
                    return QImage::fromData(static_cast<const KArchiveFile *>(e)->data());
            }
        }
        return {};
    }
};

QWidget *buildEpubView(const QString &path) {
    KZip zip(path);
    if (!zip.open(QIODevice::ReadOnly)) return nullptr;
    auto readEntry = [&](const QString &p) -> QByteArray {
        const auto *e = zip.directory()->entry(p);
        return (e && e->isFile()) ? static_cast<const KArchiveFile *>(e)->data() : QByteArray{};
    };
    QDomDocument cont;
    if (!cont.setContent(readEntry("META-INF/container.xml"), QDomDocument::ParseOption::UseNamespaceProcessing)) return nullptr;
    const auto rf = cont.elementsByTagName("rootfile");
    if (rf.isEmpty()) return nullptr;
    const QString opfPath = rf.at(0).toElement().attribute("full-path");
    QDomDocument opf;
    if (!opf.setContent(readEntry(opfPath), QDomDocument::ParseOption::UseNamespaceProcessing)) return nullptr;
    QMap<QString, QString> manifest;
    const QString baseDir = QFileInfo(opfPath).path();
    const auto items = opf.elementsByTagName("item");
    for (int i = 0; i < items.count(); ++i) {
        const auto el = items.at(i).toElement();
        const QString href = QUrl::fromPercentEncoding(el.attribute("href").toUtf8());
        manifest[el.attribute("id")] = QDir::cleanPath((baseDir == "." || baseDir.isEmpty()) ? href : baseDir + "/" + href);
    }
    QStringList spine;
    const auto refs = opf.elementsByTagName("itemref");
    for (int i = 0; i < refs.count(); ++i) {
        const QString p = manifest.value(refs.at(i).toElement().attribute("idref"));
        if (!p.isEmpty()) spine << p;
    }
    if (spine.isEmpty()) return nullptr;

    auto *panel = new QWidget;
    auto *lay = new QVBoxLayout(panel);
    auto *combo = new QComboBox;
    for (int i = 0; i < spine.size(); ++i)
        combo->addItem(QString("%1 · %2").arg(i + 1).arg(QFileInfo(spine[i]).fileName()));
    auto *view = new EpubChapterBrowser;
    view->bookPath = path;
    lay->addWidget(combo);
    lay->addWidget(view, 1);

    auto showChap = [path, spine, view](int idx) {
        if (idx < 0 || idx >= spine.size()) return;
        view->chapterName = spine[idx];
        KZip z(path);
        if (z.open(QIODevice::ReadOnly)) {
            if (const auto *e = z.directory()->entry(view->chapterName); e && e->isFile())
                view->setHtml(QString::fromUtf8(static_cast<const KArchiveFile *>(e)->data()));
        }
    };
    QObject::connect(combo, &QComboBox::currentIndexChanged, panel, showChap);
    showChap(0);
    return panel;
}

QWidget *buildArchiveView(const QString &path) {
    auto *text = new QPlainTextEdit(pt::tr("Читання архіву…", "Reading archive…"));
    text->setReadOnly(true);
    auto *p = new QProcess(text);
    QObject::connect(p, &QProcess::finished, text, [p, text](int code) {
        auto out = p->readAllStandardOutput();
        if (code) out += p->readAllStandardError();
        if (out.size() > 1024 * 1024) out = out.left(1024 * 1024) + "\n…";
        text->setPlainText(out.isEmpty() ? pt::tr("Порожній архів", "Empty archive") : QString::fromUtf8(out));
    });
    p->start("bsdtar", {"-tf", path});
    return text;
}

QWidget *buildFontView(const QString &path) {
    const int handle = QFontDatabase::addApplicationFont(path);
    if (handle < 0) return nullptr;
    const auto fams = QFontDatabase::applicationFontFamilies(handle);
    if (fams.isEmpty()) return nullptr;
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
    if (def.isValid()) {
        auto *hl = new KSyntaxHighlighting::SyntaxHighlighter(edit->document());
        hl->setDefinition(def);
        const bool dark = pt::isDark(edit->palette());
        hl->setTheme(repo.defaultTheme(dark ? KSyntaxHighlighting::Repository::DarkTheme
                                            : KSyntaxHighlighting::Repository::LightTheme));
    }
    return edit;
}

QWidget *buildPreview(const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == "epub") return buildEpubView(path);
    if (ext == "pdf") {
#ifdef PT_HAS_PDF
        auto *view = new QPdfView;
        auto *doc = new QPdfDocument(view);
        if (doc->load(path) != QPdfDocument::Error::None) { delete view; return nullptr; }
        view->setDocument(doc);
        view->setPageMode(QPdfView::PageMode::MultiPage);
        view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        return view;
#else
        QProcess p;
        p.start("pdftoppm", {"-png", "-f", "1", "-l", "1", "-singlefile", path, "-"});
        if (p.waitForFinished(8000) && p.exitCode() == 0) {
            QPixmap pix;
            if (pix.loadFromData(p.readAllStandardOutput(), "PNG")) {
                auto *lbl = new QLabel;
                lbl->setAlignment(Qt::AlignCenter);
                lbl->setPixmap(pix.scaled(860, 620, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                return lbl;
            }
        }
        return nullptr;
#endif
    }
    if (QStringList{"ttf", "otf", "ttc", "woff", "woff2"}.contains(ext)) return buildFontView(path);
    if (QStringList{"zip", "rar", "7z", "tar", "tgz", "gz", "xz", "bz2", "zst", "tbz2", "txz", "jar", "cbz", "cbr"}.contains(ext))
        return buildArchiveView(path);
#ifdef PT_HAS_QUICK
    if (QStringList{"gltf", "glb", "obj", "stl", "fbx", "dae", "ply"}.contains(ext)) {
        auto *view = new QQuickWidget;
        view->setResizeMode(QQuickWidget::SizeRootObjectToView);
        view->rootContext()->setContextProperty("modelFile", QUrl::fromLocalFile(path));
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
                MouseArea {
                    anchors.fill: parent
                    property point last
                    onPressed: m => last = Qt.point(m.x, m.y)
                    onPositionChanged: m => { pivot.eulerRotation.y += m.x - last.x; pivot.eulerRotation.x += m.y - last.y; last = Qt.point(m.x, m.y) }
                    onWheel: w => cam.z = Math.max(10, Math.min(2500, cam.z * Math.pow(0.999, w.angleDelta.y)))
                }
            }
        )QML", QUrl());
        if (!comp->isError()) {
            view->setContent(QUrl(), comp, comp->create());
            return view;
        }
        delete view;
    }
#endif
    const QString mime = QMimeDatabase().mimeTypeForFile(path).name();
    if (mime.startsWith("image/") || ext == "psd" || ext == "svg") {
        auto *pv = new PictureView(path);
        if (pv->valid()) return pv;
        delete pv;
    }
#ifdef PT_HAS_MULTIMEDIA
    if (mime.startsWith("video/")) {
        auto *panel = new QWidget;
        auto *lay = new QVBoxLayout(panel);
        auto *vid = new QVideoWidget;
        lay->addWidget(vid, 1);
        auto *player = new QMediaPlayer(panel);
        player->setVideoOutput(vid);
        player->setAudioOutput(new QAudioOutput(player));
        auto *ctrl = new QHBoxLayout;
        auto *play = new QPushButton(pt::tr("Пауза", "Pause"));
        auto *seek = new QSlider(Qt::Horizontal);
        ctrl->addWidget(play);
        ctrl->addWidget(seek, 1);
        lay->addLayout(ctrl);
        QObject::connect(play, &QPushButton::clicked, player, [player] {
            if (player->isPlaying()) player->pause(); else player->play();
        });
        QObject::connect(player, &QMediaPlayer::playingChanged, play, [play](bool on) {
            play->setText(on ? pt::tr("Пауза", "Pause") : pt::tr("Відтворити", "Play"));
        });
        QObject::connect(player, &QMediaPlayer::durationChanged, seek, [seek](qint64 d) { seek->setMaximum(int(d)); });
        QObject::connect(player, &QMediaPlayer::positionChanged, seek, [seek](qint64 p) { if (!seek->isSliderDown()) seek->setValue(int(p)); });
        QObject::connect(seek, &QSlider::sliderMoved, player, &QMediaPlayer::setPosition);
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

    void showMsg(const QString &msg) {
        auto *l = new QLabel(msg);
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(true);
        setCentralWidget(l);
    }

    void step(int delta) {
        if (delta && (index + delta < 0 || index + delta >= paths.size())) return;
        index += delta;
        backAct->setEnabled(index > 0);
        nextAct->setEnabled(index + 1 < paths.size());
        if (paths.isEmpty()) {
            showMsg(pt::tr("Виберіть файл для швидкого перегляду", "Select a file for Quick Look preview"));
            return;
        }
        const QString p = paths[index];
        const QFileInfo fi(p);
        setWindowTitle(fi.fileName() + " — " + pt::tr("Швидкий перегляд", "Quick Look"));
        statusBar()->showMessage(QString("%1 / %2  ·  %3  ·  %4")
                                     .arg(index + 1).arg(paths.size())
                                     .arg(QLocale().formattedDataSize(fi.size()), fi.fileName()));
        if (auto *w = buildPreview(p)) setCentralWidget(w);
        else showMsg(pt::tr("Попередній перегляд цього формату недоступний.", "Preview unavailable for this file format."));
    }

    bool eventFilter(QObject *, QEvent *ev) override {
        if (ev->type() == QEvent::KeyPress && isActiveWindow() && !QApplication::activePopupWidget()) {
            const int k = static_cast<QKeyEvent *>(ev)->key();
            if (k == Qt::Key_Space || k == Qt::Key_Escape) { close(); return true; }
            if (k == Qt::Key_Left) { step(-1); return true; }
            if (k == Qt::Key_Right) { step(1); return true; }
        }
        return false;
    }

public:
    explicit Viewer(const QStringList &initial) {
        resize(920, 680);
        setWindowTitle(pt::tr("Швидкий перегляд · KDE PowerToys", "Quick Look · KDE PowerToys"));
        auto *tb = addToolBar("Nav");
        tb->setMovable(false);
        tb->addAction(QIcon::fromTheme("document-open"), pt::tr("Вибрати файл…", "Open File…"), [this] {
            const auto f = QFileDialog::getOpenFileNames(this, pt::tr("Файли", "Files"));
            if (!f.isEmpty()) load(f);
        });
        backAct = tb->addAction(pt::tr("← Назад", "← Back"), [this] { step(-1); });
        nextAct = tb->addAction(pt::tr("Далі →", "Next →"), [this] { step(1); });
        statusBar()->addPermanentWidget(new QLabel(pt::tr("Пробіл / Esc — закрити", "Space / Esc — close")));
        qApp->installEventFilter(this);
        load(initial);
    }

    void load(const QStringList &input) {
        paths.clear();
        for (const auto &p : input) if (QFileInfo(p).isFile()) paths << QFileInfo(p).absoluteFilePath();
        index = 0;
        if (paths.size() == 1) {
            const QFileInfo first(paths.first());
            QStringList sibs;
            for (const auto &fi : first.dir().entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase))
                sibs << fi.absoluteFilePath();
            const int pos = sibs.indexOf(first.absoluteFilePath());
            if (pos >= 0) { paths = sibs; index = pos; }
        }
        step(0);
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    Viewer viewer(app.arguments().mid(1));
    viewer.show();
    return app.exec();
}
