#include <QtWidgets>
#include <QtDBus>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include "../ui_kit.h"

namespace {

struct Slot {
    QString id;          // runtime KWin internalId when queried
    QString app;         // canonical or desktop stem
    QString appName;     // friendly display name
    QString icon;        // icon name
    QString command;     // shell command to launch if missing
    QString matchClass;  // resourceClass / desktopFileName match
    QString output;      // "" = active monitor, else KWin output name
    int desktop = -2;    // -2 = current desktop, -1 = all desktops, >=0 = 0-based virtual desktop index
    double x = 0.0, y = 0.0, w = 0.5, h = 1.0;
    int maxMode = 0;
    bool full = false;
    bool keepAbove = false;
    bool autoLaunch = true;
    bool visible = true;
    qint64 pid = 0;

    QJsonObject toJson() const {
        return {
            {"app", app}, {"appName", appName}, {"icon", icon},
            {"command", command}, {"matchClass", matchClass},
            {"output", output}, {"desktop", desktop},
            {"x", x}, {"y", y}, {"w", w}, {"h", h},
            {"max", maxMode}, {"full", full},
            {"keepAbove", keepAbove}, {"autoLaunch", autoLaunch}
        };
    }

    static Slot fromJson(const QJsonObject &o) {
        Slot s;
        s.app = o.value("app").toString();
        s.appName = o.value("appName").toString(s.app);
        s.icon = o.value("icon").toString("application-x-executable");
        s.command = o.value("command").toString();
        s.matchClass = o.value("matchClass").toString(s.app);
        s.output = o.value("output").toString();
        s.desktop = o.value("desktop").toInt(-2);
        s.x = qBound(0.0, o.value("x").toDouble(0.0), 0.95);
        s.y = qBound(0.0, o.value("y").toDouble(0.0), 0.95);
        s.w = qBound(0.05, o.value("w").toDouble(0.5), 1.0 - s.x);
        s.h = qBound(0.05, o.value("h").toDouble(1.0), 1.0 - s.y);
        s.maxMode = o.value("max").toInt(0);
        s.full = o.value("full").toBool(false);
        s.keepAbove = o.value("keepAbove").toBool(false);
        s.autoLaunch = o.value("autoLaunch").toBool(true);
        return s;
    }
};

struct LayoutProfile {
    QString id;
    QString name;
    bool builtin = false;
    QList<Slot> slotsList;

    QJsonObject toJson() const {
        QJsonArray arr;
        for (const auto &s : slotsList) arr.append(s.toJson());
        return {{"id", id}, {"name", name}, {"builtin", builtin}, {"slots", arr}};
    }

