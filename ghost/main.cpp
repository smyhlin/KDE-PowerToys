#include <QtWidgets>
#include <QtDBus>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>
#include <QUuid>
#include <QLockFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <utility>
#include "../ui_kit.h"

namespace {

QString stateFilePath() {
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/pt-ghost-state.json";
}

QString loadState(QJsonObject &state) {
    QFile file(stateFilePath());
    if (!file.exists()) return {};
    if (!file.open(QIODevice::ReadOnly)) return file.errorString();
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (file.error() != QFileDevice::NoError) return file.errorString();
    // Legacy arrays contain IDs only. Never invent original properties for them.
    if (doc.isArray()) return {};
    if (!doc.isObject()) return pt::tr("Пошкоджено стан вікон.", "Invalid window state file.");
    state = doc.object();
    return {};
}

QString saveState(const QJsonObject &state) {
    QSaveFile file(stateFilePath());
    const auto bytes = QJsonDocument(state).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return pt::tr("Не вдалося зберегти стан вікон: %1", "Cannot save window state: %1").arg(file.errorString());
    return {};
}

void notify(const QString &title, const QString &body) {
    QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "window-pin", title, body});
}

class KWinBridge final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "local.pt.ghost.Bridge")
public:
    QString payload;
    QEventLoop *loop = nullptr;

public slots:
    Q_SCRIPTABLE void report(const QString &data) {
        payload = data;
        if (loop) loop->quit();
    }
};

QJsonObject runKWinScript(const QString &jsBody, QString &error) {
    auto bus = QDBusConnection::sessionBus();
    const QString token = QUuid::createUuid().toString(QUuid::Id128);
    const QString service = "local.pt.ghost.s" + token;
    const QString path = "/Bridge/" + token;
    KWinBridge bridge;
    if (!bus.registerService(service) ||
        !bus.registerObject(path, &bridge, QDBusConnection::ExportScriptableSlots)) {
        error = pt::tr("Помилка реєстрації D-Bus: %1", "Cannot register D-Bus bridge: %1").arg(bus.lastError().message());
        bus.unregisterService(service);
        return {};
    }
    const auto cleanup = qScopeGuard([&] {
        bus.unregisterObject(path);
        bus.unregisterService(service);
    });
    const auto script = QString(R"JS(
(function() {
    function props(w) {
        return {
            pin: [Boolean(w.keepAbove), Boolean(w.keepBelow)],
            opacity: Number(w.opacity),
            desktops: w.onAllDesktops ? [] : w.desktops.map(d => String(d.id))
        };
    }
    let result;
    try {
        %1
    } catch (e) {
        result = {error: String(e)};
    }
    callDBus("%2", "%3", "local.pt.ghost.Bridge", "report", JSON.stringify(result));
})();
)JS").arg(jsBody, service, path).toUtf8();

    QTemporaryFile tmp(QDir::tempPath() + "/pt-ghost-XXXXXX.js");
    if (!tmp.open() || tmp.write(script) != script.size() || !tmp.flush()) {
        error = tmp.errorString();
        return {};
    }
    QEventLoop loop;
    bridge.loop = &loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", bus);
    kwin.setTimeout(2500);
    const QString name = "pt-ghost-" + token;
    QDBusReply<int> id = kwin.call("loadScript", tmp.fileName(), name);
    if (!id.isValid() || id.value() < 0) {
        error = pt::tr("KWin не завантажив скрипт: %1", "KWin could not load script: %1").arg(id.error().message());
        return {};
    }
    const auto start = kwin.call("start");
    if (start.type() == QDBusMessage::ErrorMessage) {
        error = pt::tr("KWin не запустив скрипт: %1", "KWin could not start script: %1").arg(start.errorMessage());
    } else if (bridge.payload.isEmpty()) {
        timer.start(2500);
        loop.exec();
    }
    kwin.asyncCall("unloadScript", name);
    const auto result = QJsonDocument::fromJson(bridge.payload.toUtf8()).object();
    if (error.isEmpty()) {
        if (bridge.payload.isEmpty()) error = pt::tr("Час очікування KWin минув.", "KWin script timed out.");
        else if (result.isEmpty()) error = pt::tr("Некоректна відповідь KWin.", "Invalid response from KWin.");
        else if (result.contains("error")) error = pt::tr("Помилка KWin: %1", "KWin error: %1").arg(result.value("error").toString());
    }
    return result;
}

