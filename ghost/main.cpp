#include <QtWidgets>
#include <QtDBus>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>
#include <QUuid>
#include <unistd.h>
#include "../ui_kit.h"

namespace {

QString stateFilePath() {
    QString base = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (base.isEmpty()) {
        base = QDir::tempPath() + QString("/pt-ghost-%1").arg(::getuid());
        QDir().mkpath(base);
        QFile::setPermissions(base, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    return base + QString("/pt-ghost-state.json");
}

QSet<QString> loadGhostedIds() {
    QSet<QString> ids;
    QFile f(stateFilePath());
    if (!f.open(QIODevice::ReadOnly)) return ids;
    const auto doc = QJsonDocument::fromJson(f.readAll());
    for (const auto &v : doc.array()) {
        if (v.isString()) ids.insert(v.toString());
    }
    return ids;
}

void saveGhostedIds(const QSet<QString> &ids) {
    QJsonArray arr;
    for (const auto &id : ids) arr.append(id);
    QSaveFile f(stateFilePath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
        f.commit();
    }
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

QString runKWinScript(const QString &jsBody, int timeoutMs = 2500) {
    auto bus = QDBusConnection::sessionBus();
    const QString token = QUuid::createUuid().toString(QUuid::Id128);
    const QString service = "local.pt.ghost.s" + token;
    const QString path = "/Bridge/" + token;

    KWinBridge bridge;
    if (!bus.registerService(service)) return {};
    if (!bus.registerObject(path, &bridge, QDBusConnection::ExportScriptableSlots)) {
        bus.unregisterService(service);
        return {};
    }

    QString script = QString(R"JS(
(function() {
    let result = "";
    try {
        %1
    } catch (e) {
        result = JSON.stringify({error: String(e)});
    }
    callDBus("%2", "%3", "local.pt.ghost.Bridge", "report", String(result));
})();
)JS").arg(jsBody, service, path);

    QTemporaryFile tmp(QDir::tempPath() + "/pt-ghost-XXXXXX.js");
    tmp.setAutoRemove(true);
    if (!tmp.open()) {
        bus.unregisterObject(path);
        bus.unregisterService(service);
        return {};
    }
    tmp.write(script.toUtf8());
    tmp.flush();

    QEventLoop loop;
    bridge.loop = &loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);

    QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", bus);
    QDBusReply<int> idReply = kwin.call("loadScript", tmp.fileName(), "pt-ghost-" + token);
    if (idReply.isValid() && idReply.value() >= 0) {
        kwin.call("start");
        timer.start(timeoutMs);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        kwin.call("unloadScript", "pt-ghost-" + token);
    }

    bus.unregisterObject(path);
    bus.unregisterService(service);
    return bridge.payload;
}

struct WinInfo {
    QString id;
    QString caption;
    QString cls;
    bool keepAbove = false;
    bool onAllDesktops = false;
    double opacity = 1.0;
    bool active = false;
};

QList<WinInfo> listWindows() {
    const QString js = R"JS(
        const out = [];
        const act = workspace.activeWindow;
        for (const w of workspace.windowList()) {
            if (!w || !w.normalWindow || w.specialWindow) continue;
            out.push({
                id: String(w.internalId),
                caption: String(w.caption || ""),
                cls: String(w.resourceClass || ""),
                keepAbove: Boolean(w.keepAbove),
                onAllDesktops: Boolean(w.onAllDesktops),
                opacity: Number(w.opacity),
                active: Boolean(act && act.internalId === w.internalId)
            });
        }
        result = JSON.stringify(out);
    )JS";
    const QString raw = runKWinScript(js);
    QList<WinInfo> list;
    const auto arr = QJsonDocument::fromJson(raw.toUtf8()).array();
    for (const auto &v : arr) {
        const auto o = v.toObject();
        WinInfo w;
        w.id = o.value("id").toString();
        w.caption = o.value("caption").toString();
        w.cls = o.value("cls").toString();
        w.keepAbove = o.value("keepAbove").toBool();
        w.onAllDesktops = o.value("onAllDesktops").toBool();
        w.opacity = o.value("opacity").toDouble(1.0);
        w.active = o.value("active").toBool();
        list.append(w);
    }
    return list;
}

QJsonObject applyWindowProps(const QString &winId, std::optional<bool> keepAbove,
                             std::optional<double> opacity, std::optional<bool> onAllDesktops) {
    QStringList ops;
    if (keepAbove.has_value()) ops << QString("w.keepAbove = %1;").arg(*keepAbove ? "true" : "false");
    if (opacity.has_value()) ops << QString("w.opacity = %1;").arg(QString::number(*opacity, 'f', 2));
    if (onAllDesktops.has_value()) ops << QString("w.onAllDesktops = %1;").arg(*onAllDesktops ? "true" : "false");

    const QString safeId = QString::fromUtf8(QJsonDocument(QJsonArray{winId}).toJson(QJsonDocument::Compact));
    const QString js = QString(R"JS(
        const targetId = (%1)[0];
        let found = false;
        for (const w of workspace.windowList()) {
            if (String(w.internalId) === targetId) {
                %2
                found = true;
                result = JSON.stringify({
                    ok: true,
                    id: String(w.internalId),
                    caption: String(w.caption || ""),
                    keepAbove: Boolean(w.keepAbove),
                    opacity: Number(w.opacity),
                    onAllDesktops: Boolean(w.onAllDesktops)
                });
                break;
            }
        }
        if (!found) result = JSON.stringify({ok: false});
    )JS").arg(safeId, ops.join('\n'));
    return QJsonDocument::fromJson(runKWinScript(js).toUtf8()).object();
}

int restoreAllWindows() {
    const QString js = R"JS(
        let count = 0;
        for (const w of workspace.windowList()) {
            if (!w || !w.normalWindow || w.specialWindow) continue;
            if (Number(w.opacity) < 0.99 || Boolean(w.keepAbove) || Boolean(w.onAllDesktops)) {
                w.opacity = 1.0;
                w.keepAbove = false;
                w.onAllDesktops = false;
                count++;
            }
        }
        result = JSON.stringify({count: count});
    )JS";
    const auto obj = QJsonDocument::fromJson(runKWinScript(js).toUtf8()).object();
    saveGhostedIds({});
    return obj.value("count").toInt();
}

void cliTogglePin() {
    const QString js = R"JS(
        const w = workspace.activeWindow;
        if (!w || !w.normalWindow) {
            result = JSON.stringify({ok: false});
        } else {
            w.keepAbove = !w.keepAbove;
            result = JSON.stringify({ok: true, caption: String(w.caption || ""), keepAbove: Boolean(w.keepAbove)});
        }
    )JS";
    const auto obj = QJsonDocument::fromJson(runKWinScript(js).toUtf8()).object();
    if (!obj.value("ok").toBool()) {
        notify(pt::tr("Закріплення вікна", "Window Pin"),
               pt::tr("Немає активного звичайного вікна.", "No active normal window."));
        return;
    }
    const bool pinned = obj.value("keepAbove").toBool();
    const QString cap = obj.value("caption").toString();
    notify(pinned ? pt::tr("Закріплено поверх вікон", "Pinned Always-on-Top")
                  : pt::tr("Відкріплено", "Unpinned Window"), cap);
}