    static LayoutProfile fromJson(const QJsonObject &o) {
        LayoutProfile p;
        p.id = o.value("id").toString();
        p.name = o.value("name").toString();
        p.builtin = o.value("builtin").toBool(false);
        for (const auto &v : o.value("slots").toArray()) {
            if (v.isObject()) p.slotsList.append(Slot::fromJson(v.toObject()));
        }
        return p;
    }
};

struct InstalledApp {
    QString name;
    QString desktopId;
    QString icon;
    QString execCmd;
    QString wmClass;
};

struct KWinEnv {
    QStringList desktopNames;
    QStringList outputs;
    int currentDesktop = 0;
    QList<Slot> windows;
};

QHash<QString, QString> defaultKnownCommands() {
    return {
        {"waterfox", "waterfox --new-window about:blank"},
        {"chrome", "google-chrome-stable --new-window about:blank"},
        {"firefox", "firefox --new-window about:blank"},
        {"telegram", "telegram-desktop"},
        {"antigravity", "antigravity"},
        {"tern", "tern"},
        {"dolphin", "dolphin --new-window"},
        {"konsole", "konsole --separate"},
        {"btop", "konsole --separate -p LocalTabTitleFormat=btop -e btop"},
        {"nvtop", "konsole --separate -p LocalTabTitleFormat=nvtop -e nvtop"},
        {"kate", "kate -n"},
        {"code", "code --new-window"},
        {"obsidian", "obsidian"},
    };
}

QString canonicalApp(QString cls, QString desktop, const QString &monitor) {
    static const QHash<QString, QString> aliases = {
        {"waterfox-default", "waterfox"}, {"waterfox-g", "waterfox"},
        {"google-chrome", "chrome"}, {"google-chrome-stable", "chrome"},
        {"org.telegram.desktop", "telegram"}, {"telegram-desktop", "telegram"},
        {"org.kde.dolphin", "dolphin"}, {"org.kde.konsole", "konsole"},
        {"org.kde.kate", "kate"}, {"so.stencil.tern", "tern"},
    };
    QStringList candidates{cls.toLower(), desktop.toLower()};
    for (auto &c : candidates) {
        if (c.endsWith(".desktop.desktop")) c.chop(8);
        if (c.endsWith(".desktop")) c.chop(8);
        c = aliases.value(c, c);
    }
    const auto cmds = defaultKnownCommands();
    QString app;
    for (const auto &c : candidates) {
        if (cmds.contains(c)) { app = c; break; }
    }
    if (app.isEmpty()) app = !candidates[0].isEmpty() ? candidates[0] : candidates[1];
    if (app == "konsole" && !monitor.isEmpty()) return monitor;
    return app;
}

QList<InstalledApp> scanInstalledApps() {
    static QList<InstalledApp> cached;
    if (!cached.isEmpty()) return cached;

    QStringList dirs = {
        QDir::homePath() + "/.local/share/applications",
        QDir::homePath() + "/.local/share/flatpak/exports/share/applications",
        "/usr/local/share/applications",
        "/usr/share/applications",
        "/var/lib/flatpak/exports/share/applications",
    };
    QSet<QString> seen;
    static const QRegularExpression flatpakWrapRe(QStringLiteral(R"(\s+@@u?\s+%[fFuU]\s+@@)"));
    static const QRegularExpression fieldCodeRe(QStringLiteral(R"(\s+"?%[fFuUdDnNickvm]"?)"));

    for (const QString &dirPath : dirs) {
        QDir d(dirPath);
        if (!d.exists()) continue;
        for (const QFileInfo &fi : d.entryInfoList({"*.desktop"}, QDir::Files)) {
            const QString stem = fi.completeBaseName();
            if (seen.contains(stem)) continue;
            QFile f(fi.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly)) continue;

            bool inEntry = false, noDisplay = false, hidden = false;
            QString type, name, icon, execCmd, wmClass;
            while (!f.atEnd()) {
                const QString line = QString::fromUtf8(f.readLine()).trimmed();
                if (line.startsWith('[')) {
                    inEntry = (line == "[Desktop Entry]");
                    continue;
                }
                if (!inEntry || line.startsWith('#') || !line.contains('=')) continue;
                const int eq = line.indexOf('=');
                const QString k = line.left(eq).trimmed();
                const QString v = line.mid(eq + 1).trimmed();
                if (k == "Type") type = v;
                else if (k == "NoDisplay" && v == "true") noDisplay = true;
                else if (k == "Hidden" && v == "true") hidden = true;
                else if (k == "Name" && name.isEmpty()) name = v;
                else if (k == "Icon" && icon.isEmpty()) icon = v;
                else if (k == "Exec" && execCmd.isEmpty()) execCmd = v;
                else if (k == "StartupWMClass" && wmClass.isEmpty()) wmClass = v;
            }
            if (type != "Application" || noDisplay || hidden || name.isEmpty() || execCmd.isEmpty()) continue;
            execCmd.remove(flatpakWrapRe);
            execCmd.remove(fieldCodeRe);
            execCmd = execCmd.trimmed();
            seen.insert(stem);
            cached.append({name, stem, icon.isEmpty() ? QStringLiteral("application-x-executable") : icon,
                           execCmd, wmClass.isEmpty() ? stem : wmClass});
        }
    }
    std::sort(cached.begin(), cached.end(), [](const InstalledApp &a, const InstalledApp &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return cached;
}

QList<LayoutProfile> defaultPresets() {
    auto mk = [](const QString &app, const QString &name, const QString &icon,
                 const QString &cmd, double x, double y, double w, double h, int desk = -2) {
        Slot s;
        s.app = app; s.appName = name; s.icon = icon;
        s.command = cmd; s.matchClass = app;
        s.x = x; s.y = y; s.w = w; s.h = h; s.desktop = desk;
        return s;
    };
    return {
        {"preset-1", pt::tr("1. Щодня · Waterfox і Telegram", "1. Everyday · Waterfox & Telegram"), true, {
            mk("waterfox", "Waterfox", "waterfox", "waterfox --new-window about:blank", 0.0, 0.0, 0.70, 1.0),
            mk("telegram", "Telegram", "telegram", "telegram-desktop", 0.70, 0.0, 0.30, 1.0),
        }},
        {"preset-2", pt::tr("2. Переклад · 4 вікна Waterfox", "2. Translation · 4 Waterfox Windows"), true, {
            mk("waterfox", "Waterfox 1", "waterfox", "waterfox --new-window about:blank", 0.0, 0.0, 0.50, 0.50),
            mk("waterfox", "Waterfox 2", "waterfox", "waterfox --new-window about:blank", 0.50, 0.0, 0.50, 0.50),
            mk("waterfox", "Waterfox 3", "waterfox", "waterfox --new-window about:blank", 0.0, 0.50, 0.50, 0.50),
            mk("waterfox", "Waterfox 4", "waterfox", "waterfox --new-window about:blank", 0.50, 0.50, 0.50, 0.50),
        }},
        {"preset-3", pt::tr("3. Розробка · Antigravity, Tern і Dolphin", "3. Development · Antigravity, Tern & Dolphin"), true, {
            mk("antigravity", "Antigravity", "applications-development", "antigravity", 0.0, 0.0, 0.60, 1.0),
            mk("tern", "Tern", "utilities-terminal", "tern", 0.60, 0.0, 0.40, 0.55),
            mk("dolphin", "Dolphin", "system-file-manager", "dolphin --new-window", 0.60, 0.55, 0.40, 0.45),
        }},
        {"preset-4", pt::tr("4. Моніторинг · Konsole, btop і nvtop", "4. Monitoring · Konsole, btop & nvtop"), true, {
            mk("konsole", "Konsole", "utilities-terminal", "konsole --separate", 0.0, 0.0, 0.50, 1.0),
            mk("btop", "btop", "utilities-system-monitor", "konsole --separate -p LocalTabTitleFormat=btop -e btop", 0.50, 0.0, 0.50, 0.50),
            mk("nvtop", "nvtop", "utilities-system-monitor", "konsole --separate -p LocalTabTitleFormat=nvtop -e nvtop", 0.50, 0.50, 0.50, 0.50),
        }},
    };
}

QString layoutsStoragePath() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(dir);
    return dir + "/layouts-v2.json";
}

QList<LayoutProfile> loadAllProfiles() {
    QList<LayoutProfile> profiles;
    QFile f(layoutsStoragePath());
    if (f.open(QIODevice::ReadOnly)) {
        const auto arr = QJsonDocument::fromJson(f.readAll()).array();
        for (const auto &v : arr) {
            if (v.isObject()) profiles.append(LayoutProfile::fromJson(v.toObject()));
        }
    }
    if (profiles.isEmpty()) {
        profiles = defaultPresets();
    }
    return profiles;
}

void saveAllProfiles(const QList<LayoutProfile> &profiles) {
    QJsonArray arr;
    for (const auto &p : profiles) arr.append(p.toJson());
    QSaveFile f(layoutsStoragePath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        f.commit();
    }
}

constexpr auto kKwinScript = R"JS(
(function () {
    function reply(data) {
        callDBus(service, '/Layouts', 'local.PowerToys.Layouts', 'done', JSON.stringify(data));
    }
    try {
        const desktops = workspace.desktops || [];
        const desktopNames = [];
        let curDeskIdx = 0;
        for (let i = 0; i < desktops.length; i++) {
            desktopNames.push(String(desktops[i].name || ("Desktop " + (i + 1))));
            if (workspace.currentDesktop && desktops[i].id === workspace.currentDesktop.id) {
                curDeskIdx = i;
            }
        }
        const screens = workspace.screens || [];
        const outputNames = [];
        for (const sc of screens) {
            if (sc && sc.name) outputNames.push(String(sc.name));
        }

        const windows = [];
        for (const w of workspace.windowList()) {
            if (!w || !w.normalWindow || w.specialWindow || w.pid === ownPid) continue;
            const id = String(w.internalId);
            if (placements !== null) {
                const p = placements[id];
                if (!p) continue;
                try {
                    if (w.minimized) w.minimized = false;
                    if (w.fullScreen && !p.full) w.fullScreen = false;
                    if (w.maximizeMode) w.setMaximize(false, false);
                    if (w.tile) w.tile = null;
                    if (typeof p.desktop === 'number') {
                        if (p.desktop === -1) {
                            w.onAllDesktops = true;
                        } else if (p.desktop === -2) {
                            if (workspace.currentDesktop) {
                                w.onAllDesktops = false;
                                w.desktops = [workspace.currentDesktop];
                            }
                        } else if (p.desktop >= 0 && p.desktop < desktops.length) {
                            w.onAllDesktops = false;
                            w.desktops = [desktops[p.desktop]];
                        }
                    }
                    if (typeof p.keepAbove === 'boolean') w.keepAbove = p.keepAbove;
                    let targetScreen = workspace.activeScreen || w.output;
                    if (p.output) {
                        for (const sc of screens) {
                            if (sc && String(sc.name) === p.output) { targetScreen = sc; break; }
                        }
                    }
                    const area = targetScreen
                        ? workspace.clientArea(KWin.MaximizeArea, targetScreen, workspace.currentDesktop)
                        : workspace.clientArea(KWin.MaximizeArea, w);
                    if (area && area.width > 0 && area.height > 0) {
                        w.frameGeometry = {
                            x: Math.round(area.x + p.x * area.width),
                            y: Math.round(area.y + p.y * area.height),
                            width: Math.max(120, Math.round(p.w * area.width)),
                            height: Math.max(90, Math.round(p.h * area.height))
                        };
                    }
                    if (p.max) w.setMaximize(Boolean(p.max & 1), Boolean(p.max & 2));
                    if (p.full) w.fullScreen = true;
                } catch (err) {}
            } else {
                const a = workspace.clientArea(KWin.MaximizeArea, w);
                const g = w.frameGeometry;
                if (!a || !a.width || !a.height || !g || !g.width || !g.height) continue;
                let deskIdx = -1;
                if (!w.onAllDesktops && w.desktops && w.desktops.length > 0) {
                    deskIdx = 0;
                    for (let i = 0; i < desktops.length; i++) {
                        if (desktops[i].id === w.desktops[0].id) { deskIdx = i; break; }
                    }
                }
                windows.push({
                    id, pid: Number(w.pid),
                    cls: String(w.resourceClass || ""),
                    desktopFile: String(w.desktopFileName || ""),
                    caption: String(w.caption || ""),
                    monitor: /\bnvtop\b/i.test(w.caption) ? 'nvtop' : /\bbtop\b/i.test(w.caption) ? 'btop' : '',
                    output: w.output ? String(w.output.name) : '',
                    desktop: deskIdx,
                    keepAbove: Boolean(w.keepAbove),
                    max: Number(w.maximizeMode || 0),
                    full: Boolean(w.fullScreen),
                    visible: !w.minimized && (deskIdx === -1 || deskIdx === curDeskIdx),
                    x: (g.x - a.x) / a.width,
                    y: (g.y - a.y) / a.height,
                    w: g.width / a.width,
                    h: g.height / a.height
                });
            }
        }
        reply({desktops: desktopNames, currentDesktop: curDeskIdx, outputs: outputNames, windows});
    } catch (e) {
        reply({error: String(e)});
    }
})();
)JS";

class KWinBridge : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "local.PowerToys.Layouts")
    QDBusConnection bus = QDBusConnection::sessionBus();
    QEventLoop *loop = nullptr;
    QString payload;
    QString expectedToken;

public:
    KWinBridge() {
        bus.registerObject("/Layouts", "local.PowerToys.Layouts", this, QDBusConnection::ExportScriptableSlots);
    }

public slots:
    Q_SCRIPTABLE void done(const QString &data) {
        if (loop) {
            payload = data;
            loop->quit();
        }
    }

