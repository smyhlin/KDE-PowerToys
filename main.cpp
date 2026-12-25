#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <KDBusService>
#include <KGlobalAccel>
#include <KStatusNotifierItem>
#include <KWindowSystem>
#include "theme_i18n.h"
#include "tools.h"
#include <algorithm>
#include <functional>
#include <memory>

namespace {

class FitScrollArea final : public QScrollArea {
public:
    explicit FitScrollArea(QWidget *parent = nullptr) : QScrollArea(parent) {
        setWidgetResizable(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFrameShape(QFrame::NoFrame);
    }
protected:
    bool viewportEvent(QEvent *e) override {
        const bool res = QScrollArea::viewportEvent(e);
        if (e->type() == QEvent::Resize) {
            if (auto *w = widget()) w->setMaximumWidth(viewport()->width());
        }
        return res;
    }
};

QLabel *wrapLabel(const QString &text, const QString &objName = {}) {
    auto *l = new QLabel(text);
    l->setWordWrap(true);
    l->setMinimumWidth(0);
    l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (!objName.isEmpty()) l->setObjectName(objName);
    return l;
}

class ToggleSwitch final : public QAbstractButton {
public:
    explicit ToggleSwitch(QWidget *parent = nullptr) : QAbstractButton(parent) {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setToolTip(pt::tr("Увімкнути або вимкнути модуль", "Enable or disable module"));
    }

    QSize sizeHint() const override { return {42, 24}; }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = palette();
        const QRectF r = rect().adjusted(1, 1, -1, -1);
        const qreal radius = r.height() / 2.0;

        QColor track = isChecked() ? pal.color(QPalette::Highlight)
                                   : pal.color(QPalette::Mid);
        if (!isEnabled()) track.setAlpha(110);
        else if (underMouse()) track = track.lighter(isChecked() ? 112 : 115);

        p.setPen(Qt::NoPen);
        p.setBrush(track);
        p.drawRoundedRect(r, radius, radius);

        const qreal pad = 3.0;
        const qreal d = r.height() - 2.0 * pad;
        const qreal x = isChecked() ? (r.right() - pad - d) : (r.left() + pad);
        QColor knob = isChecked() ? pal.color(QPalette::HighlightedText)
                                  : QColor(pt::isDark(pal) ? "#eff0f1" : "#ffffff");
        p.setBrush(knob);
        p.drawEllipse(QRectF(x, r.top() + pad, d, d));
    }
};

QString appStyleSheet(const QPalette &pal) {
    const bool dark = pt::isDark(pal);
    const QColor winBg = pal.color(QPalette::Window);
    const QColor cardBg = dark ? pal.color(QPalette::Base).lighter(118) : QColor("#ffffff");
    const QColor cardBorder = dark ? QColor(255, 255, 255, 26) : QColor(0, 0, 0, 26);
    const QColor sidebarBg = dark ? winBg.darker(114) : QColor("#e6e9ec");
    const QColor pillBg = dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 12);
    const QColor accent = pal.color(QPalette::Highlight);
    const QString bannerRgba = QString("rgba(%1,%2,%3,%4)")
                                   .arg(accent.red()).arg(accent.green()).arg(accent.blue())
                                   .arg(dark ? "0.15" : "0.10");
    const QString bannerBorder = QString("rgba(%1,%2,%3,%4)")
                                     .arg(accent.red()).arg(accent.green()).arg(accent.blue())
                                     .arg(dark ? "0.42" : "0.35");
    const QColor muted = dark ? QColor("#9ca5ae") : QColor("#5d6770");

    return QString(R"(
        QWidget#mainWindow {
            background: %8;
        }
        QWidget#sidebar {
            background: %1;
            border-right: 1px solid %2;
        }
        QListWidget#navList {
            background: transparent;
            border: none;
            outline: none;
        }
        QListWidget#navList::item {
            padding: 8px 11px;
            margin: 2px 4px;
            border-radius: 7px;
        }
        QListWidget#navList::item:hover {
            background: %3;
        }
        QListWidget#navList::item:selected {
            background: palette(highlight);
            color: palette(highlighted-text);
            font-weight: 600;
        }
        QFrame#moduleCard, QFrame#statCard {
            background: %4;
            border: 1px solid %2;
            border-radius: 10px;
        }
        QFrame#moduleCard[disabledCard="true"] {
            border: 1px dashed %2;
        }
        QFrame#infoBanner {
            background: %5;
            border: 1px solid %6;
            border-radius: 9px;
        }
        QFrame#statusBar {
            background: %1;
            border-top: 1px solid %2;
        }
        QLabel#badgePill {
            background: %3;
            border: 1px solid %2;
            border-radius: 9px;
            padding: 2px 8px;
            font-size: 11px;
        }
        QLabel#keycap {
            background: %3;
            border: 1px solid %2;
            border-radius: 5px;
            padding: 2px 7px;
            font-family: monospace;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel#mutedText {
            color: %7;
            font-size: 12px;
        }
        QLabel#iconHolder {
            background: %3;
            border-radius: 8px;
        }
        QPushButton#quickTile {
            background: %4;
            border: 1px solid %2;
            border-radius: 10px;
            padding: 12px;
            text-align: left;
        }
        QPushButton#quickTile:hover {
            border: 1px solid palette(highlight);
            background: %5;
        }
        QLineEdit#searchBox {
            padding: 7px 10px;
            border-radius: 7px;
            border: 1px solid %2;
            background: %4;
        }
        QLineEdit#searchBox:focus {
            border: 1px solid palette(highlight);
        }
    )")
        .arg(sidebarBg.name(QColor::HexArgb),
             cardBorder.name(QColor::HexArgb),
             pillBg.name(QColor::HexArgb),
             cardBg.name(QColor::HexArgb),
             bannerRgba,
             bannerBorder,
             muted.name(QColor::HexArgb),
             winBg.name(QColor::HexArgb));
}

} // namespace

class Panel : public QWidget {
    struct Entry {
        Tool tool;
        QString category;
        int pageIndex = 0;
        QAction *action = nullptr;
        ToggleSwitch *toggle = nullptr;
        QFrame *card = nullptr;
        QKeySequenceEdit *shortcut = nullptr;
        QString searchText;
    };

    std::unique_ptr<KStatusNotifierItem> tray;
    QPointer<QMenu> menu;
    QHash<QString, QAction *> persistentActions;

    QLabel *statusIcon = nullptr;
    QLabel *statusText = nullptr;
    QLabel *sidebarSummary = nullptr;
    QListWidget *navList = nullptr;
    QLineEdit *searchBox = nullptr;
    QStackedWidget *stack = nullptr;
    QWidget *searchPage = nullptr;
    QVBoxLayout *searchResults = nullptr;
    QLabel *searchHeading = nullptr;
    QWidget *overviewContainer = nullptr;
    QVBoxLayout *overviewLayout = nullptr;
    QWidget *patchesContainer = nullptr;
    QVBoxLayout *patchesLayout = nullptr;
    QList<QJsonObject> cachedPatches;
    QList<Entry> entries;
    int lastNonSearchRow = 0;
    bool ready = false;
    bool initialBootDone = false;

    QTemporaryDir temp;
    QSettings settings;
    QProcess process;
    QProcess primaryGuard;
    QString capturePath;
    bool recognize = false;
    bool capturing = false;
    bool reopen = false;

    QIcon brandAppIcon() const {
        const QString svg = QDir(QCoreApplication::applicationDirPath())
                                .absoluteFilePath("../share/icons/hicolor/scalable/apps/powertoys.svg");
        if (QFile::exists(svg)) return QIcon(svg);
        return QIcon::fromTheme("powertoys", QIcon::fromTheme("applications-utilities"));
    }

    void report(const QString &message, bool warning = false) {
        if (statusIcon)
            statusIcon->setPixmap(QIcon::fromTheme(warning ? "dialog-warning" : "dialog-information").pixmap(16, 16));
        if (statusText)
            statusText->setText(message);
        if (!isVisible() && tray)
            tray->showMessage(windowTitle(), message, warning ? "dialog-warning" : "powertoys");
    }

    QSize safeAvailableSize() const {
        QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
        return scr ? scr->availableSize() : QSize(1280, 800);
    }