struct WinInfo {
    QString id, caption, cls;
    QJsonObject properties;
    bool active;
    bool pinned() const { return properties.value("pin").toArray().at(0).toBool(); }
    bool sticky() const { return properties.value("desktops").toArray().isEmpty(); }
    double opacity() const { return properties.value("opacity").toDouble(); }
};

QList<WinInfo> listWindows(QString &error, QString *desktop = nullptr) {
    const auto result = runKWinScript(R"JS(
        const windows = [];
        const active = workspace.activeWindow;
        for (const w of workspace.windowList()) {
            if (!w || !w.normalWindow || w.specialWindow) continue;
            windows.push({id: String(w.internalId), caption: String(w.caption || ""),
                cls: String(w.resourceClass || ""), properties: props(w),
                active: Boolean(active && String(active.internalId) === String(w.internalId))});
        }
        result = {windows, desktop: workspace.currentDesktop ? String(workspace.currentDesktop.id) : ""};
    )JS", error);
    if (!error.isEmpty()) return {};
    if (!result.value("windows").isArray()) {
        error = pt::tr("Некоректний список вікон KWin.", "Invalid KWin window list.");
        return {};
    }
    if (desktop) *desktop = result.value("desktop").toString();
    QList<WinInfo> windows;
    for (const auto &v : result.value("windows").toArray()) {
        const auto o = v.toObject();
        windows.append(WinInfo{o.value("id").toString(), o.value("caption").toString(),
                               o.value("cls").toString(), o.value("properties").toObject(), o.value("active").toBool()});
    }
    return windows;
}

struct Outcome {
    QString message;
    QString error;
    QString caption;
};

enum class Change { Pin, Opacity, Desktops, TogglePin, ToggleGhost, Restore };

bool sameValue(const QJsonValue &a, const QJsonValue &b) {
    return a.isDouble() && b.isDouble() ? qAbs(a.toDouble() - b.toDouble()) < 0.00001 : a == b;
}

// A layer owns only properties it changed. Undo ghost before manual edits so
// toggling ghost off returns to the user's exact pre-shortcut configuration.
void undoLayer(const QJsonObject &layer, QJsonObject &target) {
    for (auto it = layer.begin(); it != layer.end(); ++it) {
        const auto record = it.value().toObject();
        const auto current = target.value(it.key());
        if (sameValue(current, record.value("set")) ||
            (record.contains("pending") && sameValue(current, record.value("pending"))))
            target.insert(it.key(), record.value("was"));
    }
}

