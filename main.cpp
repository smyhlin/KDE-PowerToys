#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <KDBusService>
#include <KGlobalAccel>
#include <KStatusNotifierItem>
#include <KWindowSystem>
#include "clipboard.h"
#include "pinned_surface.h"
#include "theme_i18n.h"
#include "ui_kit.h"
#include "tools.h"
#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace {

class FitScrollArea final : public QScrollArea {
    std::optional<QPoint> pendingPosition;

    void applyPosition() {
        // Hidden stack pages do not have their final scroll ranges yet.
        QTimer::singleShot(0, this, [this] {
            if (!pendingPosition || !isVisible()) return;
            horizontalScrollBar()->setValue(pendingPosition->x());
            verticalScrollBar()->setValue(pendingPosition->y());
            pendingPosition.reset();
        });
    }

protected:
    void showEvent(QShowEvent *event) override {
        QScrollArea::showEvent(event);
        if (pendingPosition) applyPosition();
    }

public:
    explicit FitScrollArea(QWidget *parent = nullptr) : QScrollArea(parent) {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
    }

    QPoint position() const {
        if (pendingPosition) return *pendingPosition;
        return {horizontalScrollBar()->value(), verticalScrollBar()->value()};
    }

    void restorePosition(QPoint pos) {
        pendingPosition = pos;
        if (isVisible()) applyPosition();
    }
};

// Don't let a wide row force its page to be wide. Reflow at the larger of
// the controls' actual minimum widths and the text's readable line length.
class AdaptiveRow final : public QBoxLayout {
    int lineHeights;
public:
    explicit AdaptiveRow(int minimumLineHeights = 0)
        : QBoxLayout(LeftToRight), lineHeights(minimumLineHeights) {}

    QSize minimumSize() const override {
        QSize size = QBoxLayout::minimumSize();
        int widest = 0;
        for (int i = 0; i < count(); ++i)
            widest = qMax(widest, itemAt(i)->minimumSize().width());
        size.setWidth(widest + contentsMargins().left() + contentsMargins().right());
        return size;
    }

    void setGeometry(const QRect &rect) override {
        int width = qMax(0, count() - 1) * spacing();
        for (int i = 0; i < count(); ++i) width += itemAt(i)->minimumSize().width();
        const int readable = parentWidget()->fontMetrics().height() * lineHeights;
        const auto next = rect.marginsRemoved(contentsMargins()).width() < qMax(width, readable)
            ? TopToBottom : LeftToRight;
        if (direction() != next) setDirection(next);
        QBoxLayout::setGeometry(rect);
    }
};

class AdaptivePairs final : public QVBoxLayout {
    AdaptiveRow *row = nullptr;
public:
    void addCell(QWidget *widget) {
        if (!row || row->count() == 2) {
            row = new AdaptiveRow(36);
            row->setSpacing(spacing());
            addLayout(row);
        }
        row->addWidget(widget, 1);
    }
};

// QPushButton normally sizes itself from its own text, not its child labels.
class QuickTile final : public QPushButton {
public:
    QSize sizeHint() const override { return layout() ? layout()->totalSizeHint() : QPushButton::sizeHint(); }
    QSize minimumSizeHint() const override { return layout() ? layout()->totalMinimumSize() : QPushButton::minimumSizeHint(); }
};

void clearLayout(QLayout *layout) {
    while (auto *item = layout->takeAt(0)) {
        if (auto *widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        } else if (auto *child = item->layout()) {
            clearLayout(child);
        }
        delete item;
    }
}

QString focusKey(QWidget *widget) {
    while (widget) {
        const auto key = widget->property("focusKey").toString();
        if (!key.isEmpty()) return key;
        widget = widget->parentWidget();
    }
    return {};
}

void restoreFocus(QWidget *root, const QString &key) {
    if (key.isEmpty()) return;
    for (auto *widget : root->findChildren<QWidget *>()) {
        if (widget->property("focusKey").toString() == key && widget->isEnabled() && widget->isVisibleTo(root)) {
            widget->setFocus(Qt::OtherFocusReason);
            return;
        }
    }
}

QLabel *wrapLabel(const QString &text, const QString &objName = {}) {
    auto *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    auto policy = l->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Ignored);
    policy.setHeightForWidth(true);
    l->setSizePolicy(policy);
    if (objName == "mutedText") l->setProperty("ptMuted", true);
    else if (objName == "badgePill") l->setProperty("ptBadge", true);
    else if (!objName.isEmpty()) l->setObjectName(objName);
    return l;
}

QLabel *addIcon(QBoxLayout *row, const QIcon &icon, int size, Qt::Alignment alignment = {}) {
    const auto pixmap = icon.pixmap(size, size);
    if (pixmap.isNull()) return nullptr;
    auto *label = new QLabel;
    label->setPixmap(pixmap);
    row->addWidget(label, 0, alignment);
    return label;
}

QLabel *addCardIcon(QBoxLayout *row, const QIcon &icon) {
    auto *label = addIcon(row, icon, 24, Qt::AlignTop);
    if (label) {
        label->setProperty("ptIconHolder", true);
        label->setFixedSize(40, 40);
        label->setAlignment(Qt::AlignCenter);
    }
    return label;
}

class ToggleSwitch final : public QCheckBox {
public:
    ToggleSwitch(const QString &name, const QString &description) {
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setAccessibleName(name);
        setAccessibleDescription(description);
        setToolTip(description);
    }

    QSize sizeHint() const override {
        const int h = qMax(28, fontMetrics().height() + 10);
        return {h * 7 / 4, h};
    }

protected:
    bool hitButton(const QPoint &pos) const override { return rect().contains(pos); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = palette();
        const QRectF r = rect().adjusted(4, 4, -4, -4);
        if (hasFocus()) {
            p.setPen(QPen(pal.color(QPalette::WindowText), 2));
            p.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 6, 6);
        }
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
                                  : pal.color(QPalette::WindowText);
        p.setBrush(knob);
        p.drawEllipse(QRectF(x, r.top() + pad, d, d));
    }
};