    void applyCurrentTheme(const QString &mode = {}) {
        const QString eff = mode.isEmpty() ? pt::themeSetting() : mode;
        const QPalette pal = pt::applyTheme(*qApp, eff);
        setPalette(eff == QLatin1String("auto") ? QPalette() : pal);
        setStyleSheet(appStyleSheet(pal));
        update();
    }

    QString ocrLangs() const {
        QProcess p;
        p.start("tesseract", {"--list-langs"});
        if (!p.waitForFinished(2000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            return QStringLiteral("eng");
        }
        const QStringList avail = QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
        QStringList chosen;
        for (const QString &want : {QStringLiteral("ukr"), QStringLiteral("eng"), QStringLiteral("rus")}) {
            if (avail.contains(want)) chosen << want;
        }
        return chosen.isEmpty() ? QStringLiteral("eng") : chosen.join('+');
    }

    void image(const QString &path) {
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) {
            return report(pt::tr("Файл зображення не знайдено", "Image file not found"), true);
        }
        const QString absPath = fi.absoluteFilePath();
        if (recognize) {
            report(pt::tr("Розпізнаю текст…", "Recognizing text…"));
            process.start("tesseract", {absPath, "stdout", "-l", ocrLangs()});
            return;
        }
        QPixmap pix(absPath);
        if (pix.isNull()) return report(pt::tr("Не вдалося відкрити зображення", "Failed to open image"), true);
        auto *pin = new QLabel;
        pin->setAttribute(Qt::WA_DeleteOnClose);
        pin->setWindowFlag(Qt::WindowStaysOnTopHint);
        pin->setWindowTitle(pt::tr("Знімок · KDE PowerToys", "Snapshot · KDE PowerToys"));
        pin->setPixmap(pix.scaled(pix.size().boundedTo(safeAvailableSize() * 0.8),
                                  Qt::KeepAspectRatio, Qt::SmoothTransformation));
        pin->setFixedSize(pin->pixmap().size());
        pin->addAction(pt::tr("Закрити", "Close"), QKeySequence(Qt::Key_Escape), pin, &QWidget::close);
        pin->addAction(pt::tr("Копіювати", "Copy"), QKeySequence::Copy,
                       [pix] { QApplication::clipboard()->setPixmap(pix); });
        pin->setContextMenuPolicy(Qt::ActionsContextMenu);
        pin->show();
        report(pt::tr("Знімок закріплено поверх вікон · Ctrl+C — копіювати, Esc — закрити.",
                      "Snapshot pinned on top · Ctrl+C to copy, Esc to close."));
    }

    void start(bool ocr, const QString &file = {}) {
        if (process.state() != QProcess::NotRunning)
            return report(pt::tr("Дочекайтеся завершення поточної операції",
                                 "Wait for the current operation to finish"), true);
        recognize = ocr;
        if (!file.isEmpty()) return image(file);
        if (!temp.isValid())
            return report(pt::tr("Немає доступу до тимчасової теки", "Cannot access temporary folder"), true);
        capturing = true;
        capturePath = temp.filePath("area.png");
        QFile::remove(capturePath);
        reopen = isActiveWindow();
        if (reopen) hide();
        process.start("spectacle", {"-b", "-n", "-r", "-k", "-o", capturePath});
    }

    void finish(int code, QProcess::ExitStatus exitStatus) {
        const bool ok = (exitStatus == QProcess::NormalExit && code == 0);
        if (capturing) {
            capturing = false;
            if (reopen) show();
            if (!ok || !QFile::exists(capturePath))
                return report(pt::tr("Знімок скасовано або не створено", "Capture cancelled"));
            return image(capturePath);
        }
        if (!ok)
            return report(pt::tr("Помилка OCR: ", "OCR error: ") +
                              QString::fromUtf8(process.readAllStandardError()).left(180), true);
        const auto text = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        if (text.isEmpty())
            return report(pt::tr("Тексту на зображенні не знайдено. Буфер обміну не змінено.",
                                 "No text found. Clipboard unchanged."), true);
        QApplication::clipboard()->setText(text);
        report(pt::tr("Текст розпізнано та скопійовано (%1 симв.).",
                      "Text recognized and copied (%1 chars).").arg(text.size()));
    }

    void launch(const QString &id, const QStringList &args = {}) {
        const QString path = QCoreApplication::applicationDirPath() + "/pt-" + id;
        if (!QFileInfo(path).isExecutable() || !QProcess::startDetached(path, args))
            report(pt::tr("Не вдалося запустити ", "Failed to launch ") + path, true);
    }

    void triggerTool(const Tool &tool) {
        if (tool.executable.isEmpty()) start(tool.id == "OCR");
        else launch(tool.executable, tool.args);
    }

