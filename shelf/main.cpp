#include <QtWidgets>
#include <QtDBus>
#include <QtConcurrentRun>
#include <KZip>
#include <LayerShellQt/Window>
#include "../ui_kit.h"

using Layer = LayerShellQt::Window;
constexpr auto service = "local.kdePowerToys.Shelf";
constexpr auto script = "kde-powertoys-shelf";
constexpr auto kwin = "org.kde.KWin";

class Files : public QListWidget {
public:
    Files() {
        setSelectionMode(ExtendedSelection);
        setDragEnabled(true);
        setAcceptDrops(false);
        setTextElideMode(Qt::ElideMiddle);
        setIconSize({36, 36});
        setSpacing(4);
    }
    static QString path(QListWidgetItem *item) { return item->data(Qt::UserRole).toString(); }
    void setGridView(bool grid) {
        if (grid) {
            setViewMode(QListView::IconMode);
            setResizeMode(QListView::Adjust);
            setIconSize({56, 56});
            setGridSize({104, 96});
            setWordWrap(true);
        } else {
            setViewMode(QListView::ListMode);
            setIconSize({36, 36});
            setGridSize({});
            setWordWrap(false);
        }
    }
    void append(const QString &path) {
        for (int i = 0; i < count(); ++i)
            if (Files::path(item(i)) == path) return;
        QFileInfo info(path);
        QIcon icon = icons.icon(info);
        const QString ext = info.suffix().toLower();
        if (QStringList({"png", "jpg", "jpeg", "webp", "bmp", "gif", "svg"}).contains(ext)) {
            QImageReader r(path);
            r.setAutoTransform(true);
            r.setScaledSize({64, 64});
            const QImage thumb = r.read();
            if (!thumb.isNull()) icon = QIcon(QPixmap::fromImage(thumb));
        }
        const QString label = info.fileName() + QString("  ·  %1").arg(pt::formatBytes(info.size()));
        auto *entry = new QListWidgetItem(icon, label, this);
        entry->setData(Qt::UserRole, path);
        entry->setToolTip(path);
        entry->setSelected(true);
    }
    QList<QUrl> allUrls() const {
        QList<QUrl> urls;
        for (int i = 0; i < count(); ++i) urls << QUrl::fromLocalFile(path(item(i)));
        return urls;
    }
private:
    QFileIconProvider icons;
    void startDrag(Qt::DropActions) override {
        QList<QUrl> urls;
        for (auto *entry : selectedItems()) urls << QUrl::fromLocalFile(path(entry));
        if (urls.isEmpty()) return;
        auto *mime = new QMimeData;
        mime->setUrls(urls);
        QDrag drag(this);
        drag.setMimeData(mime);
        drag.exec(Qt::CopyAction);
    }
};