QString appStyleSheet(const QPalette &pal) {
    const pt::StyleColors colors(pal);
    return pt::modernStyleSheet(pal) + QStringLiteral(R"(
        QWidget#sidebar, QFrame#statusBar {
            background: %1;
        }
        QListWidget#navList {
            background: transparent;
            border: 2px solid transparent;
        }
        QListWidget#navList::item {
            padding: 8px 11px;
            margin: 2px 4px;
            border-radius: 7px;
        }
        QListWidget#navList::item:hover:!selected {
            background: palette(base);
        }
        QListWidget#navList::item:selected {
            background: %4;
            color: %5;
            font-weight: 600;
        }
        QListWidget#navList:focus, QFrame#moduleCard:focus {
            border: 2px solid %2;
        }
        QFrame#moduleCard[disabledCard="true"] {
            border-style: dashed;
        }
        QLabel#keycap {
            background: %1;
            color: palette(window-text);
            border: 1px solid %3;
            border-radius: 5px;
            padding: 2px 7px;
            font-family: monospace;
            font-weight: 600;
        }
        QPushButton#quickTile {
            padding: 0;
            border: 1px solid %3;
            border-radius: 7px;
            text-align: left;
        }
        QPushButton#quickTile:hover {
            border-color: palette(highlight);
            background: %4;
        }
        QPushButton#quickTile:focus {
            border: 2px solid %2;
        }
    )").arg(colors.subtle.name(), colors.focus.name(), colors.border.name(),
            colors.tint.name(), colors.accentInk.name());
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
        QToolButton *resetKey = nullptr;
        QToolButton *clearKey = nullptr;
        QString searchText;
    };

    std::unique_ptr<KStatusNotifierItem> tray;
    QPointer<QMenu> menu;
    QHash<QString, QAction *> persistentActions;

    QLabel *statusIcon = nullptr;
    QLabel *statusText = nullptr;
    QLabel *sidebarSummary = nullptr;
    QWidget *uiRoot = nullptr;
    FitScrollArea *sidebarScroll = nullptr;
    QToolButton *showNavigation = nullptr;
    QListWidget *navList = nullptr;
    QLineEdit *searchBox = nullptr;
    QStackedWidget *stack = nullptr;
    FitScrollArea *searchPage = nullptr;
    QVBoxLayout *searchResults = nullptr;
    QPointer<QPushButton> firstSearchResult;
    QPointer<QPushButton> firstSearchAction;
    QLabel *searchHeading = nullptr;
    QVBoxLayout *overviewLayout = nullptr;
    bool shortcutsExpanded = false;
    FitScrollArea *patchesPage = nullptr;
    QVBoxLayout *patchesLayout = nullptr;
    QLabel *patchStatus = nullptr;
    QLabel *patchCount = nullptr;
    QProgressBar *patchProgress = nullptr;
    QPushButton *patchRetry = nullptr;
    QWidget *patchControls = nullptr;
    QHash<QString, QFrame *> patchCards;
    QList<QJsonObject> cachedPatches;
    QProcess patchProcess;
    QTimer patchTimeout;
    bool patchBusy = false;
    bool patchTimedOut = false;
    QString patchSuccess;
    QString patchReadError;
    QString patchActionError;
    QString pendingPatchFocus;
    QStringList startupWarnings;
    QList<Entry> entries;
    int lastNonSearchRow = 0;
    bool ready = false;
    bool initialBootDone = false;

    QTemporaryDir temp;
    QSettings settings;
    QProcess process;
    QProcess primaryGuard;
    QProcess guardQuery;
    bool guardQueryPending = false;
    QTimer guardTimeout;
    QTimer guardStop;
    QTimer languageTimeout;
    QString ocrInput;
    bool copying = false;
    QString guardWarning;
    bool guardWanted = false;
    bool guardStopping = false;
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

    void updateStatusIcon(bool warning) {
        const auto pixmap = QIcon::fromTheme(warning ? "dialog-warning" : "dialog-information").pixmap(16, 16);
        statusIcon->setPixmap(pixmap);
        statusIcon->setVisible(!pixmap.isNull());
    }

    void report(const QString &message, bool warning = false) {
        if (statusIcon) updateStatusIcon(warning);
        if (statusText) {
            statusText->setText(message);
            statusText->setToolTip(message.toHtmlEscaped().replace('\n', "<br>"));
            statusText->setAccessibleDescription({});
        }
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

    QString ocrLangs(const QByteArray &output) const {
        const QStringList avail = QString::fromUtf8(output).split('\n', Qt::SkipEmptyParts);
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
            ocrInput = absPath;
            languageTimeout.start(2000);
            process.start("tesseract", {"--list-langs"});
            return;
        }
        QPixmap pix(absPath);
        if (pix.isNull()) return report(pt::tr("Не вдалося відкрити зображення", "Failed to open image"), true);
        auto *pin = new pt::PinnedSurface("pt-snapshot", pt::tr("Закрити", "Close"));
        pin->setAttribute(Qt::WA_DeleteOnClose);
        pin->setAlignment(Qt::AlignCenter);
        pin->setToolTip(pt::tr("Перетягніть, щоб перемістити. Ctrl+C — копіювати, Esc — закрити.",
                              "Drag to move. Ctrl+C to copy, Esc to close."));
        pin->setWindowTitle(pt::tr("Знімок · KDE PowerToys", "Snapshot · KDE PowerToys"));
        pin->setPixmap(pix.scaled(pix.size().boundedTo(safeAvailableSize() * 0.8),
                                  Qt::KeepAspectRatio, Qt::SmoothTransformation));
        pin->resizePin(pin->pixmap().size());
        pin->addAction(pt::tr("Копіювати", "Copy"), QKeySequence::Copy,
                       [pix] { QApplication::clipboard()->setPixmap(pix); });
        pin->setContextMenuPolicy(Qt::ActionsContextMenu);
        pin->show();
        report(pt::tr("Знімок закріплено поверх вікон · Ctrl+C — копіювати, Esc — закрити.",
                      "Snapshot pinned on top · Ctrl+C to copy, Esc to close."));
    }

    void start(bool ocr, const QString &file = {}) {
        if (copying || process.state() != QProcess::NotRunning)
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
        if (!ocrInput.isEmpty()) {
            languageTimeout.stop();
            const auto langs = ocrLangs(ok ? process.readAllStandardOutput() : QByteArray());
            process.start("tesseract", {std::exchange(ocrInput, QString()), "stdout", "-l", langs});
            return;
        }
        if (!ok)
            return report(pt::tr("Помилка OCR: ", "OCR error: ") +
                              QString::fromUtf8(process.readAllStandardError()).left(180), true);
        const auto text = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        if (text.isEmpty())
            return report(pt::tr("Тексту на зображенні не знайдено. Буфер обміну не змінено.",
                                 "No text found. Clipboard unchanged."), true);
        copying = true;
        pt::writeClipboardText(this, text, [this, length = text.size()](bool copied) {
            copying = false;
            if (!copied) return report(pt::copyError(), true);
            report(pt::tr("Текст розпізнано та скопійовано (%1 симв.).",
                          "Text recognized and copied (%1 chars).").arg(length));
        });
    }

    bool launch(const QString &id, const QStringList &args = {}) {
        const QString path = QCoreApplication::applicationDirPath() + "/pt-" + id;
        if (QFileInfo(path).isExecutable() && QProcess::startDetached(path, args)) return true;
        const auto message = pt::tr("Не вдалося запустити ", "Failed to launch ") + path;
        if (ready) report(message, true);
        else startupWarnings << message;
        return false;
    }

    void triggerTool(const Tool &tool) {
        if (tool.executable.isEmpty()) start(tool.id == "OCR");
        else launch(tool.executable, tool.args);
    }

    bool updateMenu(const QString &id, bool on) {
        const auto relative = "/kio/servicemenus/pt-" + id + ".desktop";
        const auto installed = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../share" + relative);
        const auto hidden = installed + ".disabled";
        if (QFileInfo(QFileInfo(installed).absolutePath()).isWritable()) {
            const QFileInfo source(on ? hidden : installed), dest(on ? installed : hidden);
            if (source.isSymLink() || dest.isSymLink()) return false;
            if (!source.exists()) return dest.isFile();
            return source.isFile() && !dest.exists() && QFile::rename(source.filePath(), dest.filePath());
        }

        // Only the exact override written by this panel belongs to PowerToys.
        const auto path = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + relative;
        const QFileInfo info(path);
        if (!QFileInfo(installed).isFile() || info.isSymLink()) return false;
        const QByteArray marker("[Desktop Entry]\nType=Service\nHidden=true\n");
        QFile file(path);
        if (info.exists()) {
            if (!info.isFile() || info.size() != marker.size() ||
                !file.open(QIODevice::ReadOnly) || file.readAll() != marker) return false;
            file.close();
            return !on || file.remove();
        }
        if (on) return true;
        if (!QDir().mkpath(info.absolutePath()) || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return false;
        if (file.write(marker) == marker.size() && file.flush()) return true;
        file.remove();
        return false;
    }

    bool background(const QString &id, bool on) {
        if (id == "paste") return launch(id, {on ? "--background" : "--quit"});
        if (id == "shelf") return launch(id, {on ? "--watch" : "--stop-watch"});
        if (!std::ranges::any_of(fileTools, [&](const Tool &tool) { return tool.id == id; })
            || updateMenu(id, on)) return true;
        const auto message = pt::tr("Не вдалося змінити меню Dolphin «%1». Перевірте власні файли меню й права доступу.",
                                    "Could not change the Dolphin menu for %1. Check custom menu files and permissions.").arg(id);
        if (ready) report(message, true);
        else startupWarnings << message;
        return false;
    }

    bool isEnabled(const QString &id) const {
        return settings.value(id + "/enabled", true).toBool();
    }

    QKeySequence activeShortcut(const Entry &entry) const {
        if (!entry.shortcut || !entry.action->isEnabled()) return {};
        return KGlobalAccel::self()->shortcut(entry.action).value(0);
    }

    QString shortcutText(const Entry &entry) const {
        return activeShortcut(entry).toString(QKeySequence::NativeText);
    }

    void syncShortcut(const Entry &entry) {
        const auto accepted = activeShortcut(entry);
        entry.shortcut->setKeySequence(accepted);
        entry.clearKey->setEnabled(!accepted.isEmpty());
        settings.setValue(entry.tool.id + "/key", accepted.toString());
        if (entry.resetKey)
            entry.resetKey->setEnabled(entry.action->isEnabled() && accepted != QKeySequence(entry.tool.shortcut));
    }

    void refreshLaunchers() {
        const auto key = focusKey(focusWidget());
        refreshOverview();
        if (key.startsWith("quick/"))
            QTimer::singleShot(0, uiRoot, [this, key] { restoreFocus(uiRoot, key); });
        if (!searchBox->text().trimmed().isEmpty()) refreshSearch();
    }

    bool bindShortcut(const Entry &entry, QKeySequence requested) {
        auto *accel = KGlobalAccel::self();
        const auto &tool = entry.tool;
        const auto suspended = tool.id + "/suspendedKey";
        if (!entry.action->isEnabled()) {
            // A disabled module has no active key, but keep the user's choice for re-enabling.
            if (!settings.contains(suspended)) settings.setValue(suspended, requested.toString());
            requested = {};
        } else {
            settings.remove(suspended);
        }
        if (!tool.shortcut.isEmpty())
            accel->setDefaultShortcut(entry.action, {QKeySequence(tool.shortcut)}, KGlobalAccel::NoAutoloading);
        const auto previous = activeShortcut(entry);
        if (requested.isEmpty()) {
            accel->removeAllShortcuts(entry.action);
        } else if (previous != requested) {
            accel->setShortcut(entry.action, {requested}, KGlobalAccel::NoAutoloading);
            if (activeShortcut(entry).isEmpty() && !previous.isEmpty())
                accel->setShortcut(entry.action, {previous}, KGlobalAccel::NoAutoloading);
        }
        syncShortcut(entry);
        if (requested == activeShortcut(entry)) return true;
        const auto message = pt::tr("Не вдалося призначити %1 для «%2». Комбінація може бути зайнята.",
                                    "Could not assign %1 to “%2”. The shortcut may already be in use.")
                                 .arg(requested.toString(QKeySequence::NativeText), tool.name.get());
        if (ready) report(message, true);
        else startupWarnings << message;
        return false;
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

        auto *card = pt::makeCard();
        card->setObjectName("moduleCard");
        card->setAccessibleName(nameStr);
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(16, 14, 16, 14);
        cardLayout->setSpacing(8);

        // Top row: Icon + Title/Badge + ToggleSwitch
        auto *topRow = new AdaptiveRow(20);
        topRow->setSpacing(12);

        auto *iconHolder = addCardIcon(topRow, icon);

        auto *headCol = new QVBoxLayout;
        headCol->setSpacing(4);
        auto *title = wrapLabel(nameStr);
        title->setProperty("ptSection", true);
        headCol->addWidget(title);

        if (!badgeStr.isEmpty()) {
            headCol->addWidget(wrapLabel(badgeStr, "badgePill"));
        }
        topRow->addLayout(headCol, 1);

        auto *rightCol = new QVBoxLayout;
        rightCol->setAlignment(Qt::AlignTop | Qt::AlignRight);
        rightCol->setSpacing(3);
        auto *sw = new ToggleSwitch(nameStr, pt::tr("Увімкнути або вимкнути модуль «%1»",
                                                   "Enable or disable module “%1”").arg(nameStr));
        sw->setProperty("focusKey", "module/" + id);
        sw->setChecked(isEnabled(id));
        auto *stateLabel = new QLabel;
        stateLabel->setProperty("ptMuted", true);
        stateLabel->setAlignment(Qt::AlignRight);
        rightCol->addWidget(sw, 0, Qt::AlignRight);
        rightCol->addWidget(stateLabel, 0, Qt::AlignRight);
        topRow->addLayout(rightCol);
        cardLayout->addLayout(topRow);

        auto *detail = wrapLabel(detailStr);
        cardLayout->addWidget(detail);
        if (!hintStr.isEmpty()) {
            cardLayout->addWidget(wrapLabel(hintStr, "mutedText"));
        }

        auto *controls = new AdaptiveRow(32);
        controls->setContentsMargins(0, 4, 0, 0);
        controls->setSpacing(8);

        auto *action = actionForTool(group, tool);
        auto *run = new QPushButton(icon, actionStr);
        run->setProperty("focusKey", "run/" + id);
        run->setAccessibleName(actionStr + " · " + nameStr);
        run->setCursor(Qt::PointingHandCursor);
        connect(run, &QPushButton::clicked, action, &QAction::trigger);
        controls->addWidget(run);

        QPushButton *openFile = nullptr;
        if (tool.executable.isEmpty()) {
            openFile = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("З файлу…", "From File…"));
            openFile->setCursor(Qt::PointingHandCursor);
            openFile->setProperty("focusKey", "file/" + id);
            openFile->setAccessibleName(openFile->text() + " · " + nameStr);
            connect(openFile, &QPushButton::clicked, this, [this, id] {
                auto path = QFileDialog::getOpenFileName(
                    this, pt::tr("Виберіть зображення", "Select Image"), {},
                    pt::tr("Зображення (*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff)",
                           "Images (*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff)"));
                if (!path.isEmpty()) start(id == "OCR", path);
            });
            controls->addWidget(openFile);
        }

        QKeySequenceEdit *shortcut = nullptr;
        QToolButton *resetKey = nullptr;
        QLabel *keyLabel = nullptr;
        QToolButton *clearKey = nullptr;

        if (tool.allowShortcut) {
            keyLabel = new QLabel(pt::tr("Клавіші:", "Shortcut:"));
            keyLabel->setProperty("ptMuted", true);
            auto *keyControls = new AdaptiveRow;
            keyControls->addWidget(keyLabel);
            auto *keyRow = new QHBoxLayout;
            keyControls->addLayout(keyRow, 1);
            shortcut = new QKeySequenceEdit;
            keyLabel->setBuddy(shortcut);
            shortcut->setProperty("focusKey", "shortcut/" + id);
            shortcut->setAccessibleName(pt::tr("Комбінація для «%1»", "Shortcut for “%1”").arg(nameStr));
            shortcut->setMaximumSequenceLength(1);
            shortcut->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            shortcut->setMinimumWidth(shortcut->fontMetrics().horizontalAdvance("Meta+Shift+W") + 32);
            shortcut->setToolTip(pt::tr("Натисніть і введіть нову глобальну комбінацію клавіш",
                                        "Click and press a new global key combination"));
            keyRow->addWidget(shortcut, 1);
            controls->addLayout(keyControls, 1);
            clearKey = new QToolButton;
            clearKey->setIcon(QIcon::fromTheme("edit-clear"));
            if (clearKey->icon().isNull()) clearKey->setIcon(style()->standardIcon(QStyle::SP_LineEditClearButton));
            clearKey->setAccessibleName(pt::tr("Прибрати комбінацію для «%1»", "Clear shortcut for “%1”").arg(nameStr));
            clearKey->setToolTip(clearKey->accessibleName());
            clearKey->setProperty("focusKey", "clear/" + id);
            clearKey->setAutoRaise(true);
            clearKey->setCursor(Qt::PointingHandCursor);
            keyRow->addWidget(clearKey);

            if (!tool.shortcut.isEmpty()) {
                resetKey = new QToolButton;
                resetKey->setIcon(QIcon::fromTheme("edit-undo"));
                if (resetKey->icon().isNull()) resetKey->setIcon(style()->standardIcon(QStyle::SP_DialogResetButton));
                resetKey->setToolTip(pt::tr("Скинути до стандартної: ", "Reset to default: ") + tool.shortcut);
                resetKey->setAccessibleName(pt::tr("Скинути комбінацію для «%1»", "Reset shortcut for “%1”").arg(nameStr));
                resetKey->setAccessibleDescription(resetKey->toolTip());
                resetKey->setProperty("focusKey", "reset/" + id);
                resetKey->setAutoRaise(true);
                resetKey->setCursor(Qt::PointingHandCursor);
                keyRow->addWidget(resetKey);
            }
        }

        cardLayout->addLayout(controls);

        const auto index = entries.size();
        entries.append({
            tool, categoryName, pageIndex, action, sw, card, shortcut, resetKey, clearKey,
            (nameStr + " " + detailStr + " " + hintStr + " " + badgeStr + " " +
             tool.name.uk + " " + tool.name.en + " " + tool.detail.uk + " " + tool.detail.en + " " +
             tool.hint.uk + " " + tool.hint.en + " " + tool.badge.uk + " " + tool.badge.en + " " +
             id + " " + categoryName).toLower()
        });

        if (shortcut) {
            const auto edit = [this, index](const QKeySequence &seq) {
                if (!ready || seq == activeShortcut(entries.at(index))) return;
                bindShortcut(entries.at(index), seq);
                refreshLaunchers();
            };
            // Recording starts with a temporary clear. Keep the previous binding
            // until editing finishes so a conflict can roll back to it.
            connect(shortcut, &QKeySequenceEdit::editingFinished, this, [shortcut, edit] {
                if (shortcut->isEnabled()) edit(shortcut->keySequence());
            });
            connect(clearKey, &QToolButton::clicked, this, [edit] { edit({}); });
            if (resetKey) connect(resetKey, &QToolButton::clicked, this, [edit, key = tool.shortcut] {
                edit(QKeySequence(key));
            });
        }

        const auto applyState = [=, this](bool on, bool changed) {
            if ((changed || !initialBootDone) && !background(id, on) && changed) {
                const QSignalBlocker blocker(sw);
                sw->setChecked(!on);
                return;
            }
            action->setEnabled(on);
            run->setEnabled(on);
            if (openFile) openFile->setEnabled(on);
            detail->setEnabled(on);
            title->setEnabled(on);
            if (iconHolder) iconHolder->setEnabled(on);
            if (shortcut) shortcut->setEnabled(on);
            if (keyLabel) keyLabel->setEnabled(on);
            stateLabel->setText(on ? pt::tr("Увімкнено", "Enabled") : pt::tr("Вимкнено", "Disabled"));
            card->setProperty("disabledCard", !on);
            card->style()->unpolish(card);
            card->style()->polish(card);

            bool bound = true;
            if (changed) settings.setValue(id + "/enabled", on);
            if (shortcut) {
                const auto &entry = entries.at(index);
                if (changed || !initialBootDone) {
                    const auto key = settings.value(id + "/suspendedKey", settings.value(id + "/key", tool.shortcut));
                    bound = bindShortcut(entry, QKeySequence(key.toString()));
                } else {
                    syncShortcut(entry);
                }
            }
            if (!changed) return;
            settings.sync();
            refreshLaunchers();
            if (bound)
                report(pt::tr("«%1» %2.", "“%1” %2.")
                           .arg(nameStr, on ? pt::tr("увімкнено", "enabled") : pt::tr("вимкнено", "disabled")));
        };

        connect(sw, &QAbstractButton::toggled, this, [applyState](bool on) { applyState(on, true); });
        applyState(sw->isChecked(), false);
        return card;
    }

    FitScrollArea *buildCategoryPage(const QString &title, const QString &subtitle,
                               const QString &bannerText, const QList<Tool> &tools) {
        auto *page = new QWidget;
        auto *outer = new QVBoxLayout(page);
        outer->setContentsMargins(24, 20, 24, 20);
        outer->setSpacing(14);

        auto *heading = wrapLabel(title);
        heading->setProperty("ptTitle", true);
        outer->addWidget(heading);

        outer->addWidget(wrapLabel(subtitle, "mutedText"));

        if (!bannerText.isEmpty()) {
            auto *banner = new QFrame;
            banner->setProperty("ptBanner", true);
            auto *bl = new QHBoxLayout(banner);
            bl->setContentsMargins(12, 10, 12, 10);
            bl->setSpacing(10);
            addIcon(bl, QIcon::fromTheme("dialog-information"), 18, Qt::AlignTop);
            bl->addWidget(wrapLabel(bannerText), 1);
            outer->addWidget(banner);
        }

        auto *group = menu ? menu->addMenu(title) : nullptr;
        for (const auto &tool : tools) {
            outer->addWidget(buildCard(group, title, stack->count(), tool));
        }
        outer->addStretch();

        auto *scroll = new FitScrollArea;
        scroll->setWidget(page);
        return scroll;
    }

    QString patchesBin() const {
        return QCoreApplication::applicationDirPath() + "/pt-patches";
    }

    void updatePatchStatus() {
        const bool loading = patchBusy && patchSuccess.isEmpty();
        const QString progress = loading ? pt::tr("Перевіряю стан патчів…", "Checking patch status…")
                                         : pt::tr("Змінюю налаштування…", "Updating settings…");
        QStringList messages;
        if (!patchActionError.isEmpty()) messages << patchActionError;
        if (!patchReadError.isEmpty()) messages << patchReadError;
        if (!guardWarning.isEmpty()) messages << guardWarning;
        if (patchBusy) messages << progress;
        patchProgress->setVisible(patchBusy);
        patchProgress->setAccessibleName(progress);
        patchProgress->setToolTip(progress);
        patchStatus->setText(messages.join('\n'));
        patchStatus->setVisible(!messages.isEmpty());
        patchRetry->setVisible(!patchReadError.isEmpty() || !guardWarning.isEmpty());
        patchRetry->setEnabled(!patchBusy);
        patchControls->setEnabled(!patchBusy && patchReadError.isEmpty() && !cachedPatches.isEmpty());

        if (patchBusy) {
            patchCount->setText(progress);
        } else if (!patchReadError.isEmpty()) {
            patchCount->setText(pt::tr("Стан недоступний", "Status unavailable"));
        } else {
            int applied = 0, partial = 0, unknown = 0;
            for (const auto &obj : std::as_const(cachedPatches)) {
                if (!obj.value("error").toString().isEmpty()) ++unknown;
                else if (obj.value("partial").toBool()) ++partial;
                else if (obj.value("applied").toBool()) ++applied;
            }
            auto text = pt::tr("%1 з %2 застосовано", "%1 of %2 applied").arg(applied).arg(cachedPatches.size());
            if (partial) text += pt::tr(" · частково: %1", " · partial: %1").arg(partial);
            if (unknown) {
                text += pt::tr(" · невідомо: %1", " · unknown: %1").arg(unknown);
                patchRetry->show();
            }
            patchCount->setText(text);
        }
    }

    void startPatchJob(QStringList args = {}, const QString &success = {}) {
        if (patchBusy) return;
        if (auto *focused = focusWidget(); focused && patchControls->isAncestorOf(focused))
            pendingPatchFocus = focusKey(focused);
        patchBusy = true;
        patchTimedOut = false;
        patchReadError.clear();
        patchSuccess = success;
        if (args.isEmpty()) args << "--status";
        else patchActionError.clear();
        updatePatchStatus();
        patchTimeout.start(success.isEmpty() ? 10000 : 60000);
        patchProcess.start(patchesBin(), QStringList{"--lang", pt::resolvedLang()} + args);
    }

    void finishPatchJob(int code, QProcess::ExitStatus exitStatus) {
        patchTimeout.stop();
        patchBusy = false;
        const auto data = patchProcess.readAllStandardOutput();
        QString error;
        if (patchTimedOut) {
            error = pt::tr("Перевищено час очікування pt-patches.", "pt-patches timed out.");
        } else if (code || exitStatus != QProcess::NormalExit) {
            error = QString::fromUtf8(patchProcess.readAllStandardError()).trimmed();
            if (error.isEmpty()) {
                if (exitStatus == QProcess::CrashExit) error = patchProcess.errorString();
                else if (code == 3 && !patchSuccess.isEmpty())
                    error = pt::tr("Зміни збережено, але не вдалося оновити сеанс.",
                                   "Changes saved, but the session could not be reloaded.");
                else error = pt::tr("pt-patches завершився з кодом %1.", "pt-patches exited with code %1.").arg(code);
            }
        }
        if (!patchSuccess.isEmpty()) {
            if (code == 3 && exitStatus == QProcess::NormalExit && !patchTimedOut) {
                patchActionError = error;
            } else if (!error.isEmpty()) {
                patchActionError = pt::tr("Помилка зміни патчів: ", "Patch operation failed: ") + error;
            } else {
                report(patchSuccess);
            }
            syncPrimaryGuard();
            // Even a failed batch or reload can have changed some settings.
            startPatchJob();
            return;
        }
        if (patchProcess.arguments().value(1) != pt::resolvedLang()) {
            startPatchJob();
            return;
        }

        QList<QJsonObject> result;
        if (error.isEmpty()) {
            const auto array = QJsonDocument::fromJson(data).array();
            QSet<QString> ids;
            for (const auto &value : array) {
                const auto obj = value.toObject();
                const auto id = obj.value("id").toString();
                if (id.isEmpty() || ids.contains(id) || obj.value("name").toString().isEmpty()
                    || !obj.value("applied").isBool()
                    || (obj.contains("partial") && !obj.value("partial").isBool())
                    || (obj.contains("managed") && !obj.value("managed").isBool())
                    || (obj.contains("error") && !obj.value("error").isString())) {
                    result.clear();
                    break;
                }
                ids.insert(id);
                result.append(obj);
            }
            if (result.isEmpty())
                error = pt::tr("Некоректна відповідь pt-patches.", "Invalid status response from pt-patches.");
        }
        if (!error.isEmpty()) {
            patchReadError = pt::tr("Не вдалося перевірити патчі: ", "Could not check patches: ") + error;
        } else if (cachedPatches != result) {
            cachedPatches = std::move(result);
            renderPatches();
            if (!searchBox->text().trimmed().isEmpty()) refreshSearch();
        }
        updatePatchStatus();
        if (!patchActionError.isEmpty() || !patchReadError.isEmpty())
            report(patchStatus->text().simplified().left(240), true);
        if (!pendingPatchFocus.isEmpty()) {
            const auto key = std::exchange(pendingPatchFocus, QString());
            QTimer::singleShot(0, patchesPage, [this, key] {
                if (!patchesPage->isVisible() || patchBusy) return;
                if (!patchReadError.isEmpty()) patchRetry->setFocus();
                else if (key.startsWith("patchCard/")) {
                    if (auto *card = patchCards.value(key.section('/', 1))) revealCard(patchesPage, card, card);
                } else {
                    restoreFocus(patchesPage, key);
                }
            });
        }
    }

    void renderPatches() {
        const auto pos = patchesPage->position();
        clearLayout(patchesLayout);
        patchCards.clear();
        patchesPage->restorePosition(pos);

        auto *heading = wrapLabel(pt::tr("Патчі й твіки Plasma", "Plasma Patches & Tweaks"));
        heading->setProperty("ptTitle", true);
        patchesLayout->addWidget(heading);
        patchesLayout->addWidget(wrapLabel(
            pt::tr("Зміни діють у вашому обліковому записі. Перед застосуванням перегляньте список.",
                   "Changes affect your account. Review the list before applying them."), "mutedText"));

        auto *bBtns = new AdaptiveRow;
        bBtns->setSpacing(8);
        auto *recBtn = new QPushButton(QIcon::fromTheme("view-list-details"),
                                       pt::tr("Рекомендовані патчі…", "Review recommended…"));
        recBtn->setProperty("focusKey", "patch/recommended");
        connect(recBtn, &QPushButton::clicked, this, [this] {
            QStringList recommendations;
            for (const auto &patch : std::as_const(cachedPatches))
                if (patch.value("recommended").toBool())
                    recommendations << patch.value("name").toString();
            auto *question = new QMessageBox(QMessageBox::Question,
                pt::tr("Рекомендовані патчі", "Recommended patches"),
                pt::tr("Застосувати ці зміни до вашого сеансу Plasma?",
                       "Apply these changes to your Plasma session?"),
                QMessageBox::Apply | QMessageBox::Cancel, this);
            question->setTextFormat(Qt::PlainText);
            question->setInformativeText(recommendations.join('\n'));
            question->setAttribute(Qt::WA_DeleteOnClose);
            question->setDefaultButton(QMessageBox::Cancel);
            connect(question, &QMessageBox::finished, this, [this](int answer) {
                if (answer == QMessageBox::Apply && patchControls->isEnabled())
                    startPatchJob({"--apply-recommended"}, pt::tr("Рекомендовані патчі застосовано.",
                                                                 "Recommended patches applied."));
            });
            question->open();
        });
        bBtns->addWidget(recBtn);
        auto *resetBtn = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скинути всі", "Reset All"));
        resetBtn->setCursor(Qt::PointingHandCursor);
        resetBtn->setProperty("focusKey", "patch/reset");
        connect(resetBtn, &QPushButton::clicked, this, [this] {
            auto *question = new QMessageBox(QMessageBox::Question,
                pt::tr("Скинути системні твіки", "Reset System Tweaks"),
                pt::tr("Скасувати всі зміни, внесені PowerToys?", "Revert all changes made by PowerToys?"),
                QMessageBox::Yes | QMessageBox::No, this);
            question->setAttribute(Qt::WA_DeleteOnClose);
            question->setDefaultButton(QMessageBox::No);
            connect(question, &QMessageBox::finished, this, [this](int answer) {
                if (answer == QMessageBox::Yes && patchControls->isEnabled())
                    startPatchJob({"--reset-all"}, pt::tr("Зміни PowerToys скасовано.", "PowerToys changes reverted."));
            });
            question->open();
        });
        bBtns->addWidget(resetBtn);
        patchesLayout->addLayout(bBtns);

        for (const auto &obj : cachedPatches) {
            const auto pid = obj.value("id").toString();
            const auto name = obj.value("name").toString();
            const auto badge = obj.value("badge").toString();
            const auto iconName = obj.value("icon").toString();
            const auto summary = obj.value("summary").toString();
            const auto detail = obj.value("detail").toString();
            const bool rec = obj.value("recommended").toBool();
            const bool partial = obj.value("partial").toBool();
            const bool applied = obj.value("applied").toBool() && !partial;
            const bool managed = obj.value("managed").toBool(true);
            const auto error = obj.value("error").toString();

            auto *card = pt::makeCard();
            patchCards.insert(pid, card);
            card->setObjectName("moduleCard");
            card->setAccessibleName(name);
            card->setProperty("focusKey", "patchCard/" + pid);
            card->setFocusPolicy(Qt::ClickFocus);
            auto *cl = new QVBoxLayout(card);
            cl->setContentsMargins(16, 14, 16, 14);
            cl->setSpacing(8);

            auto *top = new AdaptiveRow(20);
            top->setSpacing(12);
            addCardIcon(top, QIcon::fromTheme(iconName, QIcon::fromTheme("configure")));

            auto *headCol = new QVBoxLayout;
            headCol->setSpacing(4);
            auto *t = wrapLabel(name);
            t->setProperty("ptSection", true);
            const auto issueUrl = obj.value("url").toString();
            if (!issueUrl.isEmpty() && name.contains(QLatin1String("KDE #408233"))) {
                QString rich = name.toHtmlEscaped();
                rich.replace(QLatin1String("KDE #408233"),
                             QStringLiteral("<a href=\"%1\">KDE #408233</a>").arg(issueUrl.toHtmlEscaped()));
                t->setTextFormat(Qt::RichText);
                t->setOpenExternalLinks(true);
                t->setTextInteractionFlags(Qt::TextBrowserInteraction);
                t->setText(rich);
            }
            headCol->addWidget(t);

            QStringList labels;
            if (!badge.isEmpty()) labels << badge;
            if (rec) labels << pt::tr("Рекомендовано", "Recommended");
            if (!labels.isEmpty()) headCol->addWidget(wrapLabel(labels.join(" · "), "mutedText"));
            top->addLayout(headCol, 1);

            auto *rightCol = new QVBoxLayout;
            rightCol->setAlignment(Qt::AlignTop | Qt::AlignRight);
            rightCol->setSpacing(3);
            const auto description = applied && !managed
                ? pt::tr("Ці налаштування вже діяли. PowerToys не має змін для скасування.",
                         "These settings were already active. PowerToys has no changes to revert.")
                : pt::tr("Увімкнути або вимкнути патч «%1»", "Enable or disable patch “%1”").arg(name);
            auto *sw = new ToggleSwitch(name, description);
            sw->setProperty("focusKey", "patch/" + pid);
            sw->setChecked(applied);
            sw->setEnabled(error.isEmpty() && (!applied || managed));
            if (!error.isEmpty()) sw->setAccessibleDescription(error);
            else if (partial) sw->setAccessibleDescription(pt::tr("Застосовано частково. Увімкніть, щоб відновити патч.",
                                                                  "Partially applied. Enable to repair this patch."));
            auto *st = new QLabel(!error.isEmpty() ? pt::tr("Невідомо", "Unknown")
                                          : partial ? pt::tr("Частково", "Partial")
                                          : applied ? pt::tr("Активно", "Active") : pt::tr("Вимкнено", "Disabled"));
            st->setProperty("ptMuted", true);
            st->setAlignment(Qt::AlignRight);
            rightCol->addWidget(sw, 0, Qt::AlignRight);
            rightCol->addWidget(st, 0, Qt::AlignRight);
            top->addLayout(rightCol);
            cl->addLayout(top);

            cl->addWidget(wrapLabel(summary));
            cl->addWidget(wrapLabel(detail, "mutedText"));

            if (applied && !managed) cl->addWidget(wrapLabel(description));
            if (!error.isEmpty()) {
                auto *warning = wrapLabel(error);
                warning->setTextFormat(Qt::PlainText);
                cl->addWidget(warning);
            }
            const auto change = [this, pid, name](bool on) {
                startPatchJob({on ? "--apply" : "--revert", pid},
                    on ? pt::tr("Патч «%1» застосовано.", "Patch “%1” applied.").arg(name)
                       : pt::tr("Патч «%1» вимкнено.", "Patch “%1” reverted.").arg(name));
            };
            connect(sw, &QAbstractButton::clicked, this, [sw, applied, change](bool on) {
                sw->setChecked(applied); // Only --status can confirm the resulting state.
                change(on);
            });
            if (!applied && obj.value("managed").toBool()) {
                auto *revert = new QPushButton(pt::tr("Скасувати зміни", "Revert changes"));
                revert->setAccessibleName(revert->text() + " · " + name);
                revert->setProperty("focusKey", "revert/" + pid);
                connect(revert, &QPushButton::clicked, this, [change] { change(false); });
                cl->addWidget(revert);
            }

            patchesLayout->addWidget(card);
        }
        patchesLayout->addStretch();
    }

    bool inQuickLaunch(const Tool &tool) const {
        return settings.value(tool.id + "/quickLaunch", tool.quickLaunch).toBool();
    }

    void customizeLaunchers() {
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(pt::tr("Швидкий запуск", "Quick Launch"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        auto *column = new QVBoxLayout(dialog);
        auto *list = new QListWidget;
        list->setAccessibleName(dialog->windowTitle());
        list->setWordWrap(true);
        list->setResizeMode(QListView::Adjust);
        for (const auto &entry : std::as_const(entries)) {
            auto *item = new QListWidgetItem(entry.action->icon(), entry.tool.name.get(), list);
            item->setCheckState(inQuickLaunch(entry.tool) ? Qt::Checked : Qt::Unchecked);
            item->setToolTip(entry.tool.detail.get());
            if (!entry.action->isEnabled()) item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
        }
        auto *hint = wrapLabel(pt::tr("Виберіть інструменти для огляду. Вимкнені модулі приховано.",
                                      "Choose tools for the overview. Disabled modules stay hidden."), "mutedText");
        column->addWidget(hint);
        column->addWidget(list, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel |
                                              QDialogButtonBox::RestoreDefaults);
        column->addWidget(buttons);
        connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, dialog, [this, list] {
            for (int i = 0; i < list->count(); ++i)
                list->item(i)->setCheckState(entries.at(i).tool.quickLaunch ? Qt::Checked : Qt::Unchecked);
        });
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(dialog, &QDialog::accepted, this, [this, list] {
            for (int i = 0; i < list->count(); ++i) {
                const auto &tool = entries.at(i).tool;
                const auto key = tool.id + "/quickLaunch";
                const bool chosen = list->item(i)->checkState() == Qt::Checked;
                if (chosen == tool.quickLaunch) settings.remove(key);
                else settings.setValue(key, chosen);
            }
            settings.sync();
            refreshOverview();
            QTimer::singleShot(0, uiRoot, [this] { restoreFocus(uiRoot, "quick/customize"); });
        });
        dialog->resize(QSize(480, 540).boundedTo(safeAvailableSize() * 0.9));
        dialog->open();
    }

    void refreshOverview() {
        if (!overviewLayout) return;
        clearLayout(overviewLayout);
        const auto enabled = std::ranges::count_if(entries, [](const Entry &e) { return e.toggle->isChecked(); });
        sidebarSummary->setText(pt::tr("Увімкнено модулів: %1 із %2", "%1 of %2 modules enabled")
                                    .arg(enabled).arg(entries.size()));

        auto *heading = new AdaptiveRow(19);
        auto *quickTitle = wrapLabel(pt::tr("Швидкий запуск", "Quick Launch"));
        quickTitle->setProperty("ptTitle", true);
        heading->addWidget(quickTitle, 1);
        auto *edit = new QPushButton(QIcon::fromTheme("configure"), pt::tr("Налаштувати…", "Customize…"));
        edit->setProperty("focusKey", "quick/customize");
        connect(edit, &QPushButton::clicked, this, &Panel::customizeLaunchers);
        heading->addWidget(edit);
        overviewLayout->addLayout(heading);

        auto *grid = new AdaptivePairs;
        grid->setSpacing(10);
        overviewLayout->addLayout(grid);
        for (const auto &e : entries) {
            if (!e.action->isEnabled() || !inQuickLaunch(e.tool)) continue;
            auto *tile = new QuickTile;
            tile->setObjectName("quickTile");
            tile->setAccessibleName(e.tool.name.get());
            tile->setProperty("focusKey", "quick/" + e.tool.id);
            tile->setCursor(Qt::PointingHandCursor);
            tile->setToolTip(e.tool.detail.get());
            auto *tl = new QHBoxLayout(tile);
            tl->setContentsMargins(14, 12, 14, 12);
            tl->setSpacing(12);
            addIcon(tl, e.action->icon(), 24);
            auto *text = new AdaptiveRow(18);
            auto *name = wrapLabel(e.tool.name.get());
            name->setProperty("ptSection", true);
            text->addWidget(name, 1);
            const auto key = shortcutText(e);
            if (!key.isEmpty()) {
                auto *sub = new QLabel(key);
                sub->setObjectName("keycap");
                text->addWidget(sub, 0, Qt::AlignLeft);
            }
            tile->setAccessibleDescription(key + " " + e.tool.detail.get());
            tl->addLayout(text, 1);
            QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            policy.setHeightForWidth(true);
            tile->setSizePolicy(policy);
            connect(tile, &QPushButton::clicked, e.action, &QAction::trigger);
            grid->addCell(tile);
        }

        if (!grid->count())
            grid->addWidget(wrapLabel(pt::tr("Натисніть «Налаштувати», щоб додати інструменти.",
                                             "Use Customize to add tools here."), "mutedText"));

        auto *settingsTitle = wrapLabel(pt::tr("Налаштування сеансу", "Session settings"));
        settingsTitle->setProperty("ptSection", true);
        overviewLayout->addWidget(settingsTitle);
        auto *links = new AdaptiveRow(36);
        links->setSpacing(10);
        overviewLayout->addLayout(links);
        auto link = [&](const QString &id, const QString &icon, const QString &name) {
            auto *tile = new QuickTile;
            tile->setObjectName("quickTile");
            tile->setProperty("focusKey", "quick/settings/" + id);
            tile->setAccessibleName(name);
            tile->setCursor(Qt::PointingHandCursor);
            auto *row = new QHBoxLayout(tile);
            row->setContentsMargins(12, 10, 12, 10);
            addIcon(row, QIcon::fromTheme(icon), 20);
            auto *col = new QVBoxLayout;
            col->setSpacing(3);
            col->addWidget(wrapLabel(name));
            auto *value = wrapLabel({}, "mutedText");
            col->addWidget(value);
            row->addLayout(col, 1);
            addIcon(row, QIcon::fromTheme("go-next"), 16);
            tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            links->addWidget(tile, 1);
            connect(tile, &QPushButton::clicked, this, [this, id] {
                if (id == "patches") selectPage(stack->indexOf(patchesPage));
                else goToCard(id, false);
            });
            if (id != "patches") {
                value->setText(isEnabled(id) ? pt::tr("Увімкнено", "Enabled") : pt::tr("Вимкнено", "Disabled"));
                tile->setAccessibleDescription(value->text());
            }
            return value;
        };
        link("shelf", "folder-open", pt::tr("Жест для полиці", "Drag Shelf gesture"));
        link("paste", "edit-paste", pt::tr("Історія буфера", "Clipboard history"));
        patchCount = link("patches", "configure", pt::tr("Патчі Plasma", "Plasma patches"));
        updatePatchStatus();

        auto *sheetTitle = new QToolButton;
        sheetTitle->setText(pt::tr("Активні гарячі клавіші", "Active Global Shortcuts"));
        sheetTitle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        sheetTitle->setAutoRaise(true);
        sheetTitle->setCheckable(true);
        sheetTitle->setChecked(shortcutsExpanded);
        sheetTitle->setProperty("focusKey", "quick/shortcuts");
        overviewLayout->addWidget(sheetTitle, 0, Qt::AlignLeft);

        auto *sheetCard = pt::makeCard();
        auto *sheet = new AdaptivePairs;
        sheetCard->setLayout(sheet);
        sheet->setContentsMargins(14, 12, 14, 12);
        sheet->setSpacing(10);
        for (const auto &e : entries) {
            const auto key = shortcutText(e);
            if (key.isEmpty()) continue;
            auto *cell = new QWidget;
            auto *line = new AdaptiveRow(15);
            cell->setLayout(line);
            line->setContentsMargins(0, 0, 0, 0);
            auto *label = new QLabel(key);
            label->setObjectName("keycap");
            line->addWidget(label, 0, Qt::AlignLeft);
            line->addWidget(wrapLabel(e.tool.name.get()), 1);
            sheet->addCell(cell);
        }
        if (!sheet->count()) {
            sheet->addWidget(wrapLabel(pt::tr("Немає призначених глобальних комбінацій.",
                                              "No global shortcuts assigned."), "mutedText"));
        }
        overviewLayout->addWidget(sheetCard);
        const auto showSheet = [this, sheetTitle, sheetCard](bool open) {
            shortcutsExpanded = open;
            sheetTitle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            sheetCard->setVisible(open);
        };
        connect(sheetTitle, &QToolButton::toggled, sheetCard, showSheet);
        showSheet(shortcutsExpanded);
        overviewLayout->addStretch();
    }

    void setPrimaryGuard(bool enabled) {
        guardWanted = enabled;
        if (!guardWarning.isEmpty()) {
            guardWarning.clear();
            updatePatchStatus();
        }
        if (!enabled) {
            if (primaryGuard.state() != QProcess::NotRunning && !guardStopping) {
                guardStopping = true;
                guardStop.start(800);
                primaryGuard.terminate();
            }
            return;
        }
        if (primaryGuard.state() != QProcess::NotRunning) return;
        if (!QProcess::startDetached("wl-copy", {"--primary", "--clear"})) {
            guardFailed();
            return;
        }
        primaryGuard.start("wl-paste", {"--primary", "--watch", "sh", "-c",
                                        "if [ \"$(head -c 1 | wc -c)\" -gt 0 ]; then wl-copy --primary --clear; fi"});
    }

    void guardFailed() {
        guardWarning = pt::tr("Захист від вставлення середньою кнопкою не працює. Перевірте wl-clipboard і повторіть перевірку.",
                              "The middle-click paste guard is not running. Check wl-clipboard and retry.");
        updatePatchStatus();
        report(guardWarning, true);
    }

    void connectPrimaryGuard() {
        primaryGuard.setStandardOutputFile(QProcess::nullDevice());
        primaryGuard.setStandardErrorFile(QProcess::nullDevice());
        guardStop.setSingleShot(true);
        connect(&guardStop, &QTimer::timeout, &primaryGuard, &QProcess::kill);
        connect(&primaryGuard, &QProcess::finished, this, [this] {
            guardStop.stop();
            const bool stopping = std::exchange(guardStopping, false);
            if (!guardWanted) return;
            if (stopping) setPrimaryGuard(true);
            else guardFailed();
        });
        connect(&primaryGuard, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && guardWanted) guardFailed();
        });

        guardTimeout.setSingleShot(true);
        connect(&guardTimeout, &QTimer::timeout, &guardQuery, &QProcess::kill);
        auto complete = [this](int code, QProcess::ExitStatus status) {
            guardTimeout.stop();
            if (guardQueryPending) {
                guardQueryPending = false;
                syncPrimaryGuard();
            } else if (!code && status == QProcess::NormalExit) {
                const auto value = guardQuery.readAllStandardOutput().trimmed().toLower();
                setPrimaryGuard(value == "false");
            }
        };
        connect(&guardQuery, &QProcess::finished, this, complete);
        connect(&guardQuery, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) complete(-1, QProcess::CrashExit);
        });
    }

    void connectPatchJobs() {
        patchTimeout.setSingleShot(true);
        connect(&patchTimeout, &QTimer::timeout, this, [this] {
            patchTimedOut = true;
            patchProcess.kill();
        });
        connect(&patchProcess, &QProcess::finished, this, &Panel::finishPatchJob);
        connect(&patchProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) finishPatchJob(-1, QProcess::CrashExit);
        });
    }

    void updateNavigation() {
        const int unit = fontMetrics().height();
        const bool compact = width() < unit * 48;
        const bool navigating = compact && showNavigation->isChecked();
        showNavigation->setVisible(compact);
        sidebarScroll->setMaximumWidth(compact ? QWIDGETSIZE_MAX : unit * 15);
        sidebarScroll->setMinimumWidth(compact ? 0 : unit * 14);
        sidebarScroll->setVisible(!compact || navigating);
        stack->setVisible(!navigating);
        statusText->setMaximumHeight(fontMetrics().lineSpacing() * 3);
    }

    void selectPage(int index) {
        searchBox->clear();
        navList->setCurrentRow(index);
        stack->setCurrentIndex(index);
        showNavigation->setChecked(false);
    }

    void revealCard(FitScrollArea *page, QFrame *card, QWidget *target) {
        if (!card->isVisible()) return;
        if (target->isEnabled()) target->setFocus(Qt::OtherFocusReason);
        else if (page == patchesPage && !patchBusy) patchRetry->setFocus();
        page->ensureWidgetVisible(card, 8, 12);
        if (card->height() > page->viewport()->height())
            page->verticalScrollBar()->setValue(card->mapTo(page->widget(), QPoint()).y() - 8);
    }

    void goToCard(const QString &id, bool patch) {
        QFrame *card = nullptr;
        QWidget *target = nullptr;
        int index = -1;
        if (patch) {
            index = stack->indexOf(patchesPage);
            card = patchCards.value(id);
            target = card;
            if (patchBusy) pendingPatchFocus = "patchCard/" + id;
        } else {
            for (const auto &entry : std::as_const(entries)) {
                if (entry.tool.id != id) continue;
                index = entry.pageIndex;
                card = entry.card;
                target = entry.toggle;
                break;
            }
        }
        if (!card) return;
        selectPage(index);
        auto *page = static_cast<FitScrollArea *>(stack->widget(index));
        // Wait until the previously hidden page has its actual viewport width.
        QTimer::singleShot(0, card, [this, page, card, target] {
            revealCard(page, card, target);
        });
    }

    void refreshSearch() {
        const auto key = focusKey(focusWidget());
        const auto pos = searchPage->position();
        filterModules(searchBox->text());
        if (key.startsWith("result/"))
            QTimer::singleShot(0, searchPage, [this, key] {
                if (searchPage->isVisible()) restoreFocus(searchPage, key);
            });
        searchPage->restorePosition(pos);
    }

    void filterModules(const QString &query) {
        firstSearchResult.clear();
        firstSearchAction.clear();
        const auto q = query.trimmed().toLower();
        if (q.isEmpty()) {
            stack->setCurrentIndex(lastNonSearchRow);
            return;
        }
        clearLayout(searchResults);
        int found = 0;
        auto addResult = [&](const QString &id, const QString &name, const QString &category,
                             const QString &description, const QString &icon, const Entry *entry) {
            ++found;
            auto *card = pt::makeCard();
            auto *line = new AdaptiveRow(32);
            card->setLayout(line);
            line->setContentsMargins(14, 10, 14, 10);
            line->setSpacing(12);
            auto *summary = new QHBoxLayout;
            addIcon(summary, QIcon::fromTheme(icon, QIcon::fromTheme(entry ? "applications-utilities" : "configure")),
                    24, Qt::AlignTop);
            auto *col = new QVBoxLayout;
            col->setSpacing(4);
            auto *title = wrapLabel(name);
            title->setProperty("ptSection", true);
            col->addWidget(title);
            col->addWidget(wrapLabel(category, "badgePill"));
            if (entry) {
                const auto key = shortcutText(*entry);
                if (!key.isEmpty()) {
                    auto *keycap = new QLabel(key);
                    keycap->setObjectName("keycap");
                    col->addWidget(keycap, 0, Qt::AlignLeft);
                }
            }
            col->addWidget(wrapLabel(description, "mutedText"));
            summary->addLayout(col, 1);
            line->addLayout(summary, 1);

            auto *buttons = new AdaptiveRow;
            auto *go = new QPushButton(pt::tr("Перейти", "Go to"));
            if (found == 1) firstSearchResult = go;
            go->setAccessibleName(go->text() + " · " + name);
            go->setProperty("focusKey", (entry ? "result/module/" : "result/patch/") + id);
            go->setCursor(Qt::PointingHandCursor);
            connect(go, &QPushButton::clicked, this, [this, id, patch = !entry] { goToCard(id, patch); });
            buttons->addWidget(go);
            if (entry) {
                const auto &label = entry->tool.actionLabel;
                auto *run = new QPushButton(label.isEmpty() ? pt::tr("Відкрити", "Open") : label.get());
                run->setProperty("focusKey", "result/run/" + id);
                run->setAccessibleName(run->text() + " · " + name);
                run->setCursor(Qt::PointingHandCursor);
                run->setEnabled(entry->action->isEnabled());
                if (found == 1 && run->isEnabled()) firstSearchAction = run;
                connect(run, &QPushButton::clicked, entry->action, &QAction::trigger);
                buttons->addWidget(run);
            }
            line->addLayout(buttons);
            searchResults->addWidget(card);
        };
        for (const auto &e : std::as_const(entries)) {
            if (!e.searchText.contains(q)) {
                const auto key = activeShortcut(e);
                if (!key.toString().contains(q, Qt::CaseInsensitive)
                    && !key.toString(QKeySequence::NativeText).contains(q, Qt::CaseInsensitive)) continue;
            }
            addResult(e.tool.id, e.tool.name.get(), e.category, e.tool.detail.get(), e.tool.icon, &e);
        }
        const auto category = pt::tr("Патчі й твіки", "Patches & Tweaks");
        for (const auto &obj : std::as_const(cachedPatches)) {
            const auto id = obj.value("id").toString();
            const auto name = obj.value("name").toString();
            const auto summary = obj.value("summary").toString();
            const auto haystack = name + " " + summary + " " + obj.value("detail").toString() + " "
                + obj.value("badge").toString() + " " + id + " " + category + " патчі твіки patches tweaks";
            if (haystack.contains(q, Qt::CaseInsensitive))
                addResult(id, name, category, summary, obj.value("icon").toString(), nullptr);
        }
        searchHeading->setText(found ? pt::tr("Знайдено: %1", "Found: %1").arg(found)
                                     : pt::tr("За запитом «%1» нічого не знайдено",
                                              "No results for “%1”").arg(query.trimmed()));
        searchResults->addStretch();
        stack->setCurrentWidget(searchPage);
    }

    void rebuildUi() {
        const auto query = searchBox ? searchBox->text() : QString();
        const int cursor = searchBox ? searchBox->cursorPosition() : 0;
        const int selection = searchBox ? searchBox->selectionStart() : -1;
        const int selectionEnd = searchBox ? searchBox->selectionEnd() : -1;
        const auto focused = focusKey(focusWidget());
        const int restorePage = lastNonSearchRow;
        const bool navigating = showNavigation && showNavigation->isChecked();
        const auto sidebarPosition = sidebarScroll ? sidebarScroll->position() : QPoint();
        const int navPosition = navList ? navList->verticalScrollBar()->value() : 0;
        QList<QPoint> positions;
        if (stack) {
            for (int i = 0; i < stack->count(); ++i)
                positions.append(static_cast<FitScrollArea *>(stack->widget(i))->position());
        }
        ready = false;
        entries.clear();
        if (menu) {
            menu->clear();
            for (auto *sub : menu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly)) {
                delete sub;
            }
        }
        if (!layout()) {
            auto *outer = new QVBoxLayout(this);
            outer->setContentsMargins(0, 0, 0, 0);
        } else {
            clearLayout(layout());
        }
        uiRoot = new QWidget;
        layout()->addWidget(uiRoot);
        auto *root = new QVBoxLayout(uiRoot);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto *toolbar = new AdaptiveRow(18);
        toolbar->setContentsMargins(12, 8, 12, 8);
        showNavigation = new QToolButton;
        showNavigation->setCheckable(true);
        showNavigation->setChecked(navigating);
        showNavigation->setIcon(QIcon::fromTheme("application-menu", QIcon::fromTheme("view-list-details")));
        showNavigation->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        showNavigation->setText(pt::tr("Розділи", "Categories"));
        showNavigation->setAccessibleName(pt::tr("Розділи й налаштування", "Categories and settings"));
        showNavigation->setToolTip(showNavigation->accessibleName());
        showNavigation->setProperty("focusKey", "navigation");
        toolbar->addWidget(showNavigation);
        searchBox = new QLineEdit;
        searchBox->setObjectName("searchBox");
        searchBox->setPlaceholderText(pt::tr("Пошук модулів і патчів…", "Search modules and patches…"));
        searchBox->setAccessibleName(searchBox->placeholderText());
        searchBox->setToolTip(pt::tr("Ctrl+F — пошук · Enter — перейти · Ctrl+Enter — запустити · Esc — очистити",
                                     "Ctrl+F to search · Enter to locate · Ctrl+Enter to run · Esc to clear"));
        searchBox->setAccessibleDescription(searchBox->toolTip());
        for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
            new QShortcut(QKeySequence(Qt::CTRL | key), searchBox, [this] {
                if (firstSearchAction) firstSearchAction->click();
            }, Qt::WidgetShortcut);
        }
        new QShortcut(QKeySequence(Qt::Key_Escape), searchBox, [this] {
            searchBox->clear();
            showNavigation->setChecked(false);
        }, Qt::WidgetShortcut);
        searchBox->setProperty("focusKey", "search");
        searchBox->setClearButtonEnabled(true);
        const auto searchIcon = QIcon::fromTheme("search");
        if (!searchIcon.isNull()) searchBox->addAction(searchIcon, QLineEdit::LeadingPosition);
        toolbar->addWidget(searchBox, 1);
        root->addLayout(toolbar);

        auto *body = new QHBoxLayout;
        body->setContentsMargins(0, 0, 0, 0);
        body->setSpacing(0);
        root->addLayout(body, 1);

        // Sidebar
        auto *sidebar = new QWidget;
        sidebar->setObjectName("sidebar");
        auto *sideLayout = new QVBoxLayout(sidebar);
        sideLayout->setContentsMargins(12, 16, 12, 12);
        sideLayout->setSpacing(10);

        auto *brandRow = new QHBoxLayout;
        brandRow->setSpacing(10);
        addIcon(brandRow, brandAppIcon(), 36);
        auto *brandText = new QVBoxLayout;
        brandText->setSpacing(1);
        auto *brandTitle = wrapLabel("KDE PowerToys");
        brandTitle->setProperty("ptSection", true);
        auto *brandSub = wrapLabel(pt::tr("Утиліти для Plasma 6", "Plasma 6 Utilities"), "mutedText");
        brandText->addWidget(brandTitle);
        brandText->addWidget(brandSub);
        brandRow->addLayout(brandText, 1);
        sideLayout->addLayout(brandRow);

        navList = new QListWidget;
        navList->setObjectName("navList");
        navList->setIconSize({20, 20});
        navList->setSpacing(2);
        navList->setAccessibleName(pt::tr("Розділи", "Categories"));
        navList->setProperty("focusKey", "categories");
        navList->setWordWrap(true);
        navList->setTextElideMode(Qt::ElideNone);
        navList->setResizeMode(QListView::Adjust);
        navList->setMinimumHeight(fontMetrics().height() * 6);
        sideLayout->addWidget(navList, 1);

        // Theme + Language selectors
        auto *prefBox = pt::makeCard();
        auto *prefGrid = new QGridLayout(prefBox);
        prefGrid->setContentsMargins(8, 8, 8, 8);
        prefGrid->setHorizontalSpacing(6);
        prefGrid->setVerticalSpacing(6);

        auto *themeLbl = new QLabel(pt::tr("Тема", "Theme"));
        themeLbl->setProperty("ptMuted", true);
        auto *themeCombo = new QComboBox;
        themeLbl->setBuddy(themeCombo);
        themeCombo->setAccessibleName(themeLbl->text());
        themeCombo->setProperty("focusKey", "theme");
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

        auto *langLbl = new QLabel(pt::tr("Мова", "Language"));
        langLbl->setProperty("ptMuted", true);
        auto *langCombo = new QComboBox;
        langLbl->setBuddy(langCombo);
        langCombo->setAccessibleName(langLbl->text());
        langCombo->setProperty("focusKey", "language");
        langCombo->addItem(pt::tr("Авто", "Auto"), "auto");
        const auto languageFont = langCombo->fontMetrics();
        for (const auto &l : pt::supportedLanguages()) {
            langCombo->addItem(pt::languageDisplayName(l, languageFont), QString::fromLatin1(l.code));
        }
        langCombo->setMaxVisibleItems(14);
        langCombo->setCurrentIndex(qMax(0, langCombo->findData(pt::langSetting())));
        connect(langCombo, &QComboBox::currentIndexChanged, this, [this, langCombo] {
            const auto lang = langCombo->currentData().toString();
            settings.setValue("ui/lang", lang);
            settings.sync();
            pt::reloadLocale();
            QTimer::singleShot(0, uiRoot, [this] { rebuildUi(); });
        });

        prefGrid->addWidget(themeLbl, 0, 0);
        prefGrid->addWidget(themeCombo, 1, 0);
        prefGrid->addWidget(langLbl, 2, 0);
        prefGrid->addWidget(langCombo, 3, 0);
        const QString language = pt::resolvedLang();
        if (!pt::localeAvailable(language)) {
            auto *warning = wrapLabel(pt::tr("Переклад «%1» відсутній або пошкоджений. Використовується англійська.",
                                             "The “%1” translation is missing or invalid. Using English.").arg(language));
            startupWarnings.append(warning->text());
            warning->setTextFormat(Qt::PlainText);
            langCombo->setAccessibleDescription(warning->text());
            prefGrid->addWidget(warning, 4, 0);
        }
        sideLayout->addWidget(prefBox);

        sidebarSummary = wrapLabel({}, "mutedText");
        sidebarSummary->setAlignment(Qt::AlignCenter);
        sideLayout->addWidget(sidebarSummary);

        sidebarScroll = new FitScrollArea;
        sidebarScroll->setWidget(sidebar);
        body->addWidget(sidebarScroll);

        // Right content stack
        stack = new QStackedWidget;
        body->addWidget(stack, 1);

        menu->addAction(brandAppIcon(), pt::tr("Відкрити панель", "Open Panel"), this, [this] { present(); });
        menu->addSeparator();

        // Page 0: Overview
        auto *overviewContainer = new QWidget;
        overviewLayout = new QVBoxLayout(overviewContainer);
        overviewLayout->setContentsMargins(24, 20, 24, 20);
        overviewLayout->setSpacing(14);
        auto *overviewScroll = new FitScrollArea;
        overviewScroll->setWidget(overviewContainer);

        auto addNav = [&](const QString &name, const QString &iconName, FitScrollArea *widget) {
            navList->addItem(new QListWidgetItem(QIcon::fromTheme(iconName), name));
            stack->addWidget(widget);
        };

        addNav(pt::tr("Огляд", "Overview"), "go-home", overviewScroll);
        addNav(pt::tr("Екран і OCR", "Screen & OCR"), "video-display",
               buildCategoryPage(
                   pt::tr("Екран і розпізнавання тексту", "Screen Capture & OCR"),
                   pt::tr("Швидке зчитування тексту з будь-якої ділянки екрана та закріплення статичних чи живих фрагментів поверх усіх вікон.",
                          "Extract text from any screen region and pin static or live window crops floating above everything."),
                   {}, captureTools));
        addNav(pt::tr("Робочий стіл", "Desktop"), "user-desktop",
               buildCategoryPage(
                   pt::tr("Інструменти робочого столу", "Desktop Utilities"),
                   pt::tr("Кишеня для перетягування файлів, розумний буфер обміну, Quick Look, пошук у KRunner та розширення Dolphin/Gwenview.",
                          "Universal Drag Shelf, smart clipboard history, Quick Look preview, KRunner content search, and Dolphin/Gwenview hooks."),
                   {}, desktopTools));
        addNav(pt::tr("Контекстне меню", "Context Menu"), "document-properties",
               buildCategoryPage(
                   pt::tr("Контекстне меню Dolphin (ПКМ)", "Dolphin Right-Click Actions"),
                   pt::tr("Інструменти для зображень, відео, книг EPUB, архівів та будь-яких файлів.",
                          "Smart right-click tools for images, video, EPUB books, nested archives, and any file."),
                   pt::tr("Увімкнені модулі автоматично додаються у праву кнопку миші в Dolphin. Вимкнення тумблера миттєво приховує відповідне підменю без видалення інструмента.",
                          "Enabled modules appear in Dolphin’s right-click menu automatically. Turning a switch off hides its submenu immediately."),
                   fileTools));
        addNav(pt::tr("Профілі вікон", "Window Layouts"), "preferences-desktop-virtual",
               buildCategoryPage(
                   pt::tr("Просторові профілі вікон KWin", "Spatial KWin Window Layouts"),
                   pt::tr("Перемикайтеся між готовими робочими розкладками однією комбінацією або зберігайте власні профілі.",
                          "Switch between named desktop workspaces with a shortcut or save custom multi-window layouts."),
                   pt::tr("Якщо потрібні програми ще не запущені, менеджер профілів відкриє їх автоматично та масштабує координати під поточний екран.",
                          "Missing apps launch automatically and coordinates scale cleanly to your active monitor resolution."),
                   layoutTools));

        // The status and retry button remain usable even when the controls are disabled.
        auto *patchContent = new QWidget;
        auto *patchOuter = new QVBoxLayout(patchContent);
        patchOuter->setContentsMargins(24, 20, 24, 20);
        patchStatus = wrapLabel({});
        patchStatus->setTextFormat(Qt::PlainText);
        patchStatus->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        patchStatus->setProperty("focusKey", "patchStatus");
        patchOuter->addWidget(patchStatus);
        patchRetry = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Перевірити ще раз", "Retry status check"));
        patchRetry->setProperty("focusKey", "patchRetry");
        connect(patchRetry, &QPushButton::clicked, this, [this] {
            syncPrimaryGuard();
            startPatchJob();
        });
        patchOuter->addWidget(patchRetry);
        patchControls = new QWidget;
        patchesLayout = new QVBoxLayout(patchControls);
        patchesLayout->setContentsMargins(0, 0, 0, 0);
        patchesLayout->setSpacing(12);
        patchOuter->addWidget(patchControls, 1);
        patchesPage = new FitScrollArea;
        patchesPage->setWidget(patchContent);
        addNav(pt::tr("Патчі й твіки", "Patches & Tweaks"), "configure", patchesPage);

        // Search results page
        auto *searchContent = new QWidget;
        auto *searchOuter = new QVBoxLayout(searchContent);
        searchOuter->setContentsMargins(24, 20, 24, 20);
        searchOuter->setSpacing(12);
        searchHeading = wrapLabel({});
        searchHeading->setTextFormat(Qt::PlainText);
        searchHeading->setProperty("ptTitle", true);
        searchOuter->addWidget(searchHeading);
        searchResults = new QVBoxLayout;
        searchResults->setSpacing(10);
        searchOuter->addLayout(searchResults, 1);
        searchPage = new FitScrollArea;
        searchPage->setWidget(searchContent);
        stack->addWidget(searchPage);

        connect(navList, &QListWidget::currentRowChanged, this, [this](int row) {
            if (row < 0) return;
            lastNonSearchRow = row;
            if (!searchBox->text().isEmpty()) searchBox->clear();
            stack->setCurrentIndex(row);
        });
        const auto activateCategory = [this](QListWidgetItem *item) { selectPage(navList->row(item)); };
        connect(navList, &QListWidget::itemClicked, this, activateCategory);
        connect(navList, &QListWidget::itemActivated, this, activateCategory);
        connect(showNavigation, &QToolButton::toggled, this, [this](bool open) {
            updateNavigation();
            if (open) navList->setFocus();
        });
        connect(searchBox, &QLineEdit::returnPressed, this, [this] {
            if (firstSearchResult) firstSearchResult->click();
        });
        connect(searchBox, &QLineEdit::textChanged, this, [this](const QString &query) {
            if (searchBox->hasFocus()) showNavigation->setChecked(false);
            filterModules(query);
            searchPage->restorePosition({});
        });

        // Bottom status bar
        auto *statusBar = new QFrame;
        statusBar->setObjectName("statusBar");
        auto *sLayout = new AdaptiveRow(20);
        statusBar->setLayout(sLayout);
        sLayout->setContentsMargins(16, 8, 16, 8);
        sLayout->setSpacing(8);
        auto *messageRow = new QHBoxLayout;
        sLayout->addLayout(messageRow, 1);
        statusIcon = new QLabel;
        messageRow->addWidget(statusIcon);
        updateStatusIcon(false);
        statusText = wrapLabel(pt::tr("Ctrl+F — пошук інструментів, патчів і комбінацій клавіш",
                                      "Ctrl+F to find a tool, patch or shortcut"));
        statusText->setTextFormat(Qt::PlainText);
        messageRow->addWidget(statusText, 1);
        patchProgress = new QProgressBar;
        patchProgress->setRange(0, 0);
        patchProgress->setTextVisible(false);
        patchProgress->setMaximumWidth(fontMetrics().height() * 4);
        messageRow->addWidget(patchProgress);
        auto *hideButton = new QPushButton(QIcon::fromTheme("window-minimize"), pt::tr("Згорнути в трей", "Hide to Tray"));
        hideButton->setAccessibleName(hideButton->text());
        hideButton->setToolTip(hideButton->text());
        hideButton->setProperty("focusKey", "hide");
        hideButton->setFlat(true);
        hideButton->setCursor(Qt::PointingHandCursor);
        connect(hideButton, &QPushButton::clicked, this, &QWidget::hide);
        sLayout->addWidget(hideButton, 0, Qt::AlignRight);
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
        renderPatches();
        refreshOverview();
        updateNavigation();
        if (!query.isEmpty()) {
            const QSignalBlocker blocker(searchBox);
            searchBox->setText(query);
            filterModules(query);
            if (selection >= 0) {
                const int anchor = cursor == selection ? selectionEnd : selection;
                searchBox->setSelection(anchor, cursor - anchor);
            } else {
                searchBox->setCursorPosition(cursor);
            }
        }
        if (!startupWarnings.isEmpty()) {
            report(startupWarnings.first(), true);
            if (startupWarnings.size() > 1) {
                const auto all = startupWarnings.join('\n');
                statusText->setToolTip(all.toHtmlEscaped().replace('\n', "<br>"));
                statusText->setAccessibleDescription(all);
            }
            startupWarnings.clear();
        }
        if (!positions.isEmpty()) {
            QTimer::singleShot(0, uiRoot, [this, focused, sidebarPosition, navPosition, positions] {
                restoreFocus(uiRoot, focused);
                sidebarScroll->restorePosition(sidebarPosition);
                navList->verticalScrollBar()->setValue(navPosition);
                for (int i = 0; i < stack->count(); ++i)
                    static_cast<FitScrollArea *>(stack->widget(i))->restorePosition(positions.at(i));
            });
        }
        startPatchJob();
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        if (ready) updateNavigation();
    }

    bool event(QEvent *e) override {
        if (e->type() == QEvent::ApplicationPaletteChange && pt::themeSetting() == QLatin1String("auto")) {
            setStyleSheet(appStyleSheet(qApp->palette()));
        } else if (e->type() == QEvent::ApplicationFontChange && ready) {
            setStyleSheet(appStyleSheet(palette()));
            updateNavigation();
        }
        return QWidget::event(e);
    }

