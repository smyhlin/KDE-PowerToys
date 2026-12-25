#include <QtWidgets>
#include <QtDBus>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "../theme_i18n.h"

namespace {

struct Slot {
    QString app, id, output;
    double x = 0, y = 0, w = 1, h = 1;
    int maxMode = 0;
    bool full = false;
    bool visible = true;
    qint64 pid = 0;
};

struct Preset {
    QString uk, en;
    QList<Slot> slotsList;
};

QHash<QString, QStringList> knownCommands() {
    return {
        {"waterfox", {"waterfox", "--new-window", "about:blank"}},
        {"chrome", {"google-chrome-stable", "--new-window", "about:blank"}},
        {"firefox", {"firefox", "--new-window", "about:blank"}},
        {"telegram", {"telegram-desktop"}},
        {"antigravity", {"antigravity"}},
        {"tern", {"tern"}},
        {"dolphin", {"dolphin", "--new-window"}},
        {"konsole", {"konsole", "--separate"}},
        {"btop", {"konsole", "--separate", "-p", "LocalTabTitleFormat=btop", "-e", "btop"}},
        {"nvtop", {"konsole", "--separate", "-p", "LocalTabTitleFormat=nvtop", "-e", "nvtop"}},
    };
}

QString canonicalApp(QString cls, QString desktop, const QString &monitor) {
    static const QHash<QString, QString> aliases = {
        {"waterfox-default", "waterfox"}, {"waterfox-g", "waterfox"},
        {"google-chrome", "chrome"}, {"google-chrome-stable", "chrome"},
        {"org.telegram.desktop", "telegram"}, {"telegram-desktop", "telegram"},
        {"org.kde.dolphin", "dolphin"}, {"org.kde.konsole", "konsole"},
        {"so.stencil.tern", "tern"},
    };
    const auto cmds = knownCommands();
    QStringList candidates{cls.toLower(), desktop.toLower()};
    for (auto &c : candidates) {
        if (c.endsWith(".desktop.desktop")) c.chop(8);
        c = aliases.value(c, c);
    }
    QString app;
    for (const auto &c : candidates) {
        if (cmds.contains(c)) { app = c; break; }
    }
    if (app.isEmpty()) app = !candidates[0].isEmpty() ? candidates[0] : candidates[1];
    if (app == "konsole" && !monitor.isEmpty()) return monitor;
    return app;
}

QList<Preset> presets() {
    auto mk = [](const QString &a, double x, double y, double w, double h) {
        Slot s; s.app = a; s.x = x; s.y = y; s.w = w; s.h = h; return s;
    };
    return {
        {"Щодня · Waterfox і Telegram", "Everyday · Waterfox & Telegram",
         {mk("waterfox", 0, 0, .7, 1), mk("telegram", .7, 0, .3, 1)}},
        {"Переклад · 4 вікна Waterfox", "Translation · 4 Waterfox Windows",
         {mk("waterfox", 0, 0, .5, .5), mk("waterfox", .5, 0, .5, .5),
          mk("waterfox", 0, .5, .5, .5), mk("waterfox", .5, .5, .5, .5)}},
        {"Розробка · Antigravity, Tern і Dolphin", "Development · Antigravity, Tern & Dolphin",
         {mk("antigravity", 0, 0, .6, 1), mk("tern", .6, 0, .4, .55), mk("dolphin", .6, .55, .4, .45)}},
        {"Моніторинг · термінал, btop і nvtop", "Monitoring · Konsole, btop & nvtop",
         {mk("konsole", 0, 0, .5, 1), mk("btop", .5, 0, .5, .5), mk("nvtop", .5, .5, .5, .5)}},
    };
}

constexpr auto kKwinScript = R"JS(
(function () {
    function reply(data) {
        callDBus(service, '/Layouts', 'local.PowerToys.Layouts', 'done', JSON.stringify(data));
    }
    try {
        const result = [];
        for (const w of workspace.windowList()) {
            if (!w.normalWindow || w.pid === ownPid) continue;
            const id = String(w.internalId);
            if (placements !== null) {
                const p = placements[id];
                if (!p) continue;
                const out = workspace.screens.find(s => s.name === p.output) || workspace.activeScreen;
                const a = workspace.clientArea(KWin.MaximizeArea, out, workspace.currentDesktop);
                const r = p.rect;
                const width = Math.min(a.width, Math.max(1, Math.round(r[2] * a.width)));
                const height = Math.min(a.height, Math.max(1, Math.round(r[3] * a.height)));
                const x = a.x + Math.max(0, Math.min(a.width - width, Math.round(r[0] * a.width)));
                const y = a.y + Math.max(0, Math.min(a.height - height, Math.round(r[1] * a.height)));
                if (w.desktops.length) w.desktops = [workspace.currentDesktop];
                w.minimized = false;
                w.fullScreen = false;
                if (w.tile) w.tile = null;
                w.setMaximize(false, false);
                w.frameGeometry = {x, y, width, height};
                if (p.max) w.setMaximize(!!(p.max & 1), !!(p.max & 2));
                if (p.full) w.fullScreen = true;
                workspace.activeWindow = w;
                result.push(id);
            } else {
                const a = workspace.clientArea(KWin.MaximizeArea, w);
                const g = w.frameGeometry;
                if (!a.width || !a.height || !g.width || !g.height) continue;
                result.push({
                    id, pid: Number(w.pid), cls: String(w.resourceClass), desktop: String(w.desktopFileName),
                    monitor: /\bnvtop\b/i.test(w.caption) ? 'nvtop' : /\bbtop\b/i.test(w.caption) ? 'btop' : '',
                    output: w.output.name, max: Number(w.maximizeMode), full: w.fullScreen,
                    visible: !w.minimized && (!w.desktops.length || w.desktops.indexOf(workspace.currentDesktop) >= 0),
                    rect: [(g.x - a.x) / a.width, (g.y - a.y) / a.height, g.width / a.width, g.height / a.height]
                });
            }
        }
        reply(result);
    } catch (e) { reply(String(e)); }
})();
)JS";