public:
    QJsonObject runScript(const QJsonObject *placements, QString *errOut = nullptr) {
        if (loop) {
            if (errOut) *errOut = "KWin bridge busy";
            return {};
        }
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
        const QString svcLiteral = QString::fromUtf8(
            QJsonDocument(QJsonArray{bus.baseService()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        QFile f(jsPath);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(QString("const service=%1, ownPid=%2, placements=%3;\n")
                    .arg(svcLiteral).arg(QCoreApplication::applicationPid()).arg(placementsJson).toUtf8());
        f.write(kKwinScript);
        f.close();

        QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", bus);
        QDBusReply<int> id = kwin.call("loadScript", jsPath, name);
        if (!id.isValid() || id.value() < 0) {
            if (errOut) *errOut = id.error().message();
            return {};
        }
        payload.clear();
        QEventLoop ev;
        loop = &ev;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &ev, &QEventLoop::quit);
        timer.start(3000);
        kwin.call("start");
        ev.exec(QEventLoop::ExcludeUserInputEvents);
        loop = nullptr;
        kwin.call("unloadScript", name);

        if (payload.isEmpty()) {
            if (errOut) *errOut = "KWin script timeout";
            return {};
        }
        const auto obj = QJsonDocument::fromJson(payload.toUtf8()).object();
        if (obj.contains("error") && errOut) *errOut = obj.value("error").toString();
        return obj;
    }

    KWinEnv queryEnv(QString *errOut = nullptr) {
        KWinEnv env;
        const auto obj = runScript(nullptr, errOut);
        for (const auto &v : obj.value("desktops").toArray()) env.desktopNames << v.toString();
        if (env.desktopNames.isEmpty()) env.desktopNames << "Desktop 1" << "Desktop 2" << "Desktop 3" << "Desktop 4";
        for (const auto &v : obj.value("outputs").toArray()) env.outputs << v.toString();
        env.currentDesktop = obj.value("currentDesktop").toInt(0);

        const auto apps = scanInstalledApps();
        const auto cmds = defaultKnownCommands();
        for (const auto &v : obj.value("windows").toArray()) {
            const auto o = v.toObject();
            Slot s;
            s.id = o.value("id").toString();
            s.pid = qint64(o.value("pid").toDouble());
            const QString cls = o.value("cls").toString();
            const QString df = o.value("desktopFile").toString();
            const QString mon = o.value("monitor").toString();
            s.app = canonicalApp(cls, df, mon);
            s.matchClass = !cls.isEmpty() ? cls : (!df.isEmpty() ? df : s.app);
            s.appName = o.value("caption").toString().left(28);
            s.icon = "application-x-executable";
            s.command = cmds.value(s.app);
            for (const auto &ia : apps) {
                if (ia.desktopId.compare(df, Qt::CaseInsensitive) == 0 ||
                    ia.wmClass.compare(cls, Qt::CaseInsensitive) == 0 ||
                    ia.desktopId.compare(s.app, Qt::CaseInsensitive) == 0) {
                    s.appName = ia.name;
                    s.icon = ia.icon;
                    if (s.command.isEmpty()) s.command = ia.execCmd;
                    break;
                }
            }
            if (s.appName.isEmpty()) s.appName = s.app;
            s.output = o.value("output").toString();
            s.desktop = o.value("desktop").toInt(0);
            s.keepAbove = o.value("keepAbove").toBool(false);
            s.maxMode = o.value("max").toInt(0);
            s.full = o.value("full").toBool(false);
            s.visible = o.value("visible").toBool(true);
            s.x = qBound(0.0, o.value("x").toDouble(), 0.95);
            s.y = qBound(0.0, o.value("y").toDouble(), 0.95);
            s.w = qBound(0.05, o.value("w").toDouble(0.5), 1.0 - s.x);
            s.h = qBound(0.05, o.value("h").toDouble(0.5), 1.0 - s.y);
            env.windows.append(s);
        }
        return env;
    }

    QString restoreProfile(LayoutProfile profile, bool *okOut = nullptr) {
        if (okOut) *okOut = false;
        if (profile.slotsList.isEmpty()) return pt::tr("У профілі немає вікон.", "Layout has no window slots.");
        QString err;
        KWinEnv env = queryEnv(&err);
        if (!err.isEmpty()) return err;

        auto matchWindow = [](const Slot &target, const Slot &win) {
            const QString t1 = target.matchClass.toLower();
            const QString t2 = target.app.toLower();
            const QString w1 = win.app.toLower();
            const QString w2 = win.matchClass.toLower();
            if (!t1.isEmpty()) {
                if ((!w1.isEmpty() && (w1 == t1 || w1.contains(t1) || (w1.size() >= 3 && t1.contains(w1)))) ||
                    (!w2.isEmpty() && (w2 == t1 || w2.contains(t1) || (w2.size() >= 3 && t1.contains(w2)))))
                    return true;
            }
            if (!t2.isEmpty() && ((!w1.isEmpty() && w1 == t2) || (!w2.isEmpty() && w2 == t2))) return true;
            return false;
        };

        QSet<QString> claimedIds;
        QList<int> missingIndices;
        QMap<int, QString> slotToWinId;

        for (int i = 0; i < profile.slotsList.size(); ++i) {
            const auto &slot = profile.slotsList[i];
            int bestIdx = -1;
            for (int w = 0; w < env.windows.size(); ++w) {
                if (claimedIds.contains(env.windows[w].id)) continue;
                if (!matchWindow(slot, env.windows[w])) continue;
                bestIdx = w;
                if (env.windows[w].desktop == slot.desktop || env.windows[w].visible) break;
            }
            if (bestIdx >= 0) {
                claimedIds.insert(env.windows[bestIdx].id);
                slotToWinId[i] = env.windows[bestIdx].id;
            } else {
                missingIndices << i;
            }
        }

        // Launch missing apps
        QHash<int, qint64> launchedPids;
        for (int idx : missingIndices) {
            const auto &slot = profile.slotsList[idx];
            if (!slot.autoLaunch) continue;
            QString cmd = slot.command.trimmed();
            if (cmd.isEmpty()) cmd = defaultKnownCommands().value(slot.app);
            if (cmd.isEmpty()) continue;
            QStringList parts = QProcess::splitCommand(cmd);
            if (parts.isEmpty()) continue;
            const QString prog = parts.takeFirst();
            qint64 pid = 0;
            if (QProcess::startDetached(prog, parts, {}, &pid) && pid > 0) {
                launchedPids[idx] = pid;
            }
        }

        // Wait up to 6s for newly launched windows to appear in KWin
        if (!launchedPids.isEmpty()) {
            const QList<int> launchedIndices = launchedPids.keys();
            QElapsedTimer elapsed;
            elapsed.start();
            while (elapsed.elapsed() < 6000) {
                QThread::msleep(220);
                env = queryEnv();
                int remaining = 0;
                for (int idx : launchedIndices) {
                    if (slotToWinId.contains(idx)) continue;
                    const qint64 wantedPid = launchedPids.value(idx, 0);
                    int found = -1;
                    for (int w = 0; w < env.windows.size(); ++w) {
                        if (claimedIds.contains(env.windows[w].id)) continue;
                        if (wantedPid > 0 && env.windows[w].pid == wantedPid) { found = w; break; }
                    }
                    if (found < 0) {
                        for (int w = 0; w < env.windows.size(); ++w) {
                            if (claimedIds.contains(env.windows[w].id)) continue;
                            if (matchWindow(profile.slotsList[idx], env.windows[w])) { found = w; break; }
                        }
                    }
                    if (found >= 0) {
                        claimedIds.insert(env.windows[found].id);
                        slotToWinId[idx] = env.windows[found].id;
                    } else {
                        ++remaining;
                    }
                }
                if (remaining == 0) break;
            }
        }

        QJsonObject placements;
        for (auto it = slotToWinId.cbegin(); it != slotToWinId.cend(); ++it) {
            const auto &s = profile.slotsList[it.key()];
            QJsonObject p{
                {"x", s.x}, {"y", s.y}, {"w", s.w}, {"h", s.h},
                {"max", s.maxMode}, {"full", s.full}, {"keepAbove", s.keepAbove}
            };
            if (!s.output.isEmpty()) p["output"] = s.output;
            p["desktop"] = s.desktop;
            placements[it.value()] = p;
        }
        if (placements.isEmpty()) {
            return pt::tr("Жодне вікно з профілю не знайдено або не запустилося.",
                          "No matching windows found or launched for this layout.");
        }
        runScript(&placements, &err);
        if (!launchedPids.isEmpty()) {
            QThread::msleep(350);
            runScript(&placements);
        }
        if (err.isEmpty() && okOut) *okOut = true;
        return err.isEmpty()
            ? pt::tr("Застосовано вікон: %1 з %2", "Placed %1 of %2 window(s).")
                  .arg(placements.size()).arg(profile.slotsList.size())
            : err;
    }
};

class AppPickerDialog : public QDialog {
public:
    QString chosenName, chosenAppId, chosenIcon, chosenCommand, chosenClass;

    explicit AppPickerDialog(const QString &curCmd = {}, QWidget *parent = nullptr) : QDialog(parent) {
        setWindowTitle(pt::tr("Вибрати програму або команду", "Choose Application or Command"));
        resize(580, 520);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(10);

        auto *tabs = new QTabWidget;

        // Tab 1: Installed Apps
        auto *appsTab = new QWidget;
        auto *al = new QVBoxLayout(appsTab);
        auto *search = new QLineEdit;
        search->setPlaceholderText(pt::tr("Пошук встановлених програм…", "Search installed applications…"));
        search->setClearButtonEnabled(true);
        auto *list = new QListWidget;
        list->setIconSize({26, 26});
        list->setSpacing(2);
        al->addWidget(search);
        al->addWidget(list, 1);

        const auto apps = scanInstalledApps();
        auto populate = [=](const QString &q) {
            list->clear();
            const QString low = q.trimmed().toLower();
            for (const auto &a : apps) {
                if (!low.isEmpty() && !a.name.toLower().contains(low) &&
                    !a.desktopId.toLower().contains(low) && !a.execCmd.toLower().contains(low))
                    continue;
                auto *it = new QListWidgetItem(QIcon::fromTheme(a.icon, QIcon::fromTheme("application-x-executable")),
                                               a.name + "  —  " + a.execCmd);
                it->setData(Qt::UserRole, a.name);
                it->setData(Qt::UserRole + 1, a.desktopId);
                it->setData(Qt::UserRole + 2, a.icon);
                it->setData(Qt::UserRole + 3, a.execCmd);
                it->setData(Qt::UserRole + 4, a.wmClass);
                list->addItem(it);
            }
        };
        populate({});
        connect(search, &QLineEdit::textChanged, this, populate);

        // Tab 2: Custom Command
        auto *cmdTab = new QWidget;
        auto *cl = new QFormLayout(cmdTab);
        cl->setSpacing(10);
        auto *cName = new QLineEdit;
        cName->setPlaceholderText(pt::tr("Назва (напр. btop або мій скрипт)", "Display name (e.g. btop or Dev Server)"));
        auto *cCmd = new QLineEdit(curCmd);
        cCmd->setPlaceholderText("konsole --separate -e btop");
        auto *cClass = new QLineEdit;
        cClass->setPlaceholderText(pt::tr("Клас вікна KWin (напр. konsole, waterfox, code)", "KWin window class (e.g. konsole, waterfox, code)"));
        cl->addRow(pt::tr("Назва:", "Name:"), cName);
        cl->addRow(pt::tr("Команда запуску:", "Launch command:"), cCmd);
        cl->addRow(pt::tr("Клас вікна:", "Window class:"), cClass);

        tabs->addTab(appsTab, QIcon::fromTheme("applications-other"), pt::tr("Встановлені програми", "Installed Apps"));
        tabs->addTab(cmdTab, QIcon::fromTheme("utilities-terminal"), pt::tr("Власна команда", "Custom Command"));
        root->addWidget(tabs, 1);

        auto *btns = new QHBoxLayout;
        btns->addStretch();
        auto *cancel = new QPushButton(pt::tr("Скасувати", "Cancel"));
        auto *ok = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Вибрати", "Select"));
        ok->setProperty("ptPrimary", true);
        btns->addWidget(cancel);
        btns->addWidget(ok);
        root->addLayout(btns);

        auto commit = [=, this] {
            if (tabs->currentIndex() == 0) {
                auto *it = list->currentItem();
                if (!it) return;
                chosenName = it->data(Qt::UserRole).toString();
                chosenAppId = it->data(Qt::UserRole + 1).toString();
                chosenIcon = it->data(Qt::UserRole + 2).toString();
                chosenCommand = it->data(Qt::UserRole + 3).toString();
                chosenClass = it->data(Qt::UserRole + 4).toString();
            } else {
                chosenCommand = cCmd->text().trimmed();
                if (chosenCommand.isEmpty()) return;
                chosenName = cName->text().trimmed().isEmpty() ? chosenCommand.section(' ', 0, 0) : cName->text().trimmed();
                chosenClass = cClass->text().trimmed().isEmpty() ? chosenCommand.section(' ', 0, 0) : cClass->text().trimmed();
                chosenAppId = chosenClass;
                chosenIcon = "utilities-terminal";
            }
            accept();
        };
        connect(ok, &QPushButton::clicked, this, commit);
        connect(list, &QListWidget::itemDoubleClicked, this, [=] { commit(); });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    }
};

class LayoutCanvas : public QWidget {
    Q_OBJECT
public:
    QList<Slot> *slotsPtr = nullptr;
    int filterDesktop = -99; // -99 = show all, -2 = current, -1 = all-desktops, >=0 = specific desktop
    int selectedIdx = -1;
    bool snapGrid = true;

    LayoutCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumSize(460, 290);
        setMouseTracking(true);
    }

    bool slotVisibleHere(const Slot &s) const {
        if (filterDesktop == -99) return true;
        if (s.desktop == -1) return true;
        if (filterDesktop == 0 && s.desktop == -2) return true;
        return s.desktop == filterDesktop;
    }

signals:
    void selectionChanged(int idx);
    void slotsModified();
    void slotDoubleClicked(int idx);

private:
    enum DragMode { None, Move, Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight, Create };
    DragMode mode_ = None;
    QPointF dragStartNorm_;
    QRectF origRect_;
    QRectF createRect_;

    QRectF monitorRect() const {
        const QRectF avail = rect().adjusted(16, 16, -16, -16);
        const double aspect = 16.0 / 9.0;
        double w = avail.width(), h = w / aspect;
        if (h > avail.height()) { h = avail.height(); w = h * aspect; }
        return QRectF(avail.center().x() - w / 2.0, avail.center().y() - h / 2.0, w, h);
    }

    QRectF slotPixelRect(const Slot &s, const QRectF &mon) const {
        return QRectF(mon.left() + s.x * mon.width(), mon.top() + s.y * mon.height(),
                      s.w * mon.width(), s.h * mon.height());
    }

    double snap(double v) const {
        if (!snapGrid) return qBound(0.0, v, 1.0);
        return qBound(0.0, std::round(v * 20.0) / 20.0, 1.0); // 5% snap
    }

    DragMode hitEdge(const QPointF &pos, const QRectF &r) const {
        const double m = 9.0;
        const bool l = std::abs(pos.x() - r.left()) <= m;
        const bool ri = std::abs(pos.x() - r.right()) <= m;
        const bool t = std::abs(pos.y() - r.top()) <= m;
        const bool b = std::abs(pos.y() - r.bottom()) <= m;
        if (t && l) return TopLeft;
        if (t && ri) return TopRight;
        if (b && l) return BottomLeft;
        if (b && ri) return BottomRight;
        if (l) return Left;
        if (ri) return Right;
        if (t) return Top;
        if (b) return Bottom;
        if (r.contains(pos)) return Move;
        return None;
    }

    QPointF toNorm(const QPointF &pos, const QRectF &mon) const {
        return {qBound(0.0, (pos.x() - mon.left()) / mon.width(), 1.0),
                qBound(0.0, (pos.y() - mon.top()) / mon.height(), 1.0)};
    }

    int hitSlot(const QPointF &pos, const QRectF &mon, DragMode &edgeOut) const {
        edgeOut = None;
        if (!slotsPtr) return -1;
        // Prefer selected slot first so edges are always grabbable
        if (selectedIdx >= 0 && selectedIdx < slotsPtr->size() && slotVisibleHere((*slotsPtr)[selectedIdx])) {
            const auto e = hitEdge(pos, slotPixelRect((*slotsPtr)[selectedIdx], mon));
            if (e != None) { edgeOut = e; return selectedIdx; }
        }
        for (int i = slotsPtr->size() - 1; i >= 0; --i) {
            if (!slotVisibleHere((*slotsPtr)[i])) continue;
            const auto e = hitEdge(pos, slotPixelRect((*slotsPtr)[i], mon));
            if (e != None) { edgeOut = e; return i; }
        }
        return -1;
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QPalette pal = palette();
        const bool dark = pt::isDark(pal);
        const QRectF mon = monitorRect();

        // Monitor bezel
        p.setPen(QPen(dark ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 42), 2));
        p.setBrush(dark ? QColor("#141719") : QColor("#dfe4ea"));
        p.drawRoundedRect(mon.adjusted(-4, -4, 4, 4), 12, 12);

        // Snap grid (10% lines)
        p.setPen(QPen(dark ? QColor(255, 255, 255, 16) : QColor(0, 0, 0, 16), 1, Qt::DashLine));
        for (int i = 1; i < 10; ++i) {
            const double gx = mon.left() + mon.width() * (i / 10.0);
            const double gy = mon.top() + mon.height() * (i / 10.0);
            p.drawLine(QPointF(gx, mon.top()), QPointF(gx, mon.bottom()));
            p.drawLine(QPointF(mon.left(), gy), QPointF(mon.right(), gy));
        }

        static const QList<QColor> paletteColors = {
            QColor("#3daee9"), QColor("#9b59b6"), QColor("#2ecc71"),
            QColor("#f39c12"), QColor("#e74c3c"), QColor("#1abc9c"), QColor("#e67e22")
        };

        if (slotsPtr) {
            for (int i = 0; i < slotsPtr->size(); ++i) {
                const auto &s = (*slotsPtr)[i];
                if (!slotVisibleHere(s)) continue;
                const QRectF r = slotPixelRect(s, mon).adjusted(3, 3, -3, -3);
                const bool sel = (i == selectedIdx);
                const QColor baseCol = paletteColors[i % paletteColors.size()];

                QColor fill = baseCol;
                fill.setAlpha(sel ? (dark ? 88 : 65) : (dark ? 45 : 35));
                p.setBrush(fill);
                p.setPen(QPen(sel ? pal.color(QPalette::Highlight) : baseCol, sel ? 2.5 : 1.5));
                p.drawRoundedRect(r, 8, 8);

                // Title bar inside slot
                QRectF inner = r.adjusted(8, 8, -8, -8);
                const QPixmap ic = QIcon::fromTheme(s.icon, QIcon::fromTheme("application-x-executable")).pixmap(22, 22);
                if (inner.width() > 30 && inner.height() > 26) {
                    p.drawPixmap(int(inner.left()), int(inner.top()), ic);
                    p.setPen(pal.color(QPalette::WindowText));
                    QFont f = font();
                    f.setBold(true);
                    p.setFont(f);
                    p.drawText(QRectF(inner.left() + 28, inner.top(), inner.width() - 28, 22),
                               Qt::AlignVCenter | Qt::AlignLeft,
                               p.fontMetrics().elidedText(s.appName.isEmpty() ? s.app : s.appName, Qt::ElideRight, int(inner.width() - 28)));
                }
                if (inner.height() > 50) {
                    QFont sf = font();
                    sf.setPointSizeF(sf.pointSizeF() - 1.0);
                    p.setFont(sf);
                    p.setPen(dark ? QColor("#b8c2cc") : QColor("#45505b"));
                    const QString deskTag = s.desktop == -1 ? pt::tr("Усі стільниці", "All Desktops")
                                          : s.desktop == -2 ? pt::tr("Поточна", "Current")
                                          : QString("D%1").arg(s.desktop + 1);
                    const QString meta = QString("%1% × %2%  ·  %3")
                                             .arg(qRound(s.w * 100)).arg(qRound(s.h * 100)).arg(deskTag);
                    p.drawText(QRectF(inner.left(), inner.top() + 26, inner.width(), 20),
                               Qt::AlignVCenter | Qt::AlignLeft,
                               p.fontMetrics().elidedText(meta, Qt::ElideRight, int(inner.width())));
                }

                // Draw corner handles on selected slot
                if (sel) {
                    p.setBrush(pal.color(QPalette::Highlight));
                    p.setPen(Qt::NoPen);
                    const double hs = 7.0;
                    for (const QPointF &c : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()}) {
                        p.drawEllipse(c, hs / 2.0, hs / 2.0);
                    }
                }
            }
        }

        if (mode_ == Create && createRect_.width() > 0.02 && createRect_.height() > 0.02) {
            const QRectF pr(mon.left() + createRect_.x() * mon.width(),
                            mon.top() + createRect_.y() * mon.height(),
                            createRect_.width() * mon.width(),
                            createRect_.height() * mon.height());
            QColor c = pal.color(QPalette::Highlight);
            c.setAlpha(60);
            p.setBrush(c);
            p.setPen(QPen(pal.color(QPalette::Highlight), 2, Qt::DashLine));
            p.drawRoundedRect(pr, 8, 8);
        }

        if (!slotsPtr || slotsPtr->isEmpty()) {
            p.setPen(dark ? QColor("#8f99a3") : QColor("#5d6770"));
            p.drawText(mon, Qt::AlignCenter,
                       pt::tr("Намалюйте зону мишею або оберіть шаблон зверху",
                              "Drag anywhere here to draw a window zone, or pick a template above"));
        }
    }

    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton || !slotsPtr) return;
        const QRectF mon = monitorRect();
        DragMode edge = None;
        const int idx = hitSlot(e->position(), mon, edge);
        dragStartNorm_ = toNorm(e->position(), mon);
        if (idx >= 0) {
            selectedIdx = idx;
            mode_ = edge;
            const auto &s = (*slotsPtr)[idx];
            origRect_ = QRectF(s.x, s.y, s.w, s.h);
            emit selectionChanged(selectedIdx);
            update();
        } else if (mon.contains(e->position())) {
            mode_ = Create;
            createRect_ = QRectF(snap(dragStartNorm_.x()), snap(dragStartNorm_.y()), 0, 0);
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override {
        const QRectF mon = monitorRect();
        if (mode_ == None) {
            DragMode edge = None;
            hitSlot(e->position(), mon, edge);
            switch (edge) {
                case Left: case Right: setCursor(Qt::SizeHorCursor); break;
                case Top: case Bottom: setCursor(Qt::SizeVerCursor); break;
                case TopLeft: case BottomRight: setCursor(Qt::SizeFDiagCursor); break;
                case TopRight: case BottomLeft: setCursor(Qt::SizeBDiagCursor); break;
                case Move: setCursor(Qt::OpenHandCursor); break;
                default: setCursor(Qt::CrossCursor); break;
            }
            return;
        }
        const QPointF cur = toNorm(e->position(), mon);
        if (mode_ == Create) {
            const double x1 = snap(dragStartNorm_.x()), y1 = snap(dragStartNorm_.y());
            const double x2 = snap(cur.x()), y2 = snap(cur.y());
            createRect_ = QRectF(QPointF(std::min(x1, x2), std::min(y1, y2)),
                                 QPointF(std::max(x1, x2), std::max(y1, y2)));
            update();
            return;
        }
        if (!slotsPtr || selectedIdx < 0 || selectedIdx >= slotsPtr->size()) return;
        auto &s = (*slotsPtr)[selectedIdx];
        const double dx = cur.x() - dragStartNorm_.x();
        const double dy = cur.y() - dragStartNorm_.y();
        double l = origRect_.left(), t = origRect_.top(), r = origRect_.right(), b = origRect_.bottom();

        if (mode_ == Move) {
            l = snap(qBound(0.0, origRect_.left() + dx, 1.0 - origRect_.width()));
            t = snap(qBound(0.0, origRect_.top() + dy, 1.0 - origRect_.height()));
            r = qMin(1.0, l + origRect_.width());
            b = qMin(1.0, t + origRect_.height());
        } else {
            if (mode_ == Left || mode_ == TopLeft || mode_ == BottomLeft) l = snap(qBound(0.0, origRect_.left() + dx, r - 0.1));
            if (mode_ == Right || mode_ == TopRight || mode_ == BottomRight) r = snap(qBound(l + 0.1, origRect_.right() + dx, 1.0));
            if (mode_ == Top || mode_ == TopLeft || mode_ == TopRight) t = snap(qBound(0.0, origRect_.top() + dy, b - 0.1));
            if (mode_ == Bottom || mode_ == BottomLeft || mode_ == BottomRight) b = snap(qBound(t + 0.1, origRect_.bottom() + dy, 1.0));
        }
        s.x = l; s.y = t; s.w = qMax(0.1, r - l); s.h = qMax(0.1, b - t);
        emit slotsModified();
        update();
    }

    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        if (mode_ == Create && slotsPtr && createRect_.width() >= 0.08 && createRect_.height() >= 0.08) {
            Slot s;
            s.app = "konsole"; s.appName = "Konsole"; s.icon = "utilities-terminal";
            s.command = "konsole --separate"; s.matchClass = "konsole";
            s.desktop = (filterDesktop == -99) ? -2 : filterDesktop;
            s.x = createRect_.x(); s.y = createRect_.y();
            s.w = createRect_.width(); s.h = createRect_.height();
            slotsPtr->append(s);
            selectedIdx = slotsPtr->size() - 1;
            emit selectionChanged(selectedIdx);
            emit slotsModified();
        }
        mode_ = None;
        update();
    }

    void mouseDoubleClickEvent(QMouseEvent *e) override {
        const QRectF mon = monitorRect();
        DragMode edge = None;
        const int idx = hitSlot(e->position(), mon, edge);
        if (idx >= 0) emit slotDoubleClicked(idx);
    }
};