    void background(const QString &id, bool on) {
        if (std::ranges::any_of(fileTools, [&](const Tool &tool) { return tool.id == id; })) {
            const auto installed = QDir(QCoreApplication::applicationDirPath())
                                       .absoluteFilePath("../share/kio/servicemenus/pt-" + id + ".desktop");
            const auto userDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/kio/servicemenus";
            const auto userFile = userDir + "/pt-" + id + ".desktop";
            if (QFileInfo(QFileInfo(installed).absolutePath()).isWritable()) {
                const auto hidden = installed + ".disabled";
                if (QFile::exists(installed) && QFile::exists(hidden)) QFile::remove(hidden);
                const auto source = on ? hidden : installed;
                if (QFile::exists(source) && !QFile::rename(source, on ? installed : hidden))
                    report(pt::tr("Не вдалося змінити меню Dolphin: ", "Failed to update Dolphin menu: ") + id, true);
            } else {
                // System-wide (/usr) install: override visibility cleanly in ~/.local/share/kio/servicemenus
                if (on) {
                    QFile::remove(userFile);
                } else {
                    QDir().mkpath(userDir);
                    QFile f(userFile);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write("[Desktop Entry]\nType=Service\nHidden=true\n");
                    }
                }
            }
        }
        if (id == "paste") launch(id, {on ? "--background" : "--quit"});
        if (id == "shelf") launch(id, {on ? "--watch" : "--stop-watch"});
    }

    bool isEnabled(const QString &id) const {
        return settings.value(id + "/enabled", true).toBool();
    }

    QString activeShortcut(const Tool &tool) const {
        return settings.value(tool.id + "/key", tool.shortcut).toString();
    }

    QAction *actionForTool(QMenu *group, const Tool &tool) {
        const auto icon = QIcon::fromTheme(tool.icon, QIcon::fromTheme("applications-utilities"));
        auto *act = persistentActions.value(tool.id, nullptr);
        if (!act) {
            act = new QAction(icon, tool.name.get(), this);
            act->setObjectName(tool.id);
            connect(act, &QAction::triggered, this, [this, tool] { triggerTool(tool); });
            persistentActions.insert(tool.id, act);
        } else {
            act->setText(tool.name.get());
            act->setIcon(icon);
        }
        group->addAction(act);
        return act;
    }

    QFrame *buildCard(QMenu *group, const QString &categoryName, int pageIndex, const Tool &tool) {
        const auto id = tool.id;
        const auto icon = QIcon::fromTheme(tool.icon, QIcon::fromTheme("applications-utilities"));
        const QString nameStr = tool.name.get();
        const QString detailStr = tool.detail.get();
        const QString hintStr = tool.hint.get();
        const QString badgeStr = tool.badge.get();
        const QString actionStr = tool.actionLabel.isEmpty() ? pt::tr("Відкрити", "Open") : tool.actionLabel.get();

        auto *card = new QFrame;
        card->setObjectName("moduleCard");
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(16, 14, 16, 14);
        cardLayout->setSpacing(8);

        // Top row: Icon + Title/Badge + ToggleSwitch
        auto *topRow = new QHBoxLayout;
        topRow->setSpacing(12);

        auto *iconHolder = new QLabel;
        iconHolder->setObjectName("iconHolder");
        iconHolder->setFixedSize(40, 40);
        iconHolder->setAlignment(Qt::AlignCenter);
        iconHolder->setPixmap(icon.pixmap(24, 24));
        topRow->addWidget(iconHolder, 0, Qt::AlignTop);

        auto *headCol = new QVBoxLayout;
        headCol->setSpacing(4);
        auto *title = wrapLabel(nameStr);
        auto titleFont = title->font();
        titleFont.setPointSizeF(titleFont.pointSizeF() + 1.0);
        titleFont.setBold(true);
        title->setFont(titleFont);
        headCol->addWidget(title);

        if (!badgeStr.isEmpty()) {
            auto *badgeRow = new QHBoxLayout;
            badgeRow->setSpacing(6);
            auto *badge = new QLabel(badgeStr);
            badge->setObjectName("badgePill");
            badgeRow->addWidget(badge);
            badgeRow->addStretch();
            headCol->addLayout(badgeRow);
        }
        topRow->addLayout(headCol, 1);

        auto *rightCol = new QVBoxLayout;
        rightCol->setAlignment(Qt::AlignTop | Qt::AlignRight);
        rightCol->setSpacing(3);
        auto *sw = new ToggleSwitch;
        sw->setChecked(settings.value(id + "/enabled", true).toBool());
        auto *stateLabel = new QLabel;
        stateLabel->setObjectName("mutedText");
        stateLabel->setAlignment(Qt::AlignRight);
        stateLabel->setMinimumWidth(68);
        rightCol->addWidget(sw, 0, Qt::AlignRight);
        rightCol->addWidget(stateLabel, 0, Qt::AlignRight);
        topRow->addLayout(rightCol);
        cardLayout->addLayout(topRow);

        auto *detail = wrapLabel(detailStr);
        cardLayout->addWidget(detail);
        if (!hintStr.isEmpty()) {
            cardLayout->addWidget(wrapLabel(hintStr, "mutedText"));
        }

        auto *controls = new QHBoxLayout;
        controls->setContentsMargins(0, 4, 0, 0);
        controls->setSpacing(8);

        auto *action = actionForTool(group, tool);
        auto *run = new QPushButton(icon, actionStr);
        run->setCursor(Qt::PointingHandCursor);
        connect(run, &QPushButton::clicked, action, &QAction::trigger);
        controls->addWidget(run);

        QPushButton *openFile = nullptr;
        if (tool.executable.isEmpty()) {
            openFile = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("З файлу…", "From File…"));
            openFile->setCursor(Qt::PointingHandCursor);
            connect(openFile, &QPushButton::clicked, this, [this, id] {
                auto path = QFileDialog::getOpenFileName(
                    this, pt::tr("Виберіть зображення", "Select Image"), {},
                    pt::tr("Зображення (*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff)",
                           "Images (*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff)"));
                if (!path.isEmpty()) start(id == "OCR", path);
            });
            controls->addWidget(openFile);
        }

        controls->addStretch();

        QKeySequenceEdit *shortcut = nullptr;
        QToolButton *resetKey = nullptr;
        QLabel *keyLabel = nullptr;

        if (tool.allowShortcut) {
            keyLabel = new QLabel(pt::tr("Клавіші:", "Shortcut:"));
            keyLabel->setObjectName("mutedText");
            controls->addWidget(keyLabel);

            shortcut = new QKeySequenceEdit;
            shortcut->setMaximumSequenceLength(1);
            shortcut->setClearButtonEnabled(true);
            shortcut->setFixedWidth(135);
            shortcut->setToolTip(pt::tr("Натисніть і введіть нову глобальну комбінацію клавіш",
                                        "Click and press a new global key combination"));
            shortcut->setKeySequence(QKeySequence(settings.value(id + "/key", tool.shortcut).toString()));
            controls->addWidget(shortcut);

            if (!tool.shortcut.isEmpty()) {
                resetKey = new QToolButton;
                resetKey->setIcon(QIcon::fromTheme("edit-undo"));
                resetKey->setToolTip(pt::tr("Скинути до стандартної: ", "Reset to default: ") + tool.shortcut);
                resetKey->setAutoRaise(true);
                resetKey->setCursor(Qt::PointingHandCursor);
                controls->addWidget(resetKey);
            }
        }

        cardLayout->addLayout(controls);

        const auto bind = [this, action, shortcut, resetKey, tool, id, nameStr] {
            if (!shortcut) return;
            auto *accel = KGlobalAccel::self();
            if (!tool.shortcut.isEmpty()) {
                accel->setDefaultShortcut(action, {QKeySequence(tool.shortcut)}, KGlobalAccel::NoAutoloading);
            }
            const auto seq = shortcut->keySequence();
            if (seq.isEmpty() || !action->isEnabled()) {
                accel->removeAllShortcuts(action);
            } else {
                const auto current = accel->shortcut(action);
                if (!current.contains(seq) &&
                    (!accel->setShortcut(action, {seq}, KGlobalAccel::NoAutoloading) ||
                     !accel->shortcut(action).contains(seq))) {
                    shortcut->setKeySequence(current.value(0));
                    return report(pt::tr("Комбінація зайнята іншою програмою: ",
                                         "Shortcut already in use: ") +
                                      seq.toString(QKeySequence::NativeText) + " (" + nameStr + ")",
                                  true);
                }
            }
            settings.setValue(id + "/key", seq.toString());
            if (resetKey) resetKey->setEnabled(seq.toString() != tool.shortcut && action->isEnabled());
            if (ready) refreshOverview();
        };

        if (resetKey && shortcut) {
            connect(resetKey, &QToolButton::clicked, this, [shortcut, tool, bind] {
                shortcut->setKeySequence(QKeySequence(tool.shortcut));
                bind();
            });
        }

        const auto applyState = [=, this](bool on, bool announce, bool triggerBg) {
            action->setEnabled(on);
            run->setEnabled(on);
            if (openFile) openFile->setEnabled(on);
            detail->setEnabled(on);
            title->setEnabled(on);
            iconHolder->setEnabled(on);
            if (shortcut) shortcut->setEnabled(on);
            if (keyLabel) keyLabel->setEnabled(on);
            if (resetKey) resetKey->setEnabled(on && shortcut && shortcut->keySequence().toString() != tool.shortcut);
            stateLabel->setText(on ? pt::tr("Увімкнено", "Enabled") : pt::tr("Вимкнено", "Disabled"));
            card->setProperty("disabledCard", !on);
            card->style()->unpolish(card);
            card->style()->polish(card);

            if (triggerBg) {
                settings.setValue(id + "/enabled", on);
                settings.sync();
                bind();
                background(id, on);
            } else if (!initialBootDone) {
                bind();
                background(id, on);
            }
            if (ready) {
                refreshSummary();
                refreshOverview();
            }
            if (announce) {
                report(pt::tr("«%1» %2.", "“%1” %2.")
                           .arg(nameStr, on ? pt::tr("увімкнено", "enabled") : pt::tr("вимкнено", "disabled")));
            }
        };

        connect(sw, &QAbstractButton::toggled, this, [applyState](bool on) { applyState(on, true, true); });
        if (shortcut) connect(shortcut, &QKeySequenceEdit::editingFinished, this, bind);

        entries.append({
            tool, categoryName, pageIndex, action, sw, card, shortcut,
            (nameStr + " " + detailStr + " " + hintStr + " " + badgeStr + " " +
             tool.name.uk + " " + tool.name.en + " " + tool.detail.uk + " " + tool.detail.en + " " +
             tool.hint.uk + " " + tool.hint.en + " " + tool.badge.uk + " " + tool.badge.en + " " +
             tool.shortcut + " " + activeShortcut(tool) + " " + categoryName).toLower()
        });

        applyState(sw->isChecked(), false, false);
        return card;
    }

    QWidget *buildCategoryPage(int pageIndex, const QString &title, const QString &subtitle,
                               const QString &bannerText, const QList<Tool> &tools) {
        auto *page = new QWidget;
        auto *outer = new QVBoxLayout(page);
        outer->setContentsMargins(24, 20, 24, 20);
        outer->setSpacing(14);

        auto *heading = wrapLabel(title);
        auto hf = heading->font();
        hf.setPointSize(16);
        hf.setBold(true);
        heading->setFont(hf);
        outer->addWidget(heading);

        outer->addWidget(wrapLabel(subtitle, "mutedText"));

        if (!bannerText.isEmpty()) {
            auto *banner = new QFrame;
            banner->setObjectName("infoBanner");
            auto *bl = new QHBoxLayout(banner);
            bl->setContentsMargins(12, 10, 12, 10);
            bl->setSpacing(10);
            auto *bi = new QLabel;
            bi->setPixmap(QIcon::fromTheme("dialog-information").pixmap(18, 18));
            bl->addWidget(bi, 0, Qt::AlignTop);
            bl->addWidget(wrapLabel(bannerText), 1);
            outer->addWidget(banner);
        }

        auto *group = menu ? menu->addMenu(title) : nullptr;
        for (const auto &tool : tools) {
            outer->addWidget(buildCard(group, title, pageIndex, tool));
        }
        outer->addStretch();

        auto *scroll = new FitScrollArea;
        scroll->setWidget(page);
        return scroll;
    }

    void refreshSummary() {
        if (!sidebarSummary) return;
        int enabledCount = 0;
        for (const auto &e : entries) {
            if (e.toggle && e.toggle->isChecked()) ++enabledCount;
        }
        sidebarSummary->setText(pt::tr("Активних модулів: %1 з %2", "Active modules: %1 of %2")
                                    .arg(enabledCount).arg(entries.size()));
    }

    QString patchesBin() const {
        return QCoreApplication::applicationDirPath() + "/pt-patches";
    }

    QList<QJsonObject> fetchPatches() {
        QList<QJsonObject> out;
        QProcess p;
        p.start(patchesBin(), {"--lang", pt::resolvedLang(), "--status"});
        if (!p.waitForFinished(5000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return out;
        const auto doc = QJsonDocument::fromJson(p.readAllStandardOutput());
        if (!doc.isArray()) return out;
        for (const auto &v : doc.array()) {
            if (v.isObject()) out.append(v.toObject());
        }
        return out;
    }

    bool runPatchesCli(const QStringList &args, QString *errOut = nullptr) {
        QProcess p;
        p.start(patchesBin(), args);
        if (!p.waitForFinished(15000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            if (errOut) {
                const QString se = QString::fromUtf8(p.readAllStandardError()).trimmed();
                *errOut = se.isEmpty() ? p.errorString() : se;
            }
            return false;
        }
        syncPrimaryGuard();
        return true;
    }

    void refreshPatchesPage() {
        if (!patchesLayout) return;
        cachedPatches = fetchPatches();
        while (QLayoutItem *item = patchesLayout->takeAt(0)) {
            if (auto *w = item->widget()) w->deleteLater();
            delete item;
        }

        auto *heading = wrapLabel(pt::tr("Системні патчі та твіки Plasma 6",
                                         "Plasma 6 System Patches & Tweaks"));
        auto hf = heading->font();
        hf.setPointSize(16);
        hf.setBold(true);
        heading->setFont(hf);
        patchesLayout->addWidget(heading);

        patchesLayout->addWidget(wrapLabel(
            pt::tr("Корисні виправлення для свіжовстановленої KDE Plasma 6 (Ark Drag & Drop, Klipper, Spectacle, Dolphin, KWin, Wayland). Усі зміни зберігаються локально в ~/.local та ~/.config і легко вимикаються.",
                   "Useful fixes and quality-of-life tweaks for fresh KDE Plasma 6 installs (Ark Drag & Drop, Klipper, Spectacle, Dolphin, KWin, Wayland). All changes stay user-scoped in ~/.local and ~/.config and can be toggled anytime."),
            "mutedText"));

        auto *banner = new QFrame;
        banner->setObjectName("infoBanner");
        auto *bOuter = new QVBoxLayout(banner);
        bOuter->setContentsMargins(12, 10, 12, 10);
        bOuter->setSpacing(10);
        auto *bTop = new QHBoxLayout;
        bTop->setSpacing(10);
        auto *bi = new QLabel;
        bi->setPixmap(QIcon::fromTheme("favorites").pixmap(20, 20));
        bTop->addWidget(bi, 0, Qt::AlignTop);
        bTop->addWidget(wrapLabel(pt::tr(
            "<b>Перше налаштування системи?</b> Натисніть «Застосувати рекомендовані», щоб одразу активувати найкорисніші патчі (включно з Ark Drag & Drop).",
            "<b>Setting up a fresh KDE system?</b> Click “Apply Recommended” to enable the most useful patches at once (including version-independent Ark Drag & Drop).")), 1);
        bOuter->addLayout(bTop);

        auto *bBtns = new QHBoxLayout;
        bBtns->setSpacing(8);
        auto *recBtn = new QPushButton(QIcon::fromTheme("dialog-ok-apply"),
                                       pt::tr("Застосувати рекомендовані", "Apply Recommended"));
        recBtn->setCursor(Qt::PointingHandCursor);
        connect(recBtn, &QPushButton::clicked, this, [this] {
            QString err;
            if (runPatchesCli({"--apply-recommended"}, &err)) {
                refreshPatchesPage();
                refreshOverview();
                report(pt::tr("Рекомендовані системні патчі та твіки застосовано.",
                              "Recommended Plasma 6 patches and tweaks applied."));
            } else {
                report(pt::tr("Не вдалося застосувати патчі: ", "Failed to apply patches: ") + err, true);
            }
        });
        bBtns->addWidget(recBtn);
        auto *resetBtn = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скинути всі", "Reset All"));
        resetBtn->setCursor(Qt::PointingHandCursor);
        connect(resetBtn, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(
                    this, pt::tr("Скинути системні твіки", "Reset System Tweaks"),
                    pt::tr("Повернути всі патчі й твіки до стандартних налаштувань KDE?",
                           "Revert all patches and tweaks back to KDE defaults?")) != QMessageBox::Yes)
                return;
            QString err;
            if (runPatchesCli({"--reset-all"}, &err)) {
                refreshPatchesPage();
                refreshOverview();
                report(pt::tr("Усі системні твіки скинуто до стандартних.",
                              "All system tweaks reverted to KDE defaults."));
            } else {
                report(pt::tr("Не вдалося скинути твіки: ", "Failed to reset tweaks: ") + err, true);
            }
        });
        bBtns->addWidget(resetBtn);
        bBtns->addStretch();
        bOuter->addLayout(bBtns);
        patchesLayout->addWidget(banner);

        if (cachedPatches.isEmpty()) {
            patchesLayout->addWidget(wrapLabel(pt::tr("Не вдалося завантажити список патчів із pt-patches.",
                                                      "Could not load patch list from pt-patches."), "mutedText"));
            patchesLayout->addStretch();
            return;
        }

        for (const auto &obj : cachedPatches) {
            const auto pid = obj.value("id").toString();
            const auto name = obj.value("name").toString();
            const auto badge = obj.value("badge").toString();
            const auto iconName = obj.value("icon").toString();
            const auto summary = obj.value("summary").toString();
            const auto detail = obj.value("detail").toString();
            const bool rec = obj.value("recommended").toBool();
            const bool applied = obj.value("applied").toBool();

            auto *card = new QFrame;
            card->setObjectName("moduleCard");
            card->setProperty("disabledCard", !applied);
            auto *cl = new QVBoxLayout(card);
            cl->setContentsMargins(16, 14, 16, 14);
            cl->setSpacing(8);

            auto *top = new QHBoxLayout;
            top->setSpacing(12);
            auto *ic = new QLabel;
            ic->setObjectName("iconHolder");
            ic->setFixedSize(40, 40);
            ic->setAlignment(Qt::AlignCenter);
            ic->setPixmap(QIcon::fromTheme(iconName, QIcon::fromTheme("configure")).pixmap(24, 24));
            top->addWidget(ic, 0, Qt::AlignTop);

            auto *headCol = new QVBoxLayout;
            headCol->setSpacing(4);
            auto *t = wrapLabel(name);
            auto tf = t->font();
            tf.setPointSizeF(tf.pointSizeF() + 0.5);
            tf.setBold(true);
            t->setFont(tf);
            const auto issueUrl = obj.value("url").toString();
            if (!issueUrl.isEmpty() && name.contains(QLatin1String("KDE #408233"))) {
                QString rich = name.toHtmlEscaped();
                rich.replace(QLatin1String("KDE #408233"),
                             QStringLiteral("<a href=\"%1\" style=\"color:%2;\">KDE #408233</a>")
                                 .arg(issueUrl.toHtmlEscaped(), palette().color(QPalette::Link).name()));
                t->setTextFormat(Qt::RichText);
                t->setOpenExternalLinks(true);
                t->setTextInteractionFlags(Qt::TextBrowserInteraction);
                t->setText(rich);
            }
            headCol->addWidget(t);

            if (!badge.isEmpty() || rec) {
                auto *brow = new QHBoxLayout;
                brow->setSpacing(6);
                if (!badge.isEmpty()) {
                    auto *b = new QLabel(badge);
                    b->setObjectName("badgePill");
                    brow->addWidget(b);
                }
                if (rec) {
                    auto *r = new QLabel(pt::tr("★ Рекомендовано", "★ Recommended"));
                    r->setObjectName("badgePill");
                    brow->addWidget(r);
                }
                brow->addStretch();
                headCol->addLayout(brow);
            }
            top->addLayout(headCol, 1);

            auto *rightCol = new QVBoxLayout;
            rightCol->setAlignment(Qt::AlignTop | Qt::AlignRight);
            rightCol->setSpacing(3);
            auto *sw = new ToggleSwitch;
            sw->setChecked(applied);
            auto *st = new QLabel(applied ? pt::tr("Активно", "Active") : pt::tr("Вимкнено", "Disabled"));
            st->setObjectName("mutedText");
            st->setAlignment(Qt::AlignRight);
            st->setMinimumWidth(68);
            rightCol->addWidget(sw, 0, Qt::AlignRight);
            rightCol->addWidget(st, 0, Qt::AlignRight);
            top->addLayout(rightCol);
            cl->addLayout(top);

            cl->addWidget(wrapLabel(summary));
            cl->addWidget(wrapLabel(detail, "mutedText"));

            connect(sw, &QAbstractButton::toggled, this, [this, pid, name, st, card, sw](bool on) {
                QString err;
                if (runPatchesCli({on ? "--apply" : "--revert", pid}, &err)) {
                    st->setText(on ? pt::tr("Активно", "Active") : pt::tr("Вимкнено", "Disabled"));
                    card->setProperty("disabledCard", !on);
                    card->style()->unpolish(card);
                    card->style()->polish(card);
                    cachedPatches = fetchPatches();
                    refreshOverview();
                    report(pt::tr("Патч «%1» %2.", "Patch “%1” %2.")
                               .arg(name, on ? pt::tr("застосовано", "applied") : pt::tr("вимкнено", "reverted")));
                } else {
                    sw->blockSignals(true);
                    sw->setChecked(!on);
                    sw->blockSignals(false);
                    report(pt::tr("Помилка патчу «%1»: ", "Patch error “%1”: ").arg(name) + err, true);
                }
            });

            patchesLayout->addWidget(card);
        }
        patchesLayout->addStretch();
    }

    void refreshOverview() {
        if (!overviewLayout) return;
        while (QLayoutItem *item = overviewLayout->takeAt(0)) {
            if (auto *w = item->widget()) w->deleteLater();
            delete item;
        }

        auto *heading = wrapLabel(pt::tr("Огляд KDE PowerToys", "KDE PowerToys Overview"));
        auto hf = heading->font();
        hf.setPointSize(17);
        hf.setBold(true);
        heading->setFont(hf);
        overviewLayout->addWidget(heading);

        overviewLayout->addWidget(wrapLabel(
            pt::tr("Усі утиліти працюють локально у Plasma 6 Wayland. Ви можете запускати їх тут, глобальними гарячими клавішами, з трею або через праву кнопку миші в Dolphin.",
                   "All utilities run locally on Plasma 6 Wayland. Launch them here, via global shortcuts, from the system tray, or through Dolphin’s right-click menu."),
            "mutedText"));

        int enabledTotal = 0, enabledFileMenus = 0;
        for (const auto &e : entries) {
            if (e.toggle && e.toggle->isChecked()) {
                ++enabledTotal;
                if (std::ranges::any_of(fileTools, [&](const Tool &t) { return t.id == e.tool.id; }))
                    ++enabledFileMenus;
            }
        }

        auto *statsGrid = new QGridLayout;
        statsGrid->setContentsMargins(0, 0, 0, 0);
        statsGrid->setSpacing(10);
        int statIdx = 0;
        auto addStat = [&](const QString &iconName, const QString &title, const QString &val) {
            auto *box = new QFrame;
            box->setObjectName("statCard");
            auto *l = new QHBoxLayout(box);
            l->setContentsMargins(12, 10, 12, 10);
            l->setSpacing(10);
            auto *ic = new QLabel;
            ic->setPixmap(QIcon::fromTheme(iconName).pixmap(22, 22));
            l->addWidget(ic);
            auto *col = new QVBoxLayout;
            col->setSpacing(2);
            auto *t = new QLabel(title);
            t->setObjectName("mutedText");
            auto *v = new QLabel(val);
            auto vf = v->font();
            vf.setBold(true);
            v->setFont(vf);
            col->addWidget(t);
            col->addWidget(v);
            l->addLayout(col, 1);
            statsGrid->addWidget(box, statIdx / 2, statIdx % 2);
            ++statIdx;
        };
        addStat("checkmark", pt::tr("Модулі", "Modules"),
                pt::tr("%1 / %2 активні", "%1 / %2 active").arg(enabledTotal).arg(entries.size()));
        addStat("folder-open", pt::tr("Фонова кишеня", "Drag Shelf"),
                isEnabled("shelf") ? pt::tr("Жест KWin активний", "KWin shake active")
                                   : pt::tr("Вимкнено", "Disabled"));
        addStat("edit-paste", pt::tr("Історія буфера", "Clipboard History"),
                isEnabled("paste") ? pt::tr("Стеження активне", "Monitoring active")
                                   : pt::tr("Вимкнено", "Disabled"));
        int appliedPatches = 0;
        for (const auto &p : cachedPatches) {
            if (p.value("applied").toBool()) ++appliedPatches;
        }
        addStat("configure", pt::tr("Патчі й твіки Plasma", "Plasma Patches & Tweaks"),
                cachedPatches.isEmpty()
                    ? pt::tr("%1 з %2 ПКМ", "%1 of %2 menus").arg(enabledFileMenus).arg(fileTools.size())
                    : pt::tr("%1 з %2 застосовано", "%1 of %2 applied").arg(appliedPatches).arg(cachedPatches.size()));
        statsGrid->setColumnStretch(0, 1);
        statsGrid->setColumnStretch(1, 1);
        auto *statsWrap = new QWidget;
        statsWrap->setLayout(statsGrid);
        overviewLayout->addWidget(statsWrap);

        auto *quickTitle = new QLabel(pt::tr("Швидкий запуск", "Quick Launch"));
        auto qf = quickTitle->font();
        qf.setPointSize(12);
        qf.setBold(true);
        quickTitle->setFont(qf);
        overviewLayout->addWidget(quickTitle);

        auto *gridWrap = new QWidget;
        auto *grid = new QGridLayout(gridWrap);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setSpacing(10);
        int idx = 0;
        for (const auto &e : entries) {
            if (!e.tool.quickLaunch) continue;
            auto *tile = new QPushButton;
            tile->setObjectName("quickTile");
            tile->setCursor(Qt::PointingHandCursor);
            tile->setEnabled(e.toggle && e.toggle->isChecked());
            auto *tl = new QHBoxLayout(tile);
            tl->setContentsMargins(12, 10, 12, 10);
            tl->setSpacing(10);
            auto *ic = new QLabel;
            ic->setPixmap(QIcon::fromTheme(e.tool.icon, QIcon::fromTheme("applications-utilities")).pixmap(24, 24));
            tl->addWidget(ic);
            auto *textCol = new QVBoxLayout;
            textCol->setSpacing(2);
            auto *name = new QLabel(e.tool.name.get());
            name->setWordWrap(true);
            auto nf = name->font();
            nf.setBold(true);
            name->setFont(nf);
            textCol->addWidget(name);
            const auto key = activeShortcut(e.tool);
            auto *sub = new QLabel(key.isEmpty() ? e.tool.badge.get() : key);
            sub->setObjectName(key.isEmpty() ? "mutedText" : "keycap");
            textCol->addWidget(sub, 0, Qt::AlignLeft);
            tl->addLayout(textCol, 1);
            tile->setMinimumHeight(64);
            tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            connect(tile, &QPushButton::clicked, this, [this, tool = e.tool] { triggerTool(tool); });
            grid->addWidget(tile, idx / 2, idx % 2);
            ++idx;
        }
        grid->setColumnStretch(0, 1);
        grid->setColumnStretch(1, 1);
        overviewLayout->addWidget(gridWrap);

        auto *sheetTitle = new QLabel(pt::tr("Активні гарячі клавіші", "Active Global Shortcuts"));
        sheetTitle->setFont(qf);
        overviewLayout->addWidget(sheetTitle);

        auto *sheetCard = new QFrame;
        sheetCard->setObjectName("moduleCard");
        auto *sheetGrid = new QGridLayout(sheetCard);
        sheetGrid->setContentsMargins(14, 12, 14, 12);
        sheetGrid->setHorizontalSpacing(18);
        sheetGrid->setVerticalSpacing(8);

        int sIdx = 0;
        for (const auto &e : entries) {
            if (!e.tool.allowShortcut || !e.toggle || !e.toggle->isChecked()) continue;
            const auto key = activeShortcut(e.tool);
            if (key.isEmpty()) continue;
            int col = (sIdx % 2) * 2;
            int row = sIdx / 2;
            auto *kLabel = new QLabel(key);
            kLabel->setObjectName("keycap");
            auto *nLabel = new QLabel(e.tool.name.get());
            nLabel->setWordWrap(true);
            sheetGrid->addWidget(kLabel, row, col, Qt::AlignLeft);
            sheetGrid->addWidget(nLabel, row, col + 1);
            ++sIdx;
        }
        sheetGrid->setColumnStretch(1, 1);
        sheetGrid->setColumnStretch(3, 1);
        if (sIdx == 0) {
            auto *none = new QLabel(pt::tr("Немає призначених глобальних комбінацій.",
                                           "No global shortcuts assigned."));
            none->setObjectName("mutedText");
            sheetGrid->addWidget(none, 0, 0);
        }
        overviewLayout->addWidget(sheetCard);
        overviewLayout->addStretch();
    }

    void filterModules(const QString &query) {
        const auto q = query.trimmed().toLower();
        if (q.isEmpty()) {
            stack->setCurrentIndex(lastNonSearchRow);
            return;
        }
        while (QLayoutItem *item = searchResults->takeAt(0)) {
            if (auto *w = item->widget()) w->deleteLater();
            delete item;
        }
        int found = 0;
        for (const auto &e : entries) {
            if (!e.searchText.contains(q)) continue;
            ++found;
            auto *rowCard = new QFrame;
            rowCard->setObjectName("moduleCard");
            auto *rl = new QHBoxLayout(rowCard);
            rl->setContentsMargins(14, 10, 14, 10);
            rl->setSpacing(12);

            auto *ic = new QLabel;
            ic->setPixmap(QIcon::fromTheme(e.tool.icon, QIcon::fromTheme("applications-utilities")).pixmap(24, 24));
            rl->addWidget(ic);

            auto *col = new QVBoxLayout;
            col->setSpacing(2);
            auto *top = new QHBoxLayout;
            auto *name = new QLabel(e.tool.name.get());
            auto nf = name->font();
            nf.setBold(true);
            name->setFont(nf);
            top->addWidget(name);
            auto *catBadge = new QLabel(e.category);
            catBadge->setObjectName("badgePill");
            top->addWidget(catBadge);
            const auto key = activeShortcut(e.tool);
            if (!key.isEmpty()) {
                auto *kb = new QLabel(key);
                kb->setObjectName("keycap");
                top->addWidget(kb);
            }
            top->addStretch();
            col->addLayout(top);
            col->addWidget(wrapLabel(e.tool.detail.get(), "mutedText"));
            rl->addLayout(col, 1);

            auto *go = new QPushButton(pt::tr("Перейти", "Go to"));
            go->setCursor(Qt::PointingHandCursor);
            connect(go, &QPushButton::clicked, this, [this, idx = e.pageIndex] {
                searchBox->clear();
                navList->setCurrentRow(idx);
            });
            rl->addWidget(go);

            auto *run = new QPushButton(e.tool.actionLabel.isEmpty() ? pt::tr("Відкрити", "Open")
                                                                     : e.tool.actionLabel.get());
            run->setCursor(Qt::PointingHandCursor);
            run->setEnabled(e.toggle && e.toggle->isChecked());
            connect(run, &QPushButton::clicked, this, [this, tool = e.tool] { triggerTool(tool); });
            rl->addWidget(run);

            searchResults->addWidget(rowCard);
        }
        for (const auto &obj : cachedPatches) {
            const auto haystack = (obj.value("name").toString() + " " + obj.value("summary").toString() + " " +
                                   obj.value("detail").toString() + " " + obj.value("badge").toString() +
                                   " " + obj.value("id").toString() +
                                   " патчі твіки patches tweaks").toLower();
            if (!haystack.contains(q)) continue;
            ++found;
            auto *rowCard = new QFrame;
            rowCard->setObjectName("moduleCard");
            auto *rl = new QHBoxLayout(rowCard);
            rl->setContentsMargins(14, 10, 14, 10);
            rl->setSpacing(12);
            auto *ic = new QLabel;
            ic->setPixmap(QIcon::fromTheme(obj.value("icon").toString(), QIcon::fromTheme("configure")).pixmap(24, 24));
            rl->addWidget(ic);
            auto *col = new QVBoxLayout;
            col->setSpacing(2);
            auto *top = new QHBoxLayout;
            auto *name = new QLabel(obj.value("name").toString());
            auto nf = name->font();
            nf.setBold(true);
            name->setFont(nf);
            top->addWidget(name);
            auto *catBadge = new QLabel(pt::tr("Патчі й твіки", "Patches & Tweaks"));
            catBadge->setObjectName("badgePill");
            top->addWidget(catBadge);
            top->addStretch();
            col->addLayout(top);
            col->addWidget(wrapLabel(obj.value("summary").toString(), "mutedText"));
            rl->addLayout(col, 1);
            auto *go = new QPushButton(pt::tr("Перейти", "Go to"));
            go->setCursor(Qt::PointingHandCursor);
            connect(go, &QPushButton::clicked, this, [this] {
                searchBox->clear();
                navList->setCurrentRow(5);
            });
            rl->addWidget(go);
            searchResults->addWidget(rowCard);
        }
        searchHeading->setText(found ? pt::tr("Знайдено: %1", "Found: %1").arg(found)
                                     : pt::tr("За запитом «%1» нічого не знайдено",
                                              "No results for “%1”").arg(query.trimmed()));
        searchResults->addStretch();
        stack->setCurrentWidget(searchPage);
    }

    void rebuildUi(int restorePage = 0) {
        ready = false;
        entries.clear();
        if (menu) {
            menu->clear();
            for (auto *sub : menu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly)) {
                delete sub;
            }
        }
        if (auto *oldLayout = layout()) {
            while (QLayoutItem *item = oldLayout->takeAt(0)) {
                if (auto *w = item->widget()) w->deleteLater();
                else if (auto *l = item->layout()) {
                    while (QLayoutItem *c = l->takeAt(0)) {
                        if (auto *cw = c->widget()) cw->deleteLater();
                        delete c;
                    }
                }
                delete item;
            }
            delete oldLayout;
        }
        statusIcon = nullptr;
        statusText = nullptr;
        sidebarSummary = nullptr;
        navList = nullptr;
        searchBox = nullptr;
        stack = nullptr;
        overviewContainer = nullptr;
        overviewLayout = nullptr;
        patchesContainer = nullptr;
        patchesLayout = nullptr;

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto *body = new QHBoxLayout;
        body->setContentsMargins(0, 0, 0, 0);
        body->setSpacing(0);
        root->addLayout(body, 1);

        // Sidebar
        auto *sidebar = new QWidget;
        sidebar->setObjectName("sidebar");
        sidebar->setFixedWidth(220);
        auto *sideLayout = new QVBoxLayout(sidebar);
        sideLayout->setContentsMargins(12, 16, 12, 12);
        sideLayout->setSpacing(10);

        auto *brandRow = new QHBoxLayout;
        brandRow->setSpacing(10);
        auto *brandIcon = new QLabel;
        brandIcon->setPixmap(brandAppIcon().pixmap(36, 36));
        brandRow->addWidget(brandIcon);
        auto *brandText = new QVBoxLayout;
        brandText->setSpacing(1);
        auto *brandTitle = new QLabel("KDE PowerToys");
        auto bf = brandTitle->font();
        bf.setPointSize(12);
        bf.setBold(true);
        brandTitle->setFont(bf);
        auto *brandSub = new QLabel(pt::tr("Утиліти для Plasma 6", "Plasma 6 Utilities"));
        brandSub->setObjectName("mutedText");
        brandText->addWidget(brandTitle);
        brandText->addWidget(brandSub);
        brandRow->addLayout(brandText, 1);
        sideLayout->addLayout(brandRow);

        searchBox = new QLineEdit;
        searchBox->setObjectName("searchBox");
        searchBox->setPlaceholderText(pt::tr("Пошук модулів…", "Search modules…"));
        searchBox->setClearButtonEnabled(true);
        searchBox->addAction(QIcon::fromTheme("search"), QLineEdit::LeadingPosition);
        sideLayout->addWidget(searchBox);

        navList = new QListWidget;
        navList->setObjectName("navList");
        navList->setIconSize({20, 20});
        navList->setSpacing(2);
        navList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        sideLayout->addWidget(navList, 1);

        // Theme + Language selectors
        auto *prefBox = new QFrame;
        prefBox->setObjectName("statCard");
        auto *prefGrid = new QGridLayout(prefBox);
        prefGrid->setContentsMargins(8, 8, 8, 8);
        prefGrid->setHorizontalSpacing(6);
        prefGrid->setVerticalSpacing(6);

        auto *themeLbl = new QLabel(pt::tr("Тема", "Theme"));
        themeLbl->setObjectName("mutedText");
        auto *themeCombo = new QComboBox;
        themeCombo->addItem(QIcon::fromTheme("preferences-desktop-theme"), pt::tr("Авто", "Auto"), "auto");
        themeCombo->addItem(QIcon::fromTheme("weather-clear"), pt::tr("Світла", "Light"), "light");
        themeCombo->addItem(QIcon::fromTheme("weather-clear-night"), pt::tr("Темна", "Dark"), "dark");
        themeCombo->setCurrentIndex(qMax(0, themeCombo->findData(pt::themeSetting())));
        connect(themeCombo, &QComboBox::currentIndexChanged, this, [this, themeCombo] {
            const auto mode = themeCombo->currentData().toString();
            settings.setValue("ui/theme", mode);
            settings.sync();
            applyCurrentTheme(mode);
            report(pt::tr("Тему змінено: ", "Theme updated: ") + themeCombo->currentText());
        });

        auto *langLbl = new QLabel(pt::tr("Мова", "Lang"));
        langLbl->setObjectName("mutedText");
        auto *langCombo = new QComboBox;
        langCombo->addItem(QStringLiteral("🌐 ") + pt::tr("Авто", "Auto"), "auto");
        for (const auto &l : pt::supportedLanguages()) {
            langCombo->addItem(QString::fromUtf8(l.flag) + QLatin1Char(' ') + QString::fromUtf8(l.nativeName),
                               QString::fromLatin1(l.code));
        }
        langCombo->setMaxVisibleItems(14);
        langCombo->setCurrentIndex(qMax(0, langCombo->findData(pt::langSetting())));
        connect(langCombo, &QComboBox::currentIndexChanged, this, [this, langCombo] {
            const auto lang = langCombo->currentData().toString();
            settings.setValue("ui/lang", lang);
            settings.sync();
            pt::reloadLocale();
            const int cur = lastNonSearchRow;
            QTimer::singleShot(0, this, [this, cur] { rebuildUi(cur); });
        });

        prefGrid->addWidget(themeLbl, 0, 0);
        prefGrid->addWidget(themeCombo, 0, 1);
        prefGrid->addWidget(langLbl, 1, 0);
        prefGrid->addWidget(langCombo, 1, 1);
        prefGrid->setColumnStretch(1, 1);
        sideLayout->addWidget(prefBox);

        sidebarSummary = new QLabel;
        sidebarSummary->setObjectName("mutedText");
        sidebarSummary->setAlignment(Qt::AlignCenter);
        sideLayout->addWidget(sidebarSummary);

        body->addWidget(sidebar);

        // Right content stack
        stack = new QStackedWidget;
        body->addWidget(stack, 1);

        menu->addAction(brandAppIcon(), pt::tr("Відкрити панель", "Open Panel"), this, [this] { present(); });
        menu->addSeparator();

        // Page 0: Overview
        overviewContainer = new QWidget;
        overviewLayout = new QVBoxLayout(overviewContainer);
        overviewLayout->setContentsMargins(24, 20, 24, 20);
        overviewLayout->setSpacing(14);
        auto *overviewScroll = new FitScrollArea;
        overviewScroll->setWidget(overviewContainer);

        auto addNav = [&](const QString &name, const QString &iconName, QWidget *widget) {
            navList->addItem(new QListWidgetItem(QIcon::fromTheme(iconName), name));
            stack->addWidget(widget);
        };

        addNav(pt::tr("Огляд", "Overview"), "go-home", overviewScroll);
        addNav(pt::tr("Екран і OCR", "Screen & OCR"), "video-display",
               buildCategoryPage(
                   1, pt::tr("Екран і розпізнавання тексту", "Screen Capture & OCR"),
                   pt::tr("Швидке зчитування тексту з будь-якої ділянки екрана та закріплення статичних чи живих фрагментів поверх усіх вікон.",
                          "Extract text from any screen region and pin static or live window crops floating above everything."),
                   {}, captureTools));
        addNav(pt::tr("Робочий стіл", "Desktop"), "user-desktop",
               buildCategoryPage(
                   2, pt::tr("Інструменти робочого столу", "Desktop Utilities"),
                   pt::tr("Кишеня для перетягування файлів, розумний буфер обміну, Quick Look, пошук у KRunner та розширення Dolphin/Gwenview.",
                          "Universal Drag Shelf, smart clipboard history, Quick Look preview, KRunner content search, and Dolphin/Gwenview hooks."),
                   {}, desktopTools));
        addNav(pt::tr("Контекстне меню", "Context Menu"), "document-properties",
               buildCategoryPage(
                   3, pt::tr("Контекстне меню Dolphin (ПКМ)", "Dolphin Right-Click Actions"),
                   pt::tr("Інструменти для зображень, відео, книг EPUB, архівів та будь-яких файлів.",
                          "Smart right-click tools for images, video, EPUB books, nested archives, and any file."),
                   pt::tr("Увімкнені модулі автоматично додаються у праву кнопку миші в Dolphin. Вимкнення тумблера миттєво приховує відповідне підменю без видалення інструмента.",
                          "Enabled modules appear in Dolphin’s right-click menu automatically. Turning a switch off hides its submenu immediately."),
                   fileTools));
        addNav(pt::tr("Профілі вікон", "Window Layouts"), "preferences-desktop-virtual",
               buildCategoryPage(
                   4, pt::tr("Просторові профілі вікон KWin", "Spatial KWin Window Layouts"),
                   pt::tr("Перемикайтеся між готовими робочими розкладками однією комбінацією або зберігайте власні профілі.",
                          "Switch between named desktop workspaces with a shortcut or save custom multi-window layouts."),
                   pt::tr("Якщо потрібні програми ще не запущені, менеджер профілів відкриє їх автоматично та масштабує координати під поточний екран.",
                          "Missing apps launch automatically and coordinates scale cleanly to your active monitor resolution."),
                   layoutTools));

        // Page 5: System Patches & Plasma 6 Tweaks
        patchesContainer = new QWidget;
        patchesLayout = new QVBoxLayout(patchesContainer);
        patchesLayout->setContentsMargins(24, 20, 24, 20);
        patchesLayout->setSpacing(12);
        auto *patchesScroll = new FitScrollArea;
        patchesScroll->setWidget(patchesContainer);
        addNav(pt::tr("Патчі й твіки", "Patches & Tweaks"), "configure", patchesScroll);

        // Search results page
        auto *searchContent = new QWidget;
        auto *searchOuter = new QVBoxLayout(searchContent);
        searchOuter->setContentsMargins(24, 20, 24, 20);
        searchOuter->setSpacing(12);
        searchHeading = new QLabel;
        auto shf = searchHeading->font();
        shf.setPointSize(15);
        shf.setBold(true);
        searchHeading->setFont(shf);
        searchOuter->addWidget(searchHeading);
        searchResults = new QVBoxLayout;
        searchResults->setSpacing(10);
        searchOuter->addLayout(searchResults, 1);
        auto *searchScroll = new FitScrollArea;
        searchScroll->setWidget(searchContent);
        searchPage = searchScroll;
        stack->addWidget(searchPage);

        connect(navList, &QListWidget::currentRowChanged, this, [this](int row) {
            if (row < 0) return;
            lastNonSearchRow = row;
            if (!searchBox->text().isEmpty()) searchBox->clear();
            stack->setCurrentIndex(row);
        });
        connect(searchBox, &QLineEdit::textChanged, this, &Panel::filterModules);

        // Bottom status bar
        auto *statusBar = new QFrame;
        statusBar->setObjectName("statusBar");
        auto *sLayout = new QHBoxLayout(statusBar);
        sLayout->setContentsMargins(16, 8, 16, 8);
        sLayout->setSpacing(8);
        statusIcon = new QLabel;
        statusIcon->setPixmap(QIcon::fromTheme("dialog-information").pixmap(16, 16));
        sLayout->addWidget(statusIcon);
        statusText = new QLabel(pt::tr("Готово · усі модулі керуються з цієї панелі або системного трею.",
                                       "Ready · manage modules from this panel or the system tray."));
        statusText->setWordWrap(true);
        statusText->setTextFormat(Qt::PlainText);
        sLayout->addWidget(statusText, 1);
        auto *hideBtn = new QPushButton(QIcon::fromTheme("window-minimize"),
                                        pt::tr("Згорнути в трей", "Hide to Tray"));
        hideBtn->setFlat(true);
        hideBtn->setCursor(Qt::PointingHandCursor);
        connect(hideBtn, &QPushButton::clicked, this, &QWidget::hide);
        sLayout->addWidget(hideBtn);
        root->addWidget(statusBar);

        if (menu) {
            menu->addSeparator();
            menu->addAction(QIcon::fromTheme("application-exit"), pt::tr("Вийти", "Quit"), qApp, &QApplication::quit);
        }
        if (tray) {
            tray->setToolTip(brandAppIcon(), windowTitle(),
                             pt::tr("Натисніть, щоб відкрити панель", "Click to open panel"));
        }

        initialBootDone = true;
        ready = true;
        navList->setCurrentRow(qBound(0, restorePage, navList->count() - 1));
        refreshSummary();
        refreshPatchesPage();
        refreshOverview();
    }

protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ApplicationPaletteChange && pt::themeSetting() == QLatin1String("auto")) {
            setStyleSheet(appStyleSheet(qApp->palette()));
        }
        return QWidget::event(e);
    }

public:
    void syncPrimaryGuard() {
        QProcess p;
        p.start("kreadconfig6", {"--file", "kwinrc", "--group", "Wayland", "--key", "EnablePrimarySelection", "--default", "true"});
        p.waitForFinished(2000);
        const bool disabled = QString::fromUtf8(p.readAllStandardOutput()).trimmed().compare("false", Qt::CaseInsensitive) == 0;
        if (disabled) {
            if (primaryGuard.state() == QProcess::NotRunning && !QStandardPaths::findExecutable("wl-paste").isEmpty()) {
                QProcess::execute("wl-copy", {"--primary", "--clear"});
                primaryGuard.setStandardOutputFile(QProcess::nullDevice());
                primaryGuard.setStandardErrorFile(QProcess::nullDevice());
                primaryGuard.start("wl-paste", {"--primary", "--watch", "sh", "-c",
                                                "if [ \"$(head -c 1 | wc -c)\" -gt 0 ]; then wl-copy --primary --clear; fi"});
            }
        } else {
            if (primaryGuard.state() != QProcess::NotRunning) {
                primaryGuard.terminate();
                if (!primaryGuard.waitForFinished(800)) {
                    primaryGuard.kill();
                    primaryGuard.waitForFinished(500);
                }
            }
        }
    }

    Panel() {
        setObjectName("mainWindow");
        setWindowTitle("KDE PowerToys");
        applyCurrentTheme();

        tray = std::make_unique<KStatusNotifierItem>("kde-powertoys");
        tray->setCategory(KStatusNotifierItem::ApplicationStatus);
        tray->setStatus(KStatusNotifierItem::Active);
        tray->setIconByName("powertoys");
        tray->setIconByPixmap(brandAppIcon());
        tray->setTitle(windowTitle());
        tray->setStandardActionsEnabled(false);
        menu = new QMenu;
        tray->setContextMenu(menu);
        connect(tray.get(), &KStatusNotifierItem::activateRequested, this, [this](bool, const QPoint &) {
            present(tray->providedToken());
        });

        rebuildUi(0);
        syncPrimaryGuard();

        setMinimumSize(720, 520);
        resize(QSize(1020, 740).boundedTo(safeAvailableSize() * 0.92));

        connect(qApp, &QApplication::aboutToQuit, this, [this] {
            background("paste", false);
            background("shelf", false);
            if (primaryGuard.state() != QProcess::NotRunning) {
                primaryGuard.terminate();
                if (!primaryGuard.waitForFinished(800)) {
                    primaryGuard.kill();
                    primaryGuard.waitForFinished(500);
                }
            }
        });

        connect(&process, &QProcess::finished, this, &Panel::finish);
        connect(&process, &QProcess::errorOccurred, this, [this](auto error) {
            if (error == QProcess::FailedToStart) {
                if (capturing && reopen) show();
                capturing = false;
                report(pt::tr("Не вдалося запустити ", "Failed to launch ") + process.program(), true);
            }
        });
    }

    void present(const QString &xdgToken = {}) {
        if (isVisible() && !isActiveWindow()) hide();
        setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
        if (isMinimized()) showNormal();
        else show();
        winId();
        if (auto *wh = windowHandle()) {
            if (!xdgToken.isEmpty()) {
                KWindowSystem::setCurrentXdgActivationToken(xdgToken);
            } else {
                KWindowSystem::updateStartupId(wh);
            }
            KWindowSystem::activateWindow(wh);
        }
        raise();
        activateWindow();
        QTimer::singleShot(0, this, [this] {
            refreshPatchesPage();
            refreshOverview();
        });
    }

    void run(const QStringList &args, const QString &cwd = {}) {
        if (args.contains("--background")) return;
        if (args.contains("--sync-patches")) {
            syncPrimaryGuard();
            return;
        }
        if (args.contains("--quit")) {
            QTimer::singleShot(0, qApp, &QApplication::quit);
            return;
        }
        if (args.contains("--region-ocr")) {
            if (settings.value("OCR/enabled", true).toBool()) start(true);
            return;
        }
        if (args.size() == 3 && args[1] == "--page") {
            const int idx = args[2].toInt();
            if (navList && idx >= 0 && idx < navList->count()) navList->setCurrentRow(idx);
            present();
            return;
        }
        if (args.size() == 3 && (args[1] == "--ocr" || args[1] == "--pin")) {
            const bool ocr = args[1] == "--ocr";
            if (settings.value(ocr ? "OCR/enabled" : "Pin/enabled", true).toBool()) {
                const QString resolved = cwd.isEmpty() ? QFileInfo(args[2]).absoluteFilePath()
                                                       : QDir(cwd).absoluteFilePath(args[2]);
                start(ocr, resolved);
            }
        } else {
            present();
        }
    }
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("kde-powertoys");
    app.setOrganizationDomain("local");
    app.setOrganizationName("KDEPowerToys");
    app.setDesktopFileName("local.kde-powertoys");
    const QString iconSvg = QDir(QCoreApplication::applicationDirPath())
                                .absoluteFilePath("../share/icons/hicolor/scalable/apps/powertoys.svg");
    app.setWindowIcon(QFile::exists(iconSvg) ? QIcon(iconSvg) : QIcon::fromTheme("powertoys"));
    app.setQuitOnLastWindowClosed(false);
    pt::baseSystemPalette();
    KDBusService service(KDBusService::Unique);
    if (app.arguments().contains("--quit")) return 0;
    Panel panel;
    QObject::connect(&service, &KDBusService::activateRequested, &panel,
                     [&panel](const QStringList &args, const QString &cwd) { panel.run(args, cwd); });
    panel.run(app.arguments(), QDir::currentPath());
    return app.exec();
}