class KWinBridge : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "local.PowerToys.Layouts")
    QDBusConnection bus = QDBusConnection::sessionBus();
    QEventLoop *loop = nullptr;
    QString payload;

public:
    KWinBridge() {
        bus.registerObject("/Layouts", "local.PowerToys.Layouts", this, QDBusConnection::ExportAllSlots);
    }

public slots:
    void done(const QString &data) {
        if (loop) {
            payload = data;
            loop->quit();
        }
    }

public:
    QJsonArray runScript(const QJsonObject *placements, QString *errOut = nullptr) {
        const QString name = "pt-layouts-" + QUuid::createUuid().toString(QUuid::Id128);
        QTemporaryDir tmp(QDir::tempPath() + "/pt-layouts-XXXXXX");
        if (!tmp.isValid()) {
            if (errOut) *errOut = tmp.errorString();
            return {};
        }
        const QString jsPath = tmp.filePath("layout.js");
        const QString placementsJson = placements
            ? QString::fromUtf8(QJsonDocument(*placements).toJson(QJsonDocument::Compact))
            : QStringLiteral("null");
        QFile f(jsPath);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(QString("const service=%1, ownPid=%2, placements=%3;\n")
                    .arg(QString::fromUtf8(QJsonDocument(QJsonArray{bus.baseService()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1))
                    .arg(QCoreApplication::applicationPid())
                    .arg(placementsJson).toUtf8());
        f.write(kKwinScript);
        f.close();

        QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", bus);
        QDBusReply<int> sid = kwin.call("loadScript", jsPath, name);
        if (!sid.isValid() || sid.value() < 0) {
            if (errOut) *errOut = pt::tr("KWin не завантажив сценарій", "KWin failed to load script");
            return {};
        }

        QEventLoop ev;
        loop = &ev;
        payload.clear();
        kwin.asyncCall("start");
        QTimer::singleShot(4000, &ev, &QEventLoop::quit);
        ev.exec();
        loop = nullptr;
        kwin.call("unloadScript", name);

        if (payload.isEmpty()) {
            if (errOut) *errOut = pt::tr("KWin не відповів на запит про вікна", "KWin did not respond");
            return {};
        }
        const auto doc = QJsonDocument::fromJson(payload.toUtf8());
        if (!doc.isArray()) {
            if (errOut) *errOut = payload;
            return {};
        }
        return doc.array();
    }

    QList<Slot> windows(QString *errOut = nullptr) {
        const auto arr = runScript(nullptr, errOut);
        QList<Slot> out;
        for (const auto &v : arr) {
            const auto o = v.toObject();
            const auto r = o["rect"].toArray();
            if (r.size() != 4) continue;
            Slot s;
            s.id = o["id"].toString();
            s.pid = o["pid"].toInteger();
            s.app = canonicalApp(o["cls"].toString(), o["desktop"].toString(), o["monitor"].toString());
            s.output = o["output"].toString();
            s.maxMode = o["max"].toInt();
            s.full = o["full"].toBool();
            s.visible = o["visible"].toBool();
            s.x = r[0].toDouble(); s.y = r[1].toDouble();
            s.w = r[2].toDouble(); s.h = r[3].toDouble();
            out << s;
        }
        std::ranges::stable_sort(out, [](const Slot &a, const Slot &b) { return a.visible > b.visible; });
        return out;
    }

    bool restore(const QList<Slot> &layout, QString *errOut = nullptr) {
        const auto cmds = knownCommands();
        QElapsedTimer timer;
        timer.start();
        QHash<int, qint64> startedPids;
        QSet<QString> failedApps;

        while (true) {
            QString err;
            auto available = windows(&err);
            if (!err.isEmpty()) {
                if (errOut) *errOut = err;
                return false;
            }
            QJsonObject placements;
            QStringList missing;
            bool waiting = false;

            for (int i = 0; i < layout.size(); ++i) {
                const auto &target = layout[i];
                int matchIdx = -1;
                if (startedPids.contains(i)) {
                    for (int j = 0; j < available.size(); ++j)
                        if (available[j].pid == startedPids[i]) { matchIdx = j; break; }
                }
                if (matchIdx < 0 && !target.id.isEmpty()) {
                    for (int j = 0; j < available.size(); ++j)
                        if (available[j].id == target.id && available[j].app == target.app) { matchIdx = j; break; }
                }
                if (matchIdx < 0) {
                    for (int j = 0; j < available.size(); ++j)
                        if (available[j].app == target.app) { matchIdx = j; break; }
                }
                if (matchIdx >= 0) {
                    const auto matched = available.takeAt(matchIdx);
                    QJsonObject p;
                    p["app"] = target.app;
                    p["output"] = target.output;
                    p["max"] = target.maxMode;
                    p["full"] = target.full;
                    p["rect"] = QJsonArray{target.x, target.y, target.w, target.h};
                    placements[matched.id] = p;
                    continue;
                }
                missing << target.app;
                if (!cmds.contains(target.app) || failedApps.contains(target.app)) continue;
                if (!startedPids.contains(i)) {
                    if ((target.app == "btop" || target.app == "nvtop") &&
                        QStandardPaths::findExecutable(target.app).isEmpty()) {
                        failedApps.insert(target.app);
                        continue;
                    }
                    const auto vec = cmds[target.app];
                    qint64 pid = 0;
                    if (!QProcess::startDetached(vec.first(), vec.mid(1), {}, &pid)) {
                        failedApps.insert(target.app);
                        continue;
                    }
                    startedPids.insert(i, pid);
                }
                waiting = true;
            }

            if (!waiting || timer.elapsed() >= 18000) {
                if (!placements.isEmpty()) {
                    runScript(&placements, &err);
                    if (!startedPids.isEmpty()) {
                        QEventLoop pause;
                        QTimer::singleShot(350, &pause, &QEventLoop::quit);
                        pause.exec();
                        runScript(&placements, &err);
                    }
                }
                if (!missing.isEmpty()) {
                    if (errOut) *errOut = pt::tr("Не вдалося розмістити: ", "Could not place: ") + missing.join(", ");
                    return false;
                }
                return true;
            }
            QEventLoop pause;
            QTimer::singleShot(450, &pause, &QEventLoop::quit);
            pause.exec();
        }
    }
};

QString configFilePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/kde-powertoys/layouts.json";
}