class LayoutStudioWindow : public QWidget {
    Q_OBJECT
    KWinBridge &bridge_;
    QList<LayoutProfile> profiles_;
    KWinEnv env_;
    int currentProfile_ = 0;

    QListWidget *profileList_ = nullptr;
    QTabBar *desktopBar_ = nullptr;
    LayoutCanvas *canvas_ = nullptr;
    QLabel *statusLbl_ = nullptr;

    // Inspector widgets
    QLabel *appIconLbl_ = nullptr;
    QLabel *appTitleLbl_ = nullptr;
    QLineEdit *cmdEdit_ = nullptr;
    QLineEdit *classEdit_ = nullptr;
    QComboBox *deskCombo_ = nullptr;
    QComboBox *monCombo_ = nullptr;
    QSpinBox *xSpin_ = nullptr, *ySpin_ = nullptr, *wSpin_ = nullptr, *hSpin_ = nullptr;
    QCheckBox *maxCb_ = nullptr, *fullCb_ = nullptr, *topCb_ = nullptr, *launchCb_ = nullptr;
    QWidget *inspectorBody_ = nullptr;
    bool syncing_ = false;

    LayoutProfile *curProfile() {
        return (currentProfile_ >= 0 && currentProfile_ < profiles_.size()) ? &profiles_[currentProfile_] : nullptr;
    }