class DragAllHandle : public QPushButton {
public:
    std::function<QList<QUrl>()> urlsProvider;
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
            const auto urls = urlsProvider ? urlsProvider() : QList<QUrl>{};
            if (!urls.isEmpty()) {
                auto *mime = new QMimeData;
                mime->setUrls(urls);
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
            if (!zip.addLocalFile(QFileInfo(source).canonicalFilePath(), unique(QFileInfo(source).fileName())))
                return {{}, source + ": " + zip.errorString()};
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
    QLabel *status = new QLabel;
    QLabel *counterBadge = new QLabel("0");
    DragAllHandle *dragAllBtn = nullptr;
    Layer *layer = nullptr;
    QPoint layerOffset{0, 0};
    QPoint dragAnchor;
    bool movingWindow = false;
    QTimer probe;
    bool watching = false;
    QStringList staged;
    QFutureWatcher<Result> worker;
    QDBusInterface scripting{kwin, "/Scripting", "org.kde.kwin.Scripting"};
    QDBusServiceWatcher compositor{kwin, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForRegistration};

    void installGesture() {
        if (!watching || !layer) return;
        QString path = QCoreApplication::applicationDirPath() + "/../share/kde-powertoys/shelf/shake.js";
        QDBusReply<bool> loaded = scripting.call("isScriptLoaded", QString(script));
        if (loaded.value()) return;
        QDBusReply<int> id = scripting.call("loadScript", path, QString(script));
        if (!id.isValid() || id.value() < 0) return;
        scripting.asyncCall("start");
    }
    void position(QPoint center) {
        if (!layer) return;
        QScreen *screen = QGuiApplication::screenAt(center);
        if (!screen) screen = QGuiApplication::primaryScreen();
        layer->setScreen(screen);
        auto bounds = screen->geometry();
        auto topLeft = center - bounds.topLeft() - rect().center();
        layerOffset = {qBound(0, topLeft.x(), qMax(0, bounds.width() - width())),
                       qBound(0, topLeft.y(), qMax(0, bounds.height() - height()))};
        layer->setMargins({layerOffset.x(), layerOffset.y(), 0, 0});
    }
    void add(const QStringList &paths) {
        if (paths.isEmpty()) return;
        files->clearSelection();
        int skipped = 0;
        for (const auto &path : paths) {
            QFileInfo info(path);
            if (info.isFile() && info.isReadable()) files->append(info.absoluteFilePath());
            else ++skipped;
        }
        syncEmptyState();
        if (skipped) status->setText(pt::tr("Пропущено недоступних: %1", "Skipped unavailable items: %1").arg(skipped));
    }
    void syncEmptyState() {
        const int total = files->count();
        qint64 bytes = 0;
        for (int i = 0; i < total; ++i) bytes += QFileInfo(Files::path(files->item(i))).size();
        dropArea->setCurrentIndex(total > 0 ? 1 : 0);
        counterBadge->setText(total > 0 ? QString("%1 · %2").arg(total).arg(pt::formatBytes(bytes)) : QStringLiteral("0"));
        dragAllBtn->setEnabled(total > 0);
        dragAllBtn->setText(total > 0
            ? pt::tr("Потягніть усі (%1) у програму", "Drag All (%1) Out").arg(total)
            : pt::tr("Перетягування", "Drag Out"));
    }
    void transform(QByteArray format) {
        QStringList sources;
        for (auto *item : files->selectedItems()) sources << Files::path(item);
        if (sources.isEmpty()) return;
        QString name;
        if (format.isEmpty()) {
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
            auto bounds = scr->geometry();
            layerOffset += e->pos() - dragAnchor;
            layerOffset.setX(qBound(0, layerOffset.x(), qMax(0, bounds.width() - width())));
            layerOffset.setY(qBound(0, layerOffset.y(), qMax(0, bounds.height() - height())));
            layer->setMargins({layerOffset.x(), layerOffset.y(), 0, 0});
        }
    }
    void mouseReleaseEvent(QMouseEvent *) override { movingWindow = false; }
    void dragEnterEvent(QDragEnterEvent *event) override {
        if (event->source() == files || event->source() == dragAllBtn || !event->mimeData()->hasUrls() || worker.isRunning()
            || !(event->possibleActions() & Qt::CopyAction)) return;
        event->setDropAction(Qt::CopyAction);
        event->accept();
        panel->setProperty("dropHover", true);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
        if (probe.isActive()) reveal();
    }
    void dragLeaveEvent(QDragLeaveEvent *) override {
        panel->setProperty("dropHover", false);
        panel->style()->unpolish(panel);
        panel->style()->polish(panel);
    }
    void dropEvent(QDropEvent *event) override {
        dragLeaveEvent(nullptr);
        QStringList paths;
        for (const auto &url : event->mimeData()->urls())
            if (url.isLocalFile()) paths << url.toLocalFile();
        if (paths.isEmpty()) { status->setText(pt::tr("Додавайте лише локальні файли.", "Local files only.")); return; }
        add(paths);
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
    void reveal() {
        probe.stop();
        clearMask();
        panel->show();
        show();
        if (!layer) raise();
    }
    void closeEvent(QCloseEvent *event) override {
        if (worker.isRunning()) { event->ignore(); return; }
        QWidget::closeEvent(event);
        if (!watching) QCoreApplication::quit();
    }
public:
    Shelf() : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint) {
        setWindowTitle(pt::tr("Кишеня для файлів · KDE PowerToys", "Drag Shelf · KDE PowerToys"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAcceptDrops(true);
        setFixedSize(640, 440);

        const bool dark = pt::isDark(palette());
        const QColor bg = dark ? palette().color(QPalette::Window) : QColor("#fcfcfc");
        const QColor border = dark ? QColor(255, 255, 255, 40) : QColor(0, 0, 0, 38);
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

        auto *gridBtn = new QPushButton(QIcon::fromTheme("view-grid"), pt::tr("Сітка", "Grid"));
        gridBtn->setProperty("ptChip", true);
        gridBtn->setCheckable(true);
        connect(gridBtn, &QPushButton::toggled, this, [this](bool on) { files->setGridView(on); });
        header->addWidget(gridBtn);

        auto *addBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Додати…", "Add Files…"));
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

        // Empty DropArea vs File list/grid
        auto *empty = new pt::DropArea(
            "document-import",
            pt::tr("Перетягніть файли сюди з будь-якої програми", "Drop files here from any app"),
            pt::tr("Dolphin, Ark, браузер чи інша тека. Потім скористайтесь кнопкою «Потягніть усі» або перетягуйте окремі файли.",
                   "Collect from Dolphin, Ark, or browsers. Then grab “Drag All Out” or drag individual items into any target app."));
        empty->onDropped = [this](const QStringList &p) { add(p); };
        empty->onClicked = [this] { add(QFileDialog::getOpenFileNames(this, pt::tr("Додати файли", "Add Files"))); };

        dropArea->addWidget(empty);
        dropArea->addWidget(files);
        layout->addWidget(dropArea, 1);

        // Row 1: Primary Drag-All Handle + Transform Actions (plenty of breathing room, zero clipping!)
        auto *row1 = new QHBoxLayout;
        row1->setSpacing(6);
        dragAllBtn = new DragAllHandle;
        dragAllBtn->setIcon(QIcon::fromTheme("transform-move"));
        dragAllBtn->urlsProvider = [this] { return files->allUrls(); };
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

        // Row 2: Secondary utilities + Remove / Clear
        auto *row2 = new QHBoxLayout;
        row2->setSpacing(6);
        auto *copyPathsBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати шляхи", "Copy Paths"));
        copyPathsBtn->setProperty("ptChip", true);
        connect(copyPathsBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (auto *it : files->selectedItems()) ps << Files::path(it);
            if (ps.isEmpty()) for (int i = 0; i < files->count(); ++i) ps << Files::path(files->item(i));
            if (ps.isEmpty()) return;
            QApplication::clipboard()->setText(ps.join('\n'));
            status->setText(pt::tr("Скопійовано шляхів: %1", "Copied %1 path(s).").arg(ps.size()));
        });
        auto *prBtn = new QPushButton(QIcon::fromTheme("edit-rename"), "PowerRename");
        prBtn->setProperty("ptChip", true);
        connect(prBtn, &QPushButton::clicked, this, [this] {
            QStringList ps;
            for (int i = 0; i < files->count(); ++i) ps << Files::path(files->item(i));
            if (!ps.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-rename", ps);
        });
        auto *removeBtn = new QPushButton(QIcon::fromTheme("list-remove"), pt::tr("Прибрати", "Remove"));
        removeBtn->setProperty("ptChip", true);
        removeBtn->setShortcut(QKeySequence::Delete);
        connect(removeBtn, &QPushButton::clicked, this, [this] { qDeleteAll(files->selectedItems()); syncEmptyState(); });
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-list"), pt::tr("Очистити", "Clear All"));
        clearBtn->setProperty("ptChip", true);
        connect(clearBtn, &QPushButton::clicked, this, [this] { files->clear(); syncEmptyState(); });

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

        auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        connect(esc, &QShortcut::activated, this, &QWidget::close);

        auto update = [=, this] {
            const int n = files->selectedItems().size();
            renameBtn->setEnabled(n == 1);
            convertBtn->setEnabled(n > 0);
            zipBtn->setEnabled(n > 0);
            removeBtn->setEnabled(n > 0);
            syncEmptyState();
            status->setText(n ? pt::tr("Виділено: %1 · Потягніть файли або кнопку «Потягніть усі» у будь-яку програму.",
                                       "Selected: %1 · Drag items or “Drag All Out” into any target app.").arg(n)
                              : pt::tr("Кидайте файли з будь-яких вікон — оригінали не змінюються.",
                                       "Drop files from any window — originals remain untouched."));
        };
        connect(files, &QListWidget::itemSelectionChanged, this, update);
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

        if (QGuiApplication::platformName().startsWith("wayland")) {
            winId();
            layer = Layer::get(windowHandle());
            layer->setLayer(Layer::LayerOverlay);
            layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
            layer->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
            layer->setExclusiveZone(-1);
            layer->setActivateOnShow(false);
            position(QGuiApplication::primaryScreen()->availableGeometry().center());
        }
        probe.setSingleShot(true);
        connect(&probe, &QTimer::timeout, this, &QWidget::hide);
        connect(&compositor, &QDBusServiceWatcher::serviceRegistered, this, &Shelf::installGesture);
    }
    ~Shelf() override {
        if (watching) scripting.call("unloadScript", QString(script));
        for (auto &dir : staged) QDir(dir).removeRecursively();
    }
public slots:
    void open(const QStringList &paths) { reveal(); add(paths); }
    void watch() { watching = true; installGesture(); }
    void stopWatch() {
        if (watching) scripting.call("unloadScript", QString(script));
        watching = false;
        if (!isVisible() || probe.isActive()) close();
    }
    void shake(const QString &x, const QString &y) {
        if (!watching || isVisible() || !layer) return;
        QPoint center(x.toInt(), y.toInt());
        position(center);
        panel->hide();
        setMask(QRegion(rect().adjusted(0, 85, 0, -85)));
        probe.start(340);
        show();
    }
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyModernStyle(app);
    app.setQuitOnLastWindowClosed(false);
    auto args = app.arguments().mid(1);
    auto bus = QDBusConnection::sessionBus();
    bool watch = args == QStringList{"--watch"};
    bool stop = args == QStringList{"--stop-watch"};
    if (!watch && !stop) for (auto &arg : args) arg = QFileInfo(arg).absoluteFilePath();
    if (bus.isConnected() && !bus.registerService(service)) {
        QDBusInterface remote(service, "/Shelf", service, bus);
        auto reply = watch ? remote.call("watch") : stop ? remote.call("stopWatch") : remote.call("open", args);
        return reply.type() == QDBusMessage::ErrorMessage ? 1 : 0;
    }
    if (stop) return 0;
    Shelf shelf;
    bus.registerObject("/Shelf", &shelf, QDBusConnection::ExportAllSlots);
    if (watch) shelf.watch(); else shelf.open(args);
    return app.exec();
}

#include "main.moc"