Outcome changeWindows(Change change, const QString &id = {}, double value = 0) {
    Outcome out;
    QLockFile lock(stateFilePath() + ".lock");
    if (!lock.tryLock()) {
        out.error = pt::tr("Не вдалося заблокувати файл стану вікон.", "Cannot lock window state file.");
        return out;
    }
    QJsonObject state;
    out.error = loadState(state);
    if (!out.error.isEmpty()) return out;
    QString desktop;
    const auto windows = listWindows(out.error, &desktop);
    if (!out.error.isEmpty()) return out;

    const bool restoreAll = change == Change::Restore;
    QJsonObject requests;
    QJsonObject next = state;
    QSet<QString> live;
    bool found = false;
    bool journal = false;
    for (const auto &w : windows) {
        live.insert(w.id);
        if (restoreAll ? !state.contains(w.id) : (id.isEmpty() ? !w.active : w.id != id)) continue;
        found = true;
        out.caption = w.caption;
        auto entry = state.value(w.id).toObject();
        auto target = w.properties;
        const bool ghost = entry.contains("ghost");
        if (restoreAll || (change == Change::ToggleGhost && ghost)) {
            undoLayer(entry.take("ghost").toObject(), target);
            if (restoreAll) undoLayer(entry.take("manual").toObject(), target);
            out.message = pt::tr("Вікно відновлено", "Window restored");
        } else {
            const QString layerName = (change == Change::ToggleGhost || (ghost && change != Change::Desktops))
                                      ? "ghost" : "manual";
            auto layer = entry.value(layerName).toObject();
            auto pending = layer;
            auto set = [&](const QString &key, const QJsonValue &desired) {
                const auto current = w.properties.value(key);
                if (sameValue(current, desired)) return;
                auto record = layer.value(key).toObject();
                if (!sameValue(current, record.value("set")) && !sameValue(current, record.value("pending")))
                    record = {{"was", current}, {"set", current}};
                record["pending"] = desired;
                pending[key] = record;
                record.remove("pending");
                record["set"] = desired;
                if (sameValue(desired, record.value("was"))) layer.remove(key);
                else layer[key] = record;
                target[key] = desired;
            };
            if (change == Change::Pin || change == Change::TogglePin || change == Change::ToggleGhost) {
                const bool pin = change == Change::TogglePin ? !w.pinned() : change == Change::ToggleGhost || value != 0;
                if (pin != w.pinned()) set("pin", QJsonArray{pin, false});
                out.message = pin ? pt::tr("Закріплено поверх вікон", "Pinned Always-on-Top")
                                  : pt::tr("Відкріплено", "Unpinned Window");
            }
            if (change == Change::Opacity || change == Change::ToggleGhost) {
                set("opacity", value);
                out.message = change == Change::ToggleGhost
                    ? pt::tr("Привид увімкнено (поверх + прозорість)", "Ghost Mode Enabled (Pinned + Translucent)")
                    : pt::tr("Непрозорість оновлено.", "Opacity updated.");
            }
            if (change == Change::Desktops) {
                set("desktops", value != 0 ? QJsonArray{} : QJsonArray{desktop});
                out.message = value != 0 ? pt::tr("Показано на всіх стільницях.", "Shown on all desktops.")
                                         : pt::tr("Лише на поточній стільниці.", "Current desktop only.");
            }
            // Journal both possible values before KWin can mutate anything.
            // Even a lost D-Bus reply leaves enough information for Restore.
            if (pending != entry.value(layerName).toObject()) {
                entry[layerName] = pending;
                state[w.id] = entry;
                journal = true;
            }
            if (layer.isEmpty() && layerName == "manual") entry.remove(layerName);
            else entry[layerName] = layer;
        }
        if (entry.isEmpty()) next.remove(w.id);
        else next[w.id] = entry;
        QJsonObject changes;
        for (auto it = target.constBegin(); it != target.constEnd(); ++it) {
            if (!sameValue(it.value(), w.properties.value(it.key())))
                changes[it.key()] = QJsonObject{{"before", w.properties.value(it.key())}, {"after", it.value()}};
        }
        if (!changes.isEmpty()) requests[w.id] = changes;
    }
    if (!restoreAll && !found) {
        out.error = id.isEmpty() ? pt::tr("Немає активного звичайного вікна.", "No active normal window.")
                                 : pt::tr("Вікно вже закрито.", "Window has closed.");
        return out;
    }
    for (auto it = next.begin(); it != next.end();) {
        if (!live.contains(it.key())) it = next.erase(it);
        else ++it;
    }
    if (!requests.isEmpty()) {
        if (journal) out.error = saveState(state);
        if (!out.error.isEmpty()) return out;
        const auto reply = runKWinScript(QString(R"JS(
            const requests = %1;
            function equal(a,b) {
                return typeof a === 'number' ? Math.abs(a-b) < 0.00001 : JSON.stringify(a) === JSON.stringify(b);
            }
            let applied = 0;
            for (const w of workspace.windowList()) {
                if (!w || !w.normalWindow || w.specialWindow) continue;
                const changes = requests[String(w.internalId)];
                if (!changes) continue;
                const current = props(w);
                for (const key of Object.keys(changes)) {
                    if (!equal(current[key], changes[key].before)) throw Error("Window changed: " + key);
                }
                for (const key of Object.keys(changes)) {
                    const val = changes[key].after;
                    if (key === 'pin') {
                        w.keepAbove = val[0];
                        if (Boolean(w.keepBelow) !== val[1]) w.keepBelow = val[1];
                    } else if (key === 'opacity') {
                        w.opacity = val;
                    } else if (key === 'desktops') {
                        const desks = val.map(id => workspace.desktops.find(d => String(d.id) === id));
                        if (desks.some(d => !d)) throw Error("Desktop missing");
                        w.desktops = desks;
                    }
                    if (!equal(props(w)[key], val)) throw Error("KWin rejected: " + key);
                }
                ++applied;
            }
            result = {applied};
        )JS").arg(QString::fromUtf8(QJsonDocument(requests).toJson(QJsonDocument::Compact))), out.error);
        if (!out.error.isEmpty()) return out;
        if (reply.value("applied").toInt(-1) != requests.size()) {
            out.error = pt::tr("Вікно зникло під час зміни.", "A window disappeared during the change.");
            return out;
        }
    }
    if (restoreAll) out.message = pt::tr("Відновлено вікон: %1", "Restored %1 window(s).").arg(requests.size());
    if (next != state) out.error = saveState(next);
    return out;
}

class GhostWindow final : public QWidget {
public:
    GhostWindow() {
        setWindowTitle(pt::tr("Поверх вікон і режим привида", "Always-on-Top & Ghost Windows"));
        setWindowIcon(QIcon::fromTheme("window-pin"));
        resize(780, 480);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(12);

        refreshBtn_ = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити", "Refresh"));
        refreshBtn_->setShortcut(QKeySequence::Refresh);
        refreshBtn_->setToolTip(pt::tr("Оновити список вікон (%1)", "Refresh window list (%1)")
                                   .arg(refreshBtn_->shortcut().toString(QKeySequence::NativeText)));
        restoreBtn_ = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Відновити всі…", "Restore All…"));
        root->addWidget(pt::makeHeader("window-pin", pt::tr("Керування вікнами", "Window Controls"),
            pt::tr("Зміни застосовуються одразу. Оновіть список після використання глобальних скорочень.",
                   "Changes apply immediately. Refresh after using global shortcuts."),
            {refreshBtn_, restoreBtn_}));

        table_ = new QTableWidget(0, 5);
        table_->setHorizontalHeaderLabels({
            pt::tr("Вікно", "Window"),
            pt::tr("Програма", "App"),
            pt::tr("Поверх усіх", "Always on Top"),
            pt::tr("Усі стільниці", "All Desktops"),
            pt::tr("Непрозорість", "Opacity")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setSelectionMode(QAbstractItemView::SingleSelection);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->setTabKeyNavigation(false);
        table_->setShowGrid(false);
        table_->setAlternatingRowColors(true);
        table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        table_->setAccessibleName(pt::tr("Відкриті вікна", "Open windows"));
        table_->horizontalHeader()->setMinimumSectionSize(fontMetrics().horizontalAdvance("MMMMMMM"));
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
        table_->setColumnWidth(1, fontMetrics().horizontalAdvance("MMMMMMMMMM"));
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Fixed);
        table_->setColumnWidth(4, qMax(170, fontMetrics().horizontalAdvance("100%") + 130));
        table_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        root->addWidget(table_, 1);

        status_ = new QLabel();
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        root->addWidget(status_);
        work_.setMaxThreadCount(1);
        connect(refreshBtn_, &QPushButton::clicked, this, [this] { reload(); });
        connect(restoreBtn_, &QPushButton::clicked, this, [this] {
            QMessageBox prompt(QMessageBox::Question, pt::tr("Відновити всі вікна", "Restore All Windows"),
                pt::tr("Скасувати зміни закріплення, непрозорості та стільниць, внесені PowerToys для всіх відкритих вікон?",
                       "Undo pin, opacity and desktop changes made by PowerToys for all open windows?"),
                QMessageBox::Cancel, this);
            auto *restore = prompt.addButton(pt::tr("Відновити всі", "Restore All"), QMessageBox::AcceptRole);
            prompt.setDefaultButton(QMessageBox::Cancel);
            prompt.exec();
            if (prompt.clickedButton() == restore) reload(true);
        });
        reload();
    }

private:
    void reload(bool restore = false) {
        refreshBtn_->setEnabled(false);
        restoreBtn_->setEnabled(false);
        table_->setEnabled(false);
        status_->setText(restore ? pt::tr("Відновлення вікон…", "Restoring windows…")
                                 : pt::tr("Оновлення списку вікон…", "Refreshing windows…"));
        work_.start([this, restore] {
            QString message;
            QString error;
            if (restore) {
                const auto result = changeWindows(Change::Restore);
                message = result.error.isEmpty() ? result.message : result.error;
            }
            auto wins = listWindows(error);
            QMetaObject::invokeMethod(this, [this, wins = std::move(wins), message, error] {
                refreshBtn_->setEnabled(true);
                if (error.isEmpty()) populate(wins);
                table_->setEnabled(error.isEmpty());
                restoreBtn_->setEnabled(error.isEmpty() && !wins.isEmpty());
                QStringList summary;
                if (!changeError_.isEmpty()) summary << std::exchange(changeError_, QString{});
                if (!message.isEmpty()) summary << message;
                if (!error.isEmpty()) summary << error;
                if (summary.isEmpty())
                    summary << pt::tr("Відкритих вікон: %1", "Open windows: %1").arg(wins.size());
                status_->setText(summary.join('\n'));
            }, Qt::QueuedConnection);
        });
    }

    struct Edit {
        Change change;
        QString id;
        double value;
    };

    void apply(Change change, const QString &id, double value) {
        // Keep the last slider position, not a backlog of KWin calls.
        if (!pending_.isEmpty() && pending_.last().id == id && pending_.last().change == change)
            pending_.last().value = value;
        else
            pending_.append(Edit{change, id, value});
        if (!applying_) applyNext();
    }

    void applyNext() {
        applying_ = true;
        refreshBtn_->setEnabled(false);
        restoreBtn_->setEnabled(false);
        status_->setText(pt::tr("Застосування змін…", "Applying changes…"));
        work_.start([this, edit = pending_.takeFirst()] {
            const auto result = changeWindows(edit.change, edit.id, edit.value);
            QMetaObject::invokeMethod(this, [this, result] {
                if (!result.error.isEmpty()) changeError_ = result.error;
                if (!pending_.isEmpty()) return applyNext();
                applying_ = false;
                if (!changeError_.isEmpty()) {
                    closing_ = false;
                    return reload();
                }
                if (closing_) {
                    close();
                    return;
                }
                refreshBtn_->setEnabled(true);
                restoreBtn_->setEnabled(true);
                status_->setText(result.message);
            }, Qt::QueuedConnection);
        });
    }

    void closeEvent(QCloseEvent *event) override {
        if (!applying_) return QWidget::closeEvent(event);
        event->ignore();
        table_->setEnabled(false);
        closing_ = true;
    }

    void populate(const QList<WinInfo> &wins) {
        const auto *current = table_->item(table_->currentRow(), 0);
        const auto selectedId = current ? current->data(Qt::UserRole).toString() : QString{};
        table_->setRowCount(0);
        table_->setRowCount(wins.size());
        int selected = -1;
        for (int r = 0; r < wins.size(); ++r) {
            const auto &w = wins.at(r);
            if (w.id == selectedId) selected = r;
            const auto caption = w.caption.isEmpty() ? w.cls : w.caption;
            auto *capItem = new QTableWidgetItem(caption);
            capItem->setData(Qt::UserRole, w.id);
            capItem->setToolTip(Qt::convertFromPlainText(caption));
            table_->setItem(r, 0, capItem);
            auto *appItem = new QTableWidgetItem(w.cls);
            appItem->setToolTip(Qt::convertFromPlainText(w.cls));
            table_->setItem(r, 1, appItem);

            auto *pinWrap = new QWidget();
            auto *pinCb = new QCheckBox(pinWrap);
            pinCb->setChecked(w.pinned());
            pinCb->setAccessibleName(pt::tr("Поверх усіх: %1", "Always on top: %1").arg(caption));
            pinWrap->setFocusProxy(pinCb);
            auto *pinLay = new QHBoxLayout(pinWrap);
            pinLay->setContentsMargins(0, 0, 0, 0);
            pinLay->setAlignment(Qt::AlignCenter);
            pinLay->addWidget(pinCb);
            table_->setCellWidget(r, 2, pinWrap);

            auto *deskWrap = new QWidget();
            auto *deskCb = new QCheckBox(deskWrap);
            deskCb->setChecked(w.sticky());
            deskCb->setAccessibleName(pt::tr("Усі стільниці: %1", "All desktops: %1").arg(caption));
            deskCb->setToolTip(pt::tr("Зніміть позначку, щоб залишити вікно лише на поточній стільниці.",
                                      "Uncheck to move this window to the current desktop only."));
            deskWrap->setFocusProxy(deskCb);
            auto *deskLay = new QHBoxLayout(deskWrap);
            deskLay->setContentsMargins(0, 0, 0, 0);
            deskLay->setAlignment(Qt::AlignCenter);
            deskLay->addWidget(deskCb);
            table_->setCellWidget(r, 3, deskWrap);

            auto *opWrap = new QWidget();
            auto *opLay = new QHBoxLayout(opWrap);
            opLay->setContentsMargins(6, 0, 6, 0);
            opLay->setSpacing(6);
            auto *slider = new QSlider(Qt::Horizontal, opWrap);
            opWrap->setFocusProxy(slider);
            slider->setRange(25, 100);
            slider->setAccessibleName(pt::tr("Непрозорість у відсотках: %1", "Opacity in percent: %1").arg(caption));
            slider->setValue(qBound(25, qRound(w.opacity() * 100.0), 100));
            auto *pctLbl = new QLabel(QString("%1%").arg(qRound(w.opacity() * 100.0)));
            pctLbl->setMinimumWidth(pctLbl->fontMetrics().horizontalAdvance("100%"));
            pctLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            opLay->addWidget(slider, 1);
            opLay->addWidget(pctLbl);
            table_->setCellWidget(r, 4, opWrap);

            const QString id = w.id;
            connect(pinCb, &QCheckBox::toggled, this, [this, id](bool checked) {
                apply(Change::Pin, id, checked);
            });
            connect(deskCb, &QCheckBox::toggled, this, [this, id](bool checked) {
                apply(Change::Desktops, id, checked);
            });
            connect(slider, &QSlider::valueChanged, this, [this, id, pctLbl](int val) {
                pctLbl->setText(QString("%1%").arg(val));
                apply(Change::Opacity, id, val / 100.0);
            });
        }
        if (selected >= 0) table_->selectRow(selected);
    }

    QList<Edit> pending_;
    bool applying_ = false, closing_ = false;
    QString changeError_;
    QPushButton *refreshBtn_ = nullptr, *restoreBtn_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr;
    QThreadPool work_;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-ghost");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    const QStringList args = app.arguments();
    double opacity = 0.55;
    const int opIdx = args.indexOf("--opacity");
    if (opIdx >= 0 && opIdx + 1 < args.size()) {
        bool ok = false;
        const double raw = args.at(opIdx + 1).toDouble(&ok);
        if (ok) {
            const int pct = (raw > 0.0 && raw <= 1.0) ? qRound(raw * 100.0) : qRound(raw);
            opacity = qBound(25, pct, 100) / 100.0;
        }
    }

    if (args.contains("--pin") || args.contains("--ghost") || args.contains("--restore")) {
        const auto change = args.contains("--pin") ? Change::TogglePin :
                            args.contains("--ghost") ? Change::ToggleGhost : Change::Restore;
        const auto result = changeWindows(change, {}, opacity);
        const auto title = change == Change::TogglePin ? pt::tr("Закріплення вікна", "Window Pin")
                                                       : pt::tr("Режим привида", "Ghost Window");
        if (!result.error.isEmpty()) {
            QTextStream(stderr) << result.error << '\n';
            notify(title, result.error);
            return 1;
        }
        if (change == Change::Restore) notify(title, result.message);
        else notify(result.message, result.caption);
        return 0;
    }
    if (args.contains("--list")) {
        QString error;
        const auto wins = listWindows(error);
        if (!error.isEmpty()) {
            QTextStream(stderr) << error << '\n';
            return 1;
        }
        QJsonArray arr;
        for (const auto &w : wins) {
            arr.append(QJsonObject{
                {"id", w.id}, {"caption", w.caption}, {"class", w.cls},
                {"keepAbove", w.pinned()}, {"opacity", w.opacity()}
            });
        }
        QTextStream(stdout) << QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        return 0;
    }

    GhostWindow w;
    w.show();
    return app.exec();
}

#include "main.moc"
