#include <QtWidgets>
#include <QtDBus>
#include <QtConcurrentRun>
#include <KZip>
#include <LayerShellQt/Window>
#include "../theme_i18n.h"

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
        setIconSize({22, 22});
        setSpacing(2);
    }
    static QString path(QListWidgetItem *item) { return item->data(Qt::UserRole).toString(); }
    void append(const QString &path) {
        for (int i = 0; i < count(); ++i)
            if (Files::path(item(i)) == path) return;
        QFileInfo info(path);
        auto *entry = new QListWidgetItem(icons.icon(info), info.fileName(), this);
        entry->setData(Qt::UserRole, path);
        entry->setToolTip(path.toHtmlEscaped());
        entry->setSelected(true);
    }
private:
    QFileIconProvider icons;
    void startDrag(Qt::DropActions) override {
        QList<QUrl> urls;
        for (auto *entry : selectedItems()) urls << QUrl::fromLocalFile(path(entry));
        auto *mime = new QMimeData;
        mime->setUrls(urls);
        QDrag drag(this);
        drag.setMimeData(mime);
        drag.exec(Qt::CopyAction);
    }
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
        QString output = dir.filePath("Полиця.zip");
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
        if (!id.isValid() || id.value() < 0) {
            qWarning() << "KWin:" << id.error().message() << path;
            return;
        }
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
        for (auto &path : paths) {
            QFileInfo info(path);
            if (info.isFile() && info.isReadable()) files->append(info.absoluteFilePath());
            else ++skipped;
        }
        syncEmptyState();
        if (skipped) status->setText(QString("Пропущено недоступні файли або теки: %1").arg(skipped));
    }
    void syncEmptyState() {
        const int total = files->count();
        dropArea->setCurrentIndex(total > 0 ? 1 : 0);
        counterBadge->setText(QString::number(total));
    }
    void transform(QByteArray format) {
        QStringList sources;
        for (auto *item : files->selectedItems()) sources << Files::path(item);
        QString name;
        if (format.isEmpty()) {
            name = QInputDialog::getText(this, "Перейменувати копію", "Нове ім’я копії:", QLineEdit::Normal,
                                         QFileInfo(sources.first()).fileName());
            if (name.isEmpty()) return;
            if (name == "." || name == ".." || name.contains('/') || name.contains(QChar::Null)) {
                status->setText("Укажіть ім’я файлу без шляху.");
                return;
            }
        }
        status->setText("Готую копії…");
        panel->setEnabled(false);
        worker.setFuture(QtConcurrent::run(stage, sources, name, format));
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && e->position().y() <= 46) {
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
        if (event->source() == files || !event->mimeData()->hasUrls() || worker.isRunning()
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
        if (paths.isEmpty()) { status->setText("Додавайте лише локальні файли."); return; }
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
        setFixedSize(520, 360);

        const bool dark = pt::isDark(palette());
        const QColor bg = dark ? palette().color(QPalette::Window) : QColor("#fcfcfc");
        const QColor border = dark ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 36);
        const QColor subtle = dark ? QColor(255, 255, 255, 18) : QColor(0, 0, 0, 12);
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
            QFrame#emptyDrop {
                background: %3;
                border: 2px dashed %2;
                border-radius: 10px;
            }
            QLabel#countPill {
                background: palette(highlight);
                color: palette(highlighted-text);
                border-radius: 9px;
                padding: 1px 7px;
                font-size: 11px;
                font-weight: 600;
            }
        )").arg(bg.name(QColor::HexArgb), border.name(QColor::HexArgb), subtle.name(QColor::HexArgb)));

        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(10);

        // Draggable header
        auto *header = new QHBoxLayout;
        header->setSpacing(8);
        auto *ic = new QLabel;
        ic->setPixmap(QIcon::fromTheme("folder-open").pixmap(20, 20));
        header->addWidget(ic);
        auto *title = new QLabel("<b>" + pt::tr("Кишеня для файлів", "Drag Shelf") + "</b>");
        title->setToolTip(pt::tr("Перетягніть за заголовок, щоб перемістити вікно", "Drag header to move shelf"));
        header->addWidget(title);
        counterBadge->setObjectName("countPill");
        header->addWidget(counterBadge);
        header->addStretch();

        auto button = [this](QHBoxLayout *row, const QString &iconName, const QString &label, const QString &tip, auto fn) {
            auto *b = new QPushButton(QIcon::fromTheme(iconName), label);
            b->setToolTip(tip);
            b->setCursor(Qt::PointingHandCursor);
            row->addWidget(b);
            connect(b, &QPushButton::clicked, this, fn);
            return b;
        };
        button(header, "list-add", pt::tr("Додати…", "Add…"), pt::tr("Вибрати файли через діалог", "Pick files"),
               [this]{ add(QFileDialog::getOpenFileNames(this, pt::tr("Додати файли", "Add Files"))); });
        auto *closeBtn = new QToolButton;
        closeBtn->setIcon(QIcon::fromTheme("window-close"));
        closeBtn->setToolTip(pt::tr("Сховати полицю (Esc)", "Hide shelf (Esc)"));
        closeBtn->setAutoRaise(true);
        closeBtn->setCursor(Qt::PointingHandCursor);
        connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);
        header->addWidget(closeBtn);
        layout->addLayout(header);

        // Empty state vs file list
        auto *emptyFrame = new QFrame;
        emptyFrame->setObjectName("emptyDrop");
        auto *el = new QVBoxLayout(emptyFrame);
        el->setAlignment(Qt::AlignCenter);
        el->setSpacing(6);
        auto *eIcon = new QLabel;
        eIcon->setAlignment(Qt::AlignCenter);
        eIcon->setPixmap(QIcon::fromTheme("document-import").pixmap(34, 34));
        auto *eTitle = new QLabel("<b>" + pt::tr("Перетягніть файли сюди", "Drop files here") + "</b>");
        eTitle->setAlignment(Qt::AlignCenter);
        auto *eHint = new QLabel(pt::tr("З Dolphin, Ark чи браузера. Потім виділіть файли\nі перетягніть усі разом у потрібну програму.",
                                        "From Dolphin, Ark, or a browser. Then select items\nand drag them all together into any target app."));
        eHint->setAlignment(Qt::AlignCenter);
        eHint->setWordWrap(true);
        el->addWidget(eIcon);
        el->addWidget(eTitle);
        el->addWidget(eHint);

        dropArea->addWidget(emptyFrame);
        dropArea->addWidget(files);
        layout->addWidget(dropArea, 1);

        // Action bar
        auto *row = new QHBoxLayout;
        row->setSpacing(6);
        auto *rename = button(row, "edit-rename", pt::tr("Ім’я копії…", "Rename Copy…"),
                              pt::tr("Створити копію з іншою назвою перед перетягуванням", "Create a renamed staged copy"),
                              [this]{ transform({}); });
        auto *convert = new QPushButton(QIcon::fromTheme("image-x-generic"), pt::tr("Конвертувати", "Convert"));
        convert->setToolTip(pt::tr("Конвертувати виділені зображення у копії іншого формату", "Convert selected images"));
        convert->setCursor(Qt::PointingHandCursor);
        auto *menu = new QMenu(convert);
        for (QByteArray format : {QByteArray("png"), QByteArray("jpg"), QByteArray("webp"), QByteArray("bmp")})
            if (QImageWriter::supportedImageFormats().contains(format))
                menu->addAction(QString::fromLatin1(format.toUpper()), [this, format]{ transform(format); });
        convert->setMenu(menu);
        row->addWidget(convert);
        auto *zip = button(row, "application-zip", pt::tr("У ZIP", "Zip"),
                           pt::tr("Запакувати виділені файли в один архів ZIP", "Pack selected files into a ZIP"),
                           [this]{ transform("zip"); });
        row->addStretch();
        auto *remove = button(row, "list-remove", pt::tr("Прибрати", "Remove"),
                              pt::tr("Прибрати виділені з полиці (Delete)", "Remove selected (Delete)"), [this]{
            qDeleteAll(files->selectedItems());
            syncEmptyState();
        });
        remove->setShortcut(QKeySequence::Delete);
        button(row, "edit-clear-list", pt::tr("Очистити", "Clear"),
               pt::tr("Очистити полицю", "Clear shelf"), [this]{
            files->clear();
            syncEmptyState();
        });
        layout->addLayout(row);

        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        layout->addWidget(status);

        auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        connect(esc, &QShortcut::activated, this, &QWidget::close);

        auto update = [=, this]{
            int n = files->selectedItems().size();
            rename->setEnabled(n == 1);
            for (auto *b : {convert, zip, remove}) b->setEnabled(n > 0);
            syncEmptyState();
            status->setText(n ? pt::tr("Виділено: %1 · Потягніть зі списку в інше вікно (оригінали не змінюються)",
                                       "Selected: %1 · Drag out to any app (originals stay untouched)").arg(n)
                              : pt::tr("Кидайте файли з різних вікон — оригінали залишаються на місці.",
                                       "Drop files from any window — originals remain untouched."));
        };
        connect(files, &QListWidget::itemSelectionChanged, this, update);
        update();

        connect(&worker, &QFutureWatcher<Result>::finished, this, [this]{
            panel->setEnabled(true);
            auto result = worker.result();
            if (result.paths.isEmpty()) {
                status->setText("Не вдалося створити копію.");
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
    pt::applyTheme(app);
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