void cliToggleGhost(double ghostOpacity) {
    auto ghosted = loadGhostedIds();
    const QString js = QString(R"JS(
        const w = workspace.activeWindow;
        if (!w || !w.normalWindow) {
            result = JSON.stringify({ok: false});
        } else {
            const isGhost = Number(w.opacity) < 0.99;
            if (isGhost) {
                w.opacity = 1.0;
                w.keepAbove = false;
                result = JSON.stringify({ok: true, ghost: false, id: String(w.internalId), caption: String(w.caption || "")});
            } else {
                w.keepAbove = true;
                w.opacity = %1;
                result = JSON.stringify({ok: true, ghost: true, id: String(w.internalId), caption: String(w.caption || "")});
            }
        }
    )JS").arg(QString::number(ghostOpacity, 'f', 2));

    const auto obj = QJsonDocument::fromJson(runKWinScript(js).toUtf8()).object();
    if (!obj.value("ok").toBool()) {
        notify(pt::tr("Режим привида", "Ghost Window"),
               pt::tr("Немає активного звичайного вікна.", "No active normal window."));
        return;
    }
    const QString id = obj.value("id").toString();
    const bool isGhost = obj.value("ghost").toBool();
    if (isGhost) ghosted.insert(id); else ghosted.remove(id);
    saveGhostedIds(ghosted);
    notify(isGhost ? pt::tr("Привид увімкнено (поверх + прозорість)", "Ghost Mode Enabled (Pinned + Translucent)")
                   : pt::tr("Вікно повернуто до звичайного стану", "Window Restored to Normal"),
           obj.value("caption").toString());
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

        auto *header = new QHBoxLayout();
        auto *title = new QLabel(pt::tr("Керування вікнами KWin (Поверх усіх / Прозорість)",
                                        "KWin Window Overlay & Ghost Manager"));
        QFont tf = title->font();
        tf.setPointSize(tf.pointSize() + 3);
        tf.setBold(true);
        title->setFont(tf);

        auto *refreshBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити", "Refresh"));
        auto *restoreBtn = new QPushButton(QIcon::fromTheme("edit-undo"),
                                           pt::tr("Відновити всі вікна", "Restore All Windows"));
        header->addWidget(title, 1);
        header->addWidget(refreshBtn);
        header->addWidget(restoreBtn);
        root->addLayout(header);

        auto *hint = new QLabel(pt::tr(
            "Гарячі клавіші: Meta+Alt+T — закріпити активне вікно поверх усіх · Meta+Alt+G — режим привида (поверх + 55% прозорості).",
            "Shortcuts: Meta+Alt+T — toggle Always-on-Top on active window · Meta+Alt+G — toggle Ghost Mode (Pinned + 55% opacity)."));
        hint->setWordWrap(true);
        root->addWidget(hint);

        table_ = new QTableWidget(0, 5);
        table_->setHorizontalHeaderLabels({
            pt::tr("Вікно", "Window"),
            pt::tr("Програма", "App"),
            pt::tr("Поверх усіх", "Always on Top"),
            pt::tr("Усі стільниці", "All Desktops"),
            pt::tr("Прозорість", "Opacity")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setSelectionMode(QAbstractItemView::SingleSelection);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Fixed);
        table_->setColumnWidth(4, 170);
        root->addWidget(table_, 1);

        status_ = new QLabel();
        root->addWidget(status_);

        connect(refreshBtn, &QPushButton::clicked, this, &GhostWindow::reload);
        connect(restoreBtn, &QPushButton::clicked, this, [this] {
            const int n = restoreAllWindows();
            status_->setText(pt::tr("Відновлено вікон: %1", "Restored %1 window(s).").arg(n));
            reload();
        });

        reload();
    }

private:
    void reload() {
        const auto wins = listWindows();
        table_->setRowCount(0);
        for (const auto &w : wins) {
            const int r = table_->rowCount();
            table_->insertRow(r);
            table_->setRowHeight(r, 34);

            auto *capItem = new QTableWidgetItem(w.caption.isEmpty() ? w.cls : w.caption);
            capItem->setToolTip(w.caption);
            table_->setItem(r, 0, capItem);
            table_->setItem(r, 1, new QTableWidgetItem(w.cls));

            auto *pinCb = new QCheckBox();
            pinCb->setChecked(w.keepAbove);
            auto *pinWrap = new QWidget();
            auto *pinLay = new QHBoxLayout(pinWrap);
            pinLay->setContentsMargins(0, 0, 0, 0);
            pinLay->setAlignment(Qt::AlignCenter);
            pinLay->addWidget(pinCb);
            table_->setCellWidget(r, 2, pinWrap);

            auto *deskCb = new QCheckBox();
            deskCb->setChecked(w.onAllDesktops);
            auto *deskWrap = new QWidget();
            auto *deskLay = new QHBoxLayout(deskWrap);
            deskLay->setContentsMargins(0, 0, 0, 0);
            deskLay->setAlignment(Qt::AlignCenter);
            deskLay->addWidget(deskCb);
            table_->setCellWidget(r, 3, deskWrap);

            auto *opWrap = new QWidget();
            auto *opLay = new QHBoxLayout(opWrap);
            opLay->setContentsMargins(6, 0, 6, 0);
            opLay->setSpacing(6);
            auto *slider = new QSlider(Qt::Horizontal);
            slider->setRange(25, 100);
            slider->setValue(qBound(25, qRound(w.opacity * 100.0), 100));
            auto *pctLbl = new QLabel(QString("%1%").arg(slider->value()));
            pctLbl->setFixedWidth(36);
            pctLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            opLay->addWidget(slider, 1);
            opLay->addWidget(pctLbl);
            table_->setCellWidget(r, 4, opWrap);

            const QString id = w.id;
            connect(pinCb, &QCheckBox::toggled, this, [this, id, pinCb](bool checked) {
                const auto res = applyWindowProps(id, checked, std::nullopt, std::nullopt);
                if (!res.value("ok").toBool()) {
                    pinCb->blockSignals(true);
                    pinCb->setChecked(!checked);
                    pinCb->blockSignals(false);
                    status_->setText(pt::tr("Вікно вже закрито або KWin недоступний.", "Window closed or KWin unavailable."));
                    return;
                }
                status_->setText(checked ? pt::tr("Закріплено поверх вікон.", "Pinned on top.")
                                         : pt::tr("Знято закріплення.", "Unpinned."));
            });
            connect(deskCb, &QCheckBox::toggled, this, [this, id, deskCb](bool checked) {
                const auto res = applyWindowProps(id, std::nullopt, std::nullopt, checked);
                if (!res.value("ok").toBool()) {
                    deskCb->blockSignals(true);
                    deskCb->setChecked(!checked);
                    deskCb->blockSignals(false);
                    status_->setText(pt::tr("Вікно вже закрито або KWin недоступний.", "Window closed or KWin unavailable."));
                    return;
                }
                status_->setText(checked ? pt::tr("Показано на всіх стільницях.", "Shown on all desktops.")
                                         : pt::tr("Лише на поточній стільниці.", "Current desktop only."));
            });
            auto *debounce = new QTimer(slider);
            debounce->setSingleShot(true);
            connect(debounce, &QTimer::timeout, this, [this, id, slider] {
                const int val = slider->value();
                const auto res = applyWindowProps(id, std::nullopt, val / 100.0, std::nullopt);
                if (!res.value("ok").toBool()) {
                    status_->setText(pt::tr("Не вдалося оновити прозорість.", "Failed to update opacity."));
                    return;
                }
                auto ids = loadGhostedIds();
                if (val < 100) ids.insert(id); else ids.remove(id);
                saveGhostedIds(ids);
            });
            connect(slider, &QSlider::valueChanged, this, [pctLbl, debounce](int val) {
                pctLbl->setText(QString("%1%").arg(val));
                debounce->start(60);
            });
        }
        status_->setText(pt::tr("Знайдено вікон: %1", "Found %1 open window(s).").arg(wins.size()));
    }

    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr;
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

    if (args.contains("--pin")) {
        cliTogglePin();
        return 0;
    }
    if (args.contains("--ghost")) {
        cliToggleGhost(opacity);
        return 0;
    }
    if (args.contains("--restore")) {
        const int n = restoreAllWindows();
        notify(pt::tr("Режим привида", "Ghost Window"),
               pt::tr("Відновлено вікон: %1", "Restored %1 window(s).").arg(n));
        return 0;
    }
    if (args.contains("--list")) {
        const auto wins = listWindows();
        QJsonArray arr;
        for (const auto &w : wins) {
            arr.append(QJsonObject{
                {"id", w.id}, {"caption", w.caption}, {"class", w.cls},
                {"keepAbove", w.keepAbove}, {"opacity", w.opacity}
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