    Slot *curSlot() {
        auto *p = curProfile();
        if (!p || canvas_->selectedIdx < 0 || canvas_->selectedIdx >= p->slotsList.size()) return nullptr;
        return &p->slotsList[canvas_->selectedIdx];
    }

    void persist() { saveAllProfiles(profiles_); }

    void rebuildProfileList(int selectIdx = -1) {
        const int target = selectIdx >= 0 ? selectIdx : currentProfile_;
        profileList_->blockSignals(true);
        profileList_->clear();
        for (const auto &p : profiles_) {
            QSet<int> desks;
            for (const auto &s : p.slotsList) desks.insert(s.desktop);
            const QString sub = pt::tr("%1 вікон · %2 стільн.", "%1 win · %2 desk")
                                    .arg(p.slotsList.size()).arg(qMax(1, desks.size()));
            auto *it = new QListWidgetItem(QIcon::fromTheme("preferences-desktop-virtual"), p.name + "\n" + sub);
            profileList_->addItem(it);
        }
        currentProfile_ = qBound(0, target, profiles_.size() - 1);
        profileList_->setCurrentRow(currentProfile_);
        profileList_->blockSignals(false);
        bindProfileToCanvas();
    }

    void bindProfileToCanvas() {
        auto *p = curProfile();
        canvas_->slotsPtr = p ? &p->slotsList : nullptr;
        canvas_->selectedIdx = (p && !p->slotsList.isEmpty()) ? 0 : -1;
        canvas_->update();
        syncInspector();
    }