QMap<QString, QList<Slot>> loadSaved() {
    QMap<QString, QList<Slot>> map;
    QFile f(configFilePath());
    if (!f.open(QIODevice::ReadOnly)) return map;
    const auto obj = QJsonDocument::fromJson(f.readAll()).object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        QList<Slot> list;
        for (const auto &v : it.value().toArray()) {
            const auto o = v.toObject();
            const auto r = o["rect"].toArray();
            if (r.size() != 4) continue;
            Slot s;
            s.id = o["id"].toString();
            s.app = o["app"].toString();
            s.output = o["output"].toString();
            s.maxMode = o["max"].toInt();
            s.full = o["full"].toBool();
            s.x = r[0].toDouble(); s.y = r[1].toDouble();
            s.w = r[2].toDouble(); s.h = r[3].toDouble();
            list << s;
        }
        map.insert(it.key(), list);
    }
    return map;
}

bool saveAll(const QMap<QString, QList<Slot>> &map) {
    QJsonObject root;
    for (auto it = map.begin(); it != map.end(); ++it) {
        QJsonArray arr;
        for (const auto &s : it.value()) {
            QJsonObject o;
            o["id"] = s.id;
            o["app"] = s.app;
            o["output"] = s.output;
            o["max"] = s.maxMode;
            o["full"] = s.full;
            o["rect"] = QJsonArray{s.x, s.y, s.w, s.h};
            arr.append(o);
        }
        root[it.key()] = arr;
    }
    const QString path = configFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return f.commit();
}

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption presetOpt("preset", "Restore preset 1..4", "num");
    parser.addOption(presetOpt);
    parser.process(app);

    KWinBridge kwin;
    const auto builtIn = presets();
    if (parser.isSet(presetOpt)) {
        const int idx = parser.value(presetOpt).toInt() - 1;
        if (idx < 0 || idx >= builtIn.size()) return 2;
        QString err;
        if (!kwin.restore(builtIn[idx].slotsList, &err)) {
            QTextStream(stderr) << err << "\n";
            return 1;
        }
        return 0;
    }

    auto saved = loadSaved();
    QWidget win;
    win.setWindowTitle(pt::tr("Профілі вікон KWin · KDE PowerToys", "KWin Window Layouts · KDE PowerToys"));
    win.resize(520, 380);
    auto *box = new QVBoxLayout(&win);
    box->setContentsMargins(16, 14, 16, 14);
    box->setSpacing(10);
    auto *lbl = new QLabel(pt::tr(
        "Зберігаються видимі вікна поточної стільниці. При відновленні відомі програми відкриються автоматично.",
        "Saves visible windows on the current desktop. Known apps launch automatically when restoring."));
    lbl->setWordWrap(true);
    box->addWidget(lbl);

    auto *list = new QListWidget;
    box->addWidget(list, 1);

    auto *row = new QHBoxLayout;
    auto *saveBtn = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти поточні…", "Save Current…"));
    auto *restBtn = new QPushButton(QIcon::fromTheme("view-restore"), pt::tr("Відновити", "Restore"));
    auto *delBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
    row->addWidget(saveBtn);
    row->addWidget(restBtn);
    row->addWidget(delBtn);
    box->addLayout(row);

    auto refresh = [&](int sel) {
        list->clear();
        for (int i = 0; i < builtIn.size(); ++i)
            list->addItem(QString("%1. %2").arg(i + 1).arg(pt::tr(builtIn[i].uk, builtIn[i].en)));
        for (const auto &k : saved.keys()) list->addItem(k);
        if (list->count()) list->setCurrentRow(qBound(0, sel, list->count() - 1));
    };

    auto doRestore = [&] {
        const int r = list->currentRow();
        if (r < 0) return;
        win.setEnabled(false);
        QString err;
        const auto target = (r < builtIn.size()) ? builtIn[r].slotsList : saved.value(list->currentItem()->text());
        if (!kwin.restore(target, &err)) QMessageBox::warning(&win, win.windowTitle(), err);
        win.setEnabled(true);
    };

    QObject::connect(list, &QListWidget::currentRowChanged, &win, [&](int r) { delBtn->setEnabled(r >= builtIn.size()); });
    QObject::connect(restBtn, &QPushButton::clicked, &win, doRestore);
    QObject::connect(list, &QListWidget::itemDoubleClicked, &win, [&](QListWidgetItem *) { doRestore(); });
    QObject::connect(saveBtn, &QPushButton::clicked, &win, [&] {
        bool ok = false;
        const auto name = QInputDialog::getText(&win, pt::tr("Зберегти профіль", "Save Layout"),
                                                pt::tr("Назва:", "Name:"), QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        QString err;
        const auto wins = kwin.windows(&err);
        if (!err.isEmpty()) { QMessageBox::warning(&win, win.windowTitle(), err); return; }
        QList<Slot> vis;
        for (const auto &w : wins) if (w.visible && !w.app.isEmpty()) vis << w;
        if (vis.isEmpty()) {
            QMessageBox::warning(&win, win.windowTitle(), pt::tr("Немає видимих вікон", "No visible windows to save"));
            return;
        }
        saved.insert(name, vis);
        saveAll(saved);
        refresh(builtIn.size() + saved.keys().indexOf(name));
    });
    QObject::connect(delBtn, &QPushButton::clicked, &win, [&] {
        if (list->currentRow() < builtIn.size()) return;
        saved.remove(list->currentItem()->text());
        saveAll(saved);
        refresh(0);
    });

    refresh(0);
    win.show();
    return app.exec();
}

#include "main.moc"