public:
    void syncPrimaryGuard() {
        if (guardQuery.state() != QProcess::NotRunning) {
            guardQueryPending = true;
            return;
        }
        guardTimeout.start(2000);
        guardQuery.start("kreadconfig6", {"--file", "kwinrc", "--group", "Wayland",
                                         "--key", "EnablePrimarySelection", "--default", "true"});
    }

    Panel() {
        setObjectName("mainWindow");
        setProperty("ptRoot", true);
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

        connectPrimaryGuard();
        connectPatchJobs();
        resize(QSize(1020, 740).boundedTo(safeAvailableSize() * 0.92));
        rebuildUi();
        syncPrimaryGuard();
        connect(KGlobalAccel::self(), &KGlobalAccel::globalShortcutChanged, this, [this](QAction *action) {
            for (const auto &entry : std::as_const(entries)) {
                if (entry.action != action || !entry.shortcut) continue;
                if (entry.shortcut->keySequence() != activeShortcut(entry)) {
                    syncShortcut(entry);
                    refreshLaunchers();
                }
                break;
            }
        }, Qt::QueuedConnection);
        new QShortcut(QKeySequence::Find, this, [this] {
            showNavigation->setChecked(false);
            searchBox->setFocus();
            searchBox->selectAll();
        });

        connect(qApp, &QApplication::aboutToQuit, this, [this] {
            background("paste", false);
            background("shelf", false);
            guardWanted = false;
            primaryGuard.terminate();
        });

        languageTimeout.setSingleShot(true);
        connect(&languageTimeout, &QTimer::timeout, &process, &QProcess::kill);
        connect(&process, &QProcess::finished, this, &Panel::finish);
        connect(&process, &QProcess::errorOccurred, this, [this](auto error) {
            if (error == QProcess::FailedToStart) {
                languageTimeout.stop();
                ocrInput.clear();
                if (capturing && reopen) show();
                capturing = false;
                report(pt::tr("Не вдалося запустити ", "Failed to launch ") + process.program(), true);
            }
        });
    }

    ~Panel() override {
        // QProcess destruction can emit finished after sibling members are gone.
        for (auto *worker : {&patchProcess, &guardQuery, &primaryGuard, &process})
            worker->disconnect(this);
    }

    void present(const QString &xdgToken = {}) {
        if (isMinimized()) setWindowState(windowState() & ~Qt::WindowMinimized);
        show();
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
        startPatchJob();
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
            if (idx >= 0 && idx < navList->count()) selectPage(idx);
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