    void syncInspector() {
        syncing_ = true;
        auto *s = curSlot();
        inspectorBody_->setEnabled(s != nullptr);
        if (s) {
            appIconLbl_->setPixmap(QIcon::fromTheme(s->icon, QIcon::fromTheme("application-x-executable")).pixmap(28, 28));
            appTitleLbl_->setText(s->appName.isEmpty() ? s->app : s->appName);
            cmdEdit_->setText(s->command);
            classEdit_->setText(s->matchClass);
            int dIdx = deskCombo_->findData(s->desktop);
            if (dIdx < 0) {
                deskCombo_->addItem(QString("Desktop %1").arg(s->desktop + 1), s->desktop);
                dIdx = deskCombo_->count() - 1;
            }
            deskCombo_->setCurrentIndex(dIdx);
            int mIdx = monCombo_->findData(s->output);
            if (mIdx < 0 && !s->output.isEmpty()) {
                monCombo_->addItem(s->output + " (offline)", s->output);
                mIdx = monCombo_->count() - 1;
            }
            monCombo_->setCurrentIndex(mIdx >= 0 ? mIdx : 0);
            xSpin_->setValue(qRound(s->x * 100));
            ySpin_->setValue(qRound(s->y * 100));
            wSpin_->setValue(qRound(s->w * 100));
            hSpin_->setValue(qRound(s->h * 100));
            maxCb_->setChecked(s->maxMode != 0);
            fullCb_->setChecked(s->full);
            topCb_->setChecked(s->keepAbove);
            launchCb_->setChecked(s->autoLaunch);
        } else {
            appTitleLbl_->setText(pt::tr("Вікно не обрано", "No window slot selected"));
            cmdEdit_->clear();
            classEdit_->clear();
        }
        syncing_ = false;
    }

    void pickAppForSelected() {
        auto *s = curSlot();
        if (!s) return;
        AppPickerDialog dlg(s->command, this);
        if (dlg.exec() == QDialog::Accepted) {
            s->appName = dlg.chosenName;
            s->app = dlg.chosenAppId;
            s->icon = dlg.chosenIcon;
            s->command = dlg.chosenCommand;
            s->matchClass = dlg.chosenClass;
            persist();
            syncInspector();
            canvas_->update();
        }
    }

    void applyTemplate(const QList<QRectF> &rects) {
        auto *p = curProfile();
        if (!p) return;
        const int targetDesk = (canvas_->filterDesktop == -99) ? -2 : canvas_->filterDesktop;
        // Preserve existing app choices where possible!
        QList<Slot> existingOnDesk;
        for (const auto &s : p->slotsList) {
            if (s.desktop == targetDesk || canvas_->filterDesktop == -99) existingOnDesk.append(s);
        }
        if (canvas_->filterDesktop == -99) {
            p->slotsList.clear();
        } else {
            p->slotsList.erase(std::remove_if(p->slotsList.begin(), p->slotsList.end(),
                                              [&](const Slot &s) { return s.desktop == targetDesk; }),
                               p->slotsList.end());
        }
        for (int i = 0; i < rects.size(); ++i) {
            Slot s = (i < existingOnDesk.size()) ? existingOnDesk[i] : Slot{};
            if (s.app.isEmpty()) {
                s.app = "konsole"; s.appName = QString("Slot %1").arg(i + 1);
                s.icon = "utilities-terminal"; s.command = "konsole --separate"; s.matchClass = "konsole";
            }
            s.desktop = targetDesk;
            s.x = rects[i].x(); s.y = rects[i].y(); s.w = rects[i].width(); s.h = rects[i].height();
            p->slotsList.append(s);
        }
        persist();
        rebuildProfileList(currentProfile_);
        statusLbl_->setText(pt::tr("Шаблон застосовано (%1 зон).", "Template applied (%1 zones).").arg(rects.size()));
    }

public:
    explicit LayoutStudioWindow(KWinBridge &bridge) : bridge_(bridge) {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Студія профілів вікон KWin · KDE PowerToys", "KWin Window Layout Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("preferences-desktop-virtual"));
        resize(1180, 720);

        env_ = bridge_.queryEnv();
        profiles_ = loadAllProfiles();

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        auto *captureBtn = new QPushButton(QIcon::fromTheme("camera-photo"), pt::tr("Захопити відкриті вікна…", "Capture Live Windows…"));
        auto *applyBtn = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Застосувати профіль", "Apply Layout"));
        applyBtn->setProperty("ptPrimary", true);
        root->addWidget(pt::makeHeader(
            "preferences-desktop-virtual",
            pt::tr("Студія просторових профілів вікон", "Spatial Window Layout Studio"),
            pt::tr("Кілька віртуальних стільниць · візуальне перетягування й масштабування зон · вибір будь-якої встановленої програми",
                   "Multi-virtual-desktop workspaces · visual drag & resize canvas · pick any installed app or custom command"),
            {captureBtn, applyBtn}));

        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        // === LEFT: Profiles ===
        auto *leftCard = pt::makeCard();
        leftCard->setMinimumWidth(230);
        leftCard->setMaximumWidth(290);
        auto *ll = new QVBoxLayout(leftCard);
        ll->setContentsMargins(12, 12, 12, 12);
        ll->setSpacing(8);

        auto *lHead = new QLabel(pt::tr("Збережені профілі", "Saved Layouts"));
        lHead->setProperty("ptSection", true);
        ll->addWidget(lHead);

        profileList_ = new QListWidget;
        profileList_->setIconSize({22, 22});
        profileList_->setSpacing(3);
        profileList_->setTextElideMode(Qt::ElideRight);
        profileList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        ll->addWidget(profileList_, 1);

        auto *pRow1 = new QHBoxLayout;
        auto *newBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Новий", "New"));
        auto *dupBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копія", "Clone"));
        pRow1->addWidget(newBtn);
        pRow1->addWidget(dupBtn);
        ll->addLayout(pRow1);

        auto *pRow2 = new QHBoxLayout;
        auto *renBtn = new QPushButton(QIcon::fromTheme("edit-rename"), pt::tr("Назва", "Rename"));
        auto *delBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
        delBtn->setProperty("ptDanger", true);
        pRow2->addWidget(renBtn);
        pRow2->addWidget(delBtn);
        ll->addLayout(pRow2);

        auto *ioRow = new QHBoxLayout;
        auto *impBtn = new QPushButton(QIcon::fromTheme("document-import"), pt::tr("Імпорт", "Import"));
        auto *expBtn = new QPushButton(QIcon::fromTheme("document-export"), pt::tr("Експорт", "Export"));
        ioRow->addWidget(impBtn);
        ioRow->addWidget(expBtn);
        ll->addLayout(ioRow);
        splitter->addWidget(leftCard);

        // === CENTER: Virtual Desktops + Visual Canvas ===
        auto *centerCard = pt::makeCard();
        auto *cl = new QVBoxLayout(centerCard);
        cl->setContentsMargins(12, 12, 12, 12);
        cl->setSpacing(8);

        auto *deskRow = new QHBoxLayout;
        desktopBar_ = new QTabBar;
        desktopBar_->setExpanding(false);
        desktopBar_->addTab(pt::tr("Усі стільниці", "All Desktops"));
        desktopBar_->setTabData(0, -99);
        for (int i = 0; i < env_.desktopNames.size(); ++i) {
            const int t = desktopBar_->addTab(QString("%1. %2").arg(i + 1).arg(env_.desktopNames[i]));
            desktopBar_->setTabData(t, i);
        }
        auto *snapCb = new QCheckBox(pt::tr("Сітка 5%", "5% Snap"));
        snapCb->setChecked(true);
        deskRow->addWidget(desktopBar_, 1);
        deskRow->addWidget(snapCb);
        cl->addLayout(deskRow);

        // Quick Zone Templates
        auto *tplRow = new QHBoxLayout;
        tplRow->setSpacing(6);
        auto *tplLbl = new QLabel(pt::tr("Шаблони:", "Templates:"));
        tplLbl->setProperty("ptMuted", true);
        tplRow->addWidget(tplLbl);
        auto addTpl = [&](const QString &label, const QList<QRectF> &rects) {
            auto *b = new QPushButton(label);
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, rects] { applyTemplate(rects); });
            tplRow->addWidget(b);
        };
        addTpl("50 / 50", {{0, 0, 0.5, 1}, {0.5, 0, 0.5, 1}});
        addTpl("60 / 40", {{0, 0, 0.6, 1}, {0.6, 0, 0.4, 1}});
        addTpl("70 / 30", {{0, 0, 0.7, 1}, {0.7, 0, 0.3, 1}});
        addTpl("3 Cols", {{0, 0, 0.33, 1}, {0.33, 0, 0.34, 1}, {0.67, 0, 0.33, 1}});
        addTpl("2×2", {{0, 0, 0.5, 0.5}, {0.5, 0, 0.5, 0.5}, {0, 0.5, 0.5, 0.5}, {0.5, 0.5, 0.5, 0.5}});
        addTpl("Main+2", {{0, 0, 0.6, 1}, {0.6, 0, 0.4, 0.5}, {0.6, 0.5, 0.4, 0.5}});
        tplRow->addStretch();
        cl->addLayout(tplRow);

        canvas_ = new LayoutCanvas;
        cl->addWidget(canvas_, 1);

        auto *canvasHint = new QLabel(pt::tr(
            "Перетягуйте центр для переміщення, краї/кути — для розміру, порожнє місце — щоб намалювати нове вікно. Подвійний клік — вибір програми.",
            "Drag center to move, edges/corners to resize, empty space to draw a new slot. Double-click any slot to choose an app."));
        canvasHint->setProperty("ptMuted", true);
        canvasHint->setWordWrap(true);
        cl->addWidget(canvasHint);
        splitter->addWidget(centerCard);

        // === RIGHT: Slot Inspector ===
        auto *rightCard = pt::makeCard();
        rightCard->setMinimumWidth(290);
        rightCard->setMaximumWidth(350);
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(12, 12, 12, 12);
        rl->setSpacing(10);

        auto *slotTop = new QHBoxLayout;
        auto *rHead = new QLabel(pt::tr("Властивості вікна", "Window Slot Inspector"));
        rHead->setProperty("ptSection", true);
        auto *addSlotBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Додати", "Add"));
        addSlotBtn->setProperty("ptChip", true);
        slotTop->addWidget(rHead, 1);
        slotTop->addWidget(addSlotBtn);
        rl->addLayout(slotTop);

        inspectorBody_ = new QWidget;
        auto *il = new QVBoxLayout(inspectorBody_);
        il->setContentsMargins(0, 0, 0, 0);
        il->setSpacing(10);

        // App card
        auto *appBox = pt::makeCard(nullptr, true);
        auto *appRow = new QHBoxLayout(appBox);
        appRow->setContentsMargins(10, 8, 10, 8);
        appIconLbl_ = new QLabel;
        appIconLbl_->setFixedSize(32, 32);
        appTitleLbl_ = new QLabel;
        QFont af = appTitleLbl_->font(); af.setBold(true); appTitleLbl_->setFont(af);
        auto *pickAppBtn = new QPushButton(QIcon::fromTheme("applications-other"), pt::tr("Програма…", "App…"));
        appRow->addWidget(appIconLbl_);
        appRow->addWidget(appTitleLbl_, 1);
        appRow->addWidget(pickAppBtn);
        il->addWidget(appBox);

        auto *form = new QFormLayout;
        form->setSpacing(7);
        cmdEdit_ = new QLineEdit;
        classEdit_ = new QLineEdit;
        deskCombo_ = new QComboBox;
        deskCombo_->addItem(pt::tr("Поточна стільниця", "Current Desktop"), -2);
        deskCombo_->addItem(pt::tr("На всіх стільницях", "All Desktops (Sticky)"), -1);
        for (int i = 0; i < env_.desktopNames.size(); ++i) {
            deskCombo_->addItem(QString("%1. %2").arg(i + 1).arg(env_.desktopNames[i]), i);
        }
        monCombo_ = new QComboBox;
        monCombo_->addItem(pt::tr("Активний монітор", "Active Monitor"), "");
        for (const auto &out : env_.outputs) monCombo_->addItem(out, out);

        form->addRow(pt::tr("Команда:", "Command:"), cmdEdit_);
        form->addRow(pt::tr("Клас вікна:", "WM Class:"), classEdit_);
        form->addRow(pt::tr("Стільниця:", "Desktop:"), deskCombo_);
        form->addRow(pt::tr("Монітор:", "Monitor:"), monCombo_);
        il->addLayout(form);

        // Geometry spins
        auto *geomGrid = new QGridLayout;
        geomGrid->setSpacing(6);
        auto mkSpin = [](int lo, int hi) { auto *s = new QSpinBox; s->setRange(lo, hi); s->setSuffix("%"); return s; };
        xSpin_ = mkSpin(0, 95); ySpin_ = mkSpin(0, 95); wSpin_ = mkSpin(5, 100); hSpin_ = mkSpin(5, 100);
        geomGrid->addWidget(new QLabel("X:"), 0, 0); geomGrid->addWidget(xSpin_, 0, 1);
        geomGrid->addWidget(new QLabel("Y:"), 0, 2); geomGrid->addWidget(ySpin_, 0, 3);
        geomGrid->addWidget(new QLabel("W:"), 1, 0); geomGrid->addWidget(wSpin_, 1, 1);
        geomGrid->addWidget(new QLabel("H:"), 1, 2); geomGrid->addWidget(hSpin_, 1, 3);
        il->addLayout(geomGrid);

        // Quick snap chips
        auto *snapRow = new QHBoxLayout;
        snapRow->setSpacing(4);
        auto addSnap = [&](const QString &lbl, double x, double y, double w, double h) {
            auto *b = new QPushButton(lbl);
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, x, y, w, h] {
                if (auto *s = curSlot()) {
                    s->x = x; s->y = y; s->w = w; s->h = h;
                    persist(); syncInspector(); canvas_->update();
                }
            });
            snapRow->addWidget(b);
        };
        addSnap("◧", 0, 0, 0.5, 1);
        addSnap("◨", 0.5, 0, 0.5, 1);
        addSnap("⬒", 0, 0, 1, 0.5);
        addSnap("⬓", 0, 0.5, 1, 0.5);
        addSnap("▢", 0.15, 0.1, 0.7, 0.8);
        addSnap("▣", 0, 0, 1, 1);
        il->addLayout(snapRow);

        maxCb_ = new QCheckBox(pt::tr("Розгорнуте (Maximized)", "Maximized"));
        fullCb_ = new QCheckBox(pt::tr("Повноекранне (Fullscreen)", "Fullscreen"));
        topCb_ = new QCheckBox(pt::tr("Поверх усіх вікон", "Always on Top"));
        launchCb_ = new QCheckBox(pt::tr("Запускати автоматично, якщо не відкрито", "Auto-launch if not running"));
        il->addWidget(maxCb_);
        il->addWidget(fullCb_);
        il->addWidget(topCb_);
        il->addWidget(launchCb_);
        il->addStretch();

        auto *slotBtns = new QHBoxLayout;
        auto *dupSlotBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Дублювати", "Duplicate"));
        auto *rmSlotBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Remove"));
        rmSlotBtn->setProperty("ptDanger", true);
        slotBtns->addWidget(dupSlotBtn);
        slotBtns->addWidget(rmSlotBtn);
        il->addLayout(slotBtns);

        rl->addWidget(inspectorBody_, 1);
        splitter->addWidget(rightCard);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        splitter->setStretchFactor(2, 0);
        root->addWidget(splitter, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · стільниць KWin: %1 · моніторів: %2",
                                       "Ready · KWin virtual desktops: %1 · monitors: %2")
                                    .arg(env_.desktopNames.size()).arg(qMax(1, env_.outputs.size())));
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        // Connections
        connect(profileList_, &QListWidget::currentRowChanged, this, [this](int r) {
            if (r >= 0 && r < profiles_.size()) { currentProfile_ = r; bindProfileToCanvas(); }
        });
        connect(desktopBar_, &QTabBar::currentChanged, this, [this](int idx) {
            canvas_->filterDesktop = desktopBar_->tabData(idx).toInt();
            if (auto *p = curProfile()) {
                if (canvas_->selectedIdx >= 0 && canvas_->selectedIdx < p->slotsList.size() &&
                    !canvas_->slotVisibleHere(p->slotsList[canvas_->selectedIdx])) {
                    canvas_->selectedIdx = -1;
                    for (int i = 0; i < p->slotsList.size(); ++i) {
                        if (canvas_->slotVisibleHere(p->slotsList[i])) { canvas_->selectedIdx = i; break; }
                    }
                }
            }
            canvas_->update();
            syncInspector();
        });
        connect(snapCb, &QCheckBox::toggled, this, [this](bool on) { canvas_->snapGrid = on; });
        connect(canvas_, &LayoutCanvas::selectionChanged, this, [this] { syncInspector(); });
        connect(canvas_, &LayoutCanvas::slotsModified, this, [this] { persist(); syncInspector(); });
        connect(canvas_, &LayoutCanvas::slotDoubleClicked, this, [this] { pickAppForSelected(); });
        connect(pickAppBtn, &QPushButton::clicked, this, [this] { pickAppForSelected(); });

        auto pushEdits = [this] {
            if (syncing_) return;
            auto *s = curSlot();
            if (!s) return;
            s->command = cmdEdit_->text().trimmed();
            s->matchClass = classEdit_->text().trimmed();
            s->desktop = deskCombo_->currentData().toInt();
            s->output = monCombo_->currentData().toString();
            s->x = qBound(0.0, xSpin_->value() / 100.0, 0.95);
            s->y = qBound(0.0, ySpin_->value() / 100.0, 0.95);
            s->w = qBound(0.05, wSpin_->value() / 100.0, 1.0 - s->x);
            s->h = qBound(0.05, hSpin_->value() / 100.0, 1.0 - s->y);
            s->maxMode = maxCb_->isChecked() ? 3 : 0;
            s->full = fullCb_->isChecked();
            s->keepAbove = topCb_->isChecked();
            s->autoLaunch = launchCb_->isChecked();
            persist();
            canvas_->update();
        };
        connect(cmdEdit_, &QLineEdit::textEdited, this, pushEdits);
        connect(classEdit_, &QLineEdit::textEdited, this, pushEdits);
        connect(deskCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, pushEdits);
        connect(monCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, pushEdits);
        connect(xSpin_, qOverload<int>(&QSpinBox::valueChanged), this, pushEdits);
        connect(ySpin_, qOverload<int>(&QSpinBox::valueChanged), this, pushEdits);
        connect(wSpin_, qOverload<int>(&QSpinBox::valueChanged), this, pushEdits);
        connect(hSpin_, qOverload<int>(&QSpinBox::valueChanged), this, pushEdits);
        connect(maxCb_, &QCheckBox::toggled, this, pushEdits);
        connect(fullCb_, &QCheckBox::toggled, this, pushEdits);
        connect(topCb_, &QCheckBox::toggled, this, pushEdits);
        connect(launchCb_, &QCheckBox::toggled, this, pushEdits);

        connect(addSlotBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            AppPickerDialog dlg({}, this);
            if (dlg.exec() != QDialog::Accepted) return;
            Slot s;
            s.appName = dlg.chosenName; s.app = dlg.chosenAppId; s.icon = dlg.chosenIcon;
            s.command = dlg.chosenCommand; s.matchClass = dlg.chosenClass;
            s.desktop = (canvas_->filterDesktop == -99) ? -2 : canvas_->filterDesktop;
            s.x = 0.05 * (p->slotsList.size() % 5); s.y = 0.05 * (p->slotsList.size() % 4);
            s.w = 0.5; s.h = 0.8;
            p->slotsList.append(s);
            persist();
            rebuildProfileList(currentProfile_);
            canvas_->selectedIdx = p->slotsList.size() - 1;
            canvas_->update();
            syncInspector();
        });
        connect(dupSlotBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            auto *s = curSlot();
            if (!p || !s) return;
            Slot copy = *s;
            copy.x = qBound(0.0, copy.x + 0.05, qMax(0.0, 1.0 - copy.w));
            copy.y = qBound(0.0, copy.y + 0.05, qMax(0.0, 1.0 - copy.h));
            p->slotsList.append(copy);
            persist();
            rebuildProfileList(currentProfile_);
            canvas_->selectedIdx = p->slotsList.size() - 1;
            canvas_->update();
            syncInspector();
        });
        connect(rmSlotBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p || canvas_->selectedIdx < 0 || canvas_->selectedIdx >= p->slotsList.size()) return;
            p->slotsList.removeAt(canvas_->selectedIdx);
            persist();
            rebuildProfileList(currentProfile_);
        });

        connect(newBtn, &QPushButton::clicked, this, [this] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, pt::tr("Новий профіль", "New Layout"),
                                                       pt::tr("Назва профілю:", "Layout name:"), QLineEdit::Normal, {}, &ok).trimmed();
            if (!ok || name.isEmpty()) return;
            profiles_.append({"user-" + QUuid::createUuid().toString(QUuid::Id128).left(8), name, false, {}});
            persist();
            rebuildProfileList(profiles_.size() - 1);
        });
        connect(dupBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            LayoutProfile c = *p;
            c.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
            c.name += " (Copy)";
            c.builtin = false;
            profiles_.append(c);
            persist();
            rebuildProfileList(profiles_.size() - 1);
        });
        connect(renBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            bool ok = false;
            const QString name = QInputDialog::getText(this, pt::tr("Перейменувати профіль", "Rename Layout"),
                                                       pt::tr("Нова назва:", "New name:"), QLineEdit::Normal, p->name, &ok).trimmed();
            if (!ok || name.isEmpty()) return;
            p->name = name;
            persist();
            rebuildProfileList(currentProfile_);
        });
        connect(delBtn, &QPushButton::clicked, this, [this] {
            if (profiles_.size() <= 1) return;
            profiles_.removeAt(currentProfile_);
            persist();
            rebuildProfileList(qMax(0, currentProfile_ - 1));
        });
        connect(captureBtn, &QPushButton::clicked, this, [this] {
            QDialog dlg(this);
            dlg.setWindowTitle(pt::tr("Захопити відкриті вікна", "Capture Open Windows"));
            auto *dl = new QVBoxLayout(&dlg);
            auto *nameEd = new QLineEdit(pt::tr("Мій простір", "My Workspace"));
            auto *allDeskCb = new QCheckBox(pt::tr("Захопити вікна з УСІХ віртуальних стільниць", "Capture windows from ALL virtual desktops"));
            allDeskCb->setChecked(true);
            dl->addWidget(new QLabel(pt::tr("Назва нового профілю:", "New layout name:")));
            dl->addWidget(nameEd);
            dl->addWidget(allDeskCb);
            auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            dl->addWidget(bb);
            if (dlg.exec() != QDialog::Accepted) return;

            QString err;
            const KWinEnv live = bridge_.queryEnv(&err);
            if (!err.isEmpty()) { statusLbl_->setText(err); return; }
            LayoutProfile np;
            np.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
            np.name = nameEd->text().trimmed().isEmpty() ? "Workspace" : nameEd->text().trimmed();
            for (const auto &w : live.windows) {
                if (allDeskCb->isChecked() || w.visible) np.slotsList.append(w);
            }
            if (np.slotsList.isEmpty()) {
                statusLbl_->setText(pt::tr("Не знайдено відкритих вікон.", "No open windows found."));
                return;
            }
            profiles_.append(np);
            persist();
            rebuildProfileList(profiles_.size() - 1);
            statusLbl_->setText(pt::tr("Захоплено вікон: %1", "Captured %1 window(s).").arg(np.slotsList.size()));
        });
        connect(applyBtn, &QPushButton::clicked, this, [this, applyBtn] {
            if (auto *p = curProfile()) {
                const LayoutProfile snapshot = *p;
                applyBtn->setEnabled(false);
                const QString res = bridge_.restoreProfile(snapshot);
                applyBtn->setEnabled(true);
                statusLbl_->setText(res);
            }
        });
        connect(expBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Експортувати профіль", "Export Layout"),
                                                             p->id + ".json", "JSON (*.json)");
            if (dst.isEmpty()) return;
            QFile f(dst);
            if (f.open(QIODevice::WriteOnly)) {
                f.write(QJsonDocument(p->toJson()).toJson(QJsonDocument::Indented));
                statusLbl_->setText(pt::tr("Експортовано: ", "Exported: ") + dst);
            }
        });
        connect(impBtn, &QPushButton::clicked, this, [this] {
            const QString src = QFileDialog::getOpenFileName(this, pt::tr("Імпортувати профіль", "Import Layout"), {}, "JSON (*.json)");
            if (src.isEmpty()) return;
            QFile f(src);
            if (!f.open(QIODevice::ReadOnly)) return;
            const auto obj = QJsonDocument::fromJson(f.readAll()).object();
            if (obj.isEmpty()) return;
            LayoutProfile p = LayoutProfile::fromJson(obj);
            p.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
            p.builtin = false;
            profiles_.append(p);
            persist();
            rebuildProfileList(profiles_.size() - 1);
            statusLbl_->setText(pt::tr("Імпортовано: ", "Imported: ") + p.name);
        });

        rebuildProfileList(0);
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-layouts");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    KWinBridge bridge;
    const QStringList args = app.arguments();
    const int pIdx = args.indexOf("--preset");
    if (pIdx >= 0 && pIdx + 1 < args.size()) {
        const int num = args[pIdx + 1].toInt();
        const auto profiles = loadAllProfiles();
        if (num >= 1 && num <= profiles.size()) {
            bool ok = false;
            const QString msg = bridge.restoreProfile(profiles[num - 1], &ok);
            if (!ok) QTextStream(stderr) << msg << '\n';
            return ok ? 0 : 1;
        }
        return 1;
    }
    const int rIdx = args.indexOf("--restore");
    if (rIdx >= 0 && rIdx + 1 < args.size()) {
        const QString wanted = args[rIdx + 1];
        for (const auto &p : loadAllProfiles()) {
            if (p.id == wanted || p.name == wanted) {
                bool ok = false;
                const QString msg = bridge.restoreProfile(p, &ok);
                if (!ok) QTextStream(stderr) << msg << '\n';
                return ok ? 0 : 1;
            }
        }
        return 1;
    }

    LayoutStudioWindow win(bridge);
    win.show();
    return app.exec();
}

#include "main.moc"
