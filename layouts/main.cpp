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
#include <QScopeGuard>
#include <functional>
#include <utility>
#include "../ui_kit.h"

namespace {

struct Slot {
    QString id;          // runtime KWin internalId when queried
    QString app;         // canonical or desktop stem
    QString appName;     // friendly display name
    QString icon;        // icon name
    QString command;     // executable and arguments, parsed by QProcess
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

const QHash<QString, QString> &defaultKnownCommands() {
    static const QHash<QString, QString> commands = {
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
    return commands;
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
    const auto &cmds = defaultKnownCommands();
    QString app;
    for (const auto &c : candidates) {
        if (cmds.contains(c)) { app = c; break; }
    }
    if (app.isEmpty()) app = !candidates[0].isEmpty() ? candidates[0] : candidates[1];
    if (app == "konsole" && !monitor.isEmpty()) return monitor;
    return app;
}

QList<InstalledApp> readInstalledApps() {
    QList<InstalledApp> cached;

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

const QList<InstalledApp> &scanInstalledApps() {
    static const auto apps = readInstalledApps();
    return apps;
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

QList<LayoutProfile> loadAllProfiles(QString &error) {
    QFile f(layoutsStoragePath());
    if (!f.exists()) return defaultPresets();
    if (!f.open(QIODevice::ReadOnly)) {
        error = f.errorString();
        return {};
    }
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (f.error() != QFileDevice::NoError) {
        error = f.errorString();
        return {};
    }
    QList<LayoutProfile> profiles;
    if (doc.isArray()) {
        for (const auto &v : doc.array()) {
            if (!v.toObject().value("slots").isArray()) {
                error = pt::tr("Пошкоджений профіль вікон.", "Invalid layout profile.");
                return {};
            }
            profiles.append(LayoutProfile::fromJson(v.toObject()));
        }
        return profiles.isEmpty() ? defaultPresets() : profiles;
    }
    error = pt::tr("Пошкоджений файл профілів: %1", "Invalid layout file: %1").arg(f.fileName());
    return {};
}

QString writeJson(const QString &path, const QJsonDocument &doc) {
    QSaveFile f(path);
    const auto bytes = doc.toJson(QJsonDocument::Indented);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit())
        return pt::tr("Не вдалося зберегти %1: %2", "Cannot save %1: %2").arg(path, f.errorString());
    return {};
}

QString saveAllProfiles(const QList<LayoutProfile> &profiles) {
    QJsonArray arr;
    for (const auto &p : profiles) arr.append(p.toJson());
    return writeJson(layoutsStoragePath(), QJsonDocument(arr));
}

constexpr auto kKwinScript = R"JS(
(function () {
    function reply(data) {
        callDBus(service, path, 'local.PowerToys.Layouts', 'done', JSON.stringify(data));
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
        const results = {};
        if (placements) {
            for (const id of Object.keys(placements)) results[id] = {error: "missing"};
        }
        for (const w of workspace.windowList()) {
            if (!w || !w.normalWindow || w.specialWindow || w.pid === ownPid) continue;
            const id = String(w.internalId);
            if (placements !== null) {
                const p = placements[id];
                if (!p) continue;
                try {
                    const screen = p.output ? screens.find(sc => sc && String(sc.name) === p.output)
                                            : workspace.activeScreen;
                    if (!screen) { results[id] = {error: "output"}; continue; }
                    const desk = p.desktop >= 0 ? desktops[p.desktop] : workspace.currentDesktop;
                    if (!desk || p.desktop < -2) { results[id] = {error: "desktop"}; continue; }
                    if (p.verify) {
                        const g = w.frameGeometry;
                        const close = (a,b) => Math.abs(a-b) <= 2;
                        const onDesk = p.desktop === -1 ? w.onAllDesktops :
                            !w.onAllDesktops && w.desktops.some(d => String(d.id) === String(desk.id));
                        const geometryOk = p.full || (g &&
                            ((p.max & 2) || (close(g.x, p.rect.x) && close(g.width, p.rect.width))) &&
                            ((p.max & 1) || (close(g.y, p.rect.y) && close(g.height, p.rect.height))));
                        const ok = onDesk && !w.minimized && w.output && String(w.output.name) === p.output &&
                            Boolean(w.keepAbove) === p.keepAbove && Boolean(w.fullScreen) === p.full &&
                            (p.full || Number(w.maximizeMode || 0) === p.max) && geometryOk;
                        results[id] = ok ? {applied: true} : {error: "rejected"};
                        continue;
                    }
                    const area = workspace.clientArea(KWin.MaximizeArea, screen, desk);
                    if (!area || !(area.width > 0 && area.height > 0)) {
                        results[id] = {error: "area"};
                        continue;
                    }
                    const rect = {
                        x: Math.round(area.x + p.x * area.width),
                        y: Math.round(area.y + p.y * area.height),
                        width: Math.max(120, Math.round(p.w * area.width)),
                        height: Math.max(90, Math.round(p.h * area.height))
                    };
                    if (w.minimized) w.minimized = false;
                    if (w.fullScreen) w.fullScreen = false;
                    if (w.maximizeMode) w.setMaximize(false, false);
                    if (w.tile) w.tile = null;
                    w.desktops = p.desktop === -1 ? [] : [desk];
                    w.keepAbove = p.keepAbove;
                    w.frameGeometry = rect;
                    if (p.max) w.setMaximize(Boolean(p.max & 1), Boolean(p.max & 2));
                    if (p.full) w.fullScreen = true;
                    results[id] = {rect, output: String(screen.name),
                        desktop: p.desktop === -2 ? curDeskIdx : p.desktop};
                } catch (err) {
                    results[id] = {error: "exception", detail: String(err)};
                }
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
        reply(placements ? {results} : {desktops: desktopNames, currentDesktop: curDeskIdx, outputs: outputNames, windows});
    } catch (e) {
        reply({error: String(e)});
    }
})();
)JS";

// One callback path per request: a delayed reply can never satisfy a later poll.
class ScriptReply : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "local.PowerToys.Layouts")
    QEventLoop loop;
    QString payload;

public slots:
    Q_SCRIPTABLE void done(const QString &data) {
        payload = data;
        loop.quit();
    }

public:
    QJsonObject run(const QJsonObject &placements, QString &error) {
        auto bus = QDBusConnection::sessionBus();
        const auto token = QUuid::createUuid().toString(QUuid::Id128);
        const auto path = "/Layouts/" + token;
        if (!bus.registerObject(path, this, QDBusConnection::ExportScriptableSlots)) {
            error = pt::tr("Помилка реєстрації D-Bus: %1", "Cannot register D-Bus bridge: %1").arg(bus.lastError().message());
            return {};
        }
        const auto cleanup = qScopeGuard([&] { bus.unregisterObject(path); });
        const auto name = "pt-layouts-" + token;
        QTemporaryFile file(QDir::tempPath() + "/pt-layouts-XXXXXX.js");
        const auto json = placements.isEmpty() ? QByteArray("null")
                                               : QJsonDocument(placements).toJson(QJsonDocument::Compact);
        const auto header = QString("const service='%1', path='%2', ownPid=%3, placements=")
                                .arg(bus.baseService(), path).arg(QCoreApplication::applicationPid()).toUtf8();
        const auto script = header + json + ";\n" + kKwinScript;
        if (!file.open() || file.write(script) != script.size() || !file.flush()) {
            error = file.errorString();
            return {};
        }
        QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", bus);
        kwin.setTimeout(3000);
        QDBusReply<int> id = kwin.call("loadScript", file.fileName(), name);
        if (!id.isValid() || id.value() < 0) {
            error = pt::tr("KWin не завантажив скрипт: %1", "KWin could not load script: %1").arg(id.error().message());
            return {};
        }
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        const auto start = kwin.call("start");
        if (start.type() == QDBusMessage::ErrorMessage) {
            error = pt::tr("KWin не запустив скрипт: %1", "KWin could not start script: %1").arg(start.errorMessage());
        } else if (payload.isEmpty()) {
            timer.start(3000);
            loop.exec();
        }
        kwin.asyncCall("unloadScript", name);
        if (!error.isEmpty()) return {};
        const auto obj = QJsonDocument::fromJson(payload.toUtf8()).object();
        if (payload.isEmpty()) error = pt::tr("Час очікування KWin минув.", "KWin script timed out.");
        else if (obj.contains("error")) error = pt::tr("Помилка KWin: %1", "KWin error: %1").arg(obj.value("error").toString());
        else if (placements.isEmpty() ? !obj.value("windows").isArray() : !obj.value("results").isObject())
            error = pt::tr("Некоректна відповідь KWin.", "Invalid response from KWin.");
        return obj;
    }
};

class KWinBridge : public QObject {
    QThreadPool worker;
public:
    KWinBridge() { worker.setMaxThreadCount(1); }

    template<class Task, class Callback>
    void submit(Task task, Callback callback) {
        worker.start([this, task = std::move(task), callback = std::move(callback)]() mutable {
            QString error;
            auto result = task(error);
            QMetaObject::invokeMethod(this, [callback = std::move(callback), result = std::move(result), error] {
                callback(result, error);
            }, Qt::QueuedConnection);
        });
    }

    void queryEnv(std::function<void(const KWinEnv &, const QString &)> callback) {
        submit([](QString &error) {
            const auto obj = ScriptReply().run({}, error);
            return error.isEmpty() ? parseEnv(obj) : KWinEnv{};
        }, std::move(callback));
    }

    static KWinEnv parseEnv(const QJsonObject &obj) {
        KWinEnv env;
        for (const auto &v : obj.value("desktops").toArray()) env.desktopNames << v.toString();
        for (const auto &v : obj.value("outputs").toArray()) env.outputs << v.toString();
        env.currentDesktop = obj.value("currentDesktop").toInt(0);

        const auto &apps = scanInstalledApps();
        const auto &cmds = defaultKnownCommands();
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

};

class RestoreJob final : public QObject {
    KWinBridge &bridge;
    const LayoutProfile profile;
    std::function<void(bool, const QString &)> complete;
    QMap<int, QString> matched;
    QSet<QString> claimed;
    QMap<int, qint64> pending;
    QMap<int, QString> failures;
    QElapsedTimer elapsed;
    int placed = 0;
    QAtomicInt canceled{0};

    static bool matchWindow(const Slot &target, const Slot &win) {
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
    }

    void finish(const QString &error = {}) {
        if (canceled) {
            deleteLater();
            complete(false, pt::tr("Скасовано. Уже запущені програми залишаться відкритими.",
                                   "Canceled. Apps already launched will stay open."));
            return;
        }
        QStringList lines{pt::tr("Застосовано вікон: %1 з %2", "Placed %1 of %2 window(s).")
                              .arg(placed).arg(profile.slotsList.size())};
        if (!error.isEmpty()) lines << error;
        for (auto it = failures.cbegin(); it != failures.cend(); ++it) {
            const auto &s = profile.slotsList.at(it.key());
            lines << QString("#%1 %2: %3").arg(it.key() + 1).arg(s.appName.isEmpty() ? s.app : s.appName, it.value());
        }
        deleteLater();
        complete(error.isEmpty() && placed == profile.slotsList.size(), lines.join('\n'));
    }

    bool claim(int index, const KWinEnv &env, qint64 pid = 0) {
        const auto &slot = profile.slotsList.at(index);
        const Slot *best = nullptr;
        for (const auto &w : env.windows) {
            if (claimed.contains(w.id)) continue;
            if (pid > 0 && w.pid == pid) { best = &w; break; }
            if (!matchWindow(slot, w)) continue;
            if (!best || w.desktop == slot.desktop || w.visible) best = &w;
            if (!pid && (w.desktop == slot.desktop || w.visible)) break;
        }
        if (!best) return false;
        claimed.insert(best->id);
        matched.insert(index, best->id);
        return true;
    }

    void begin(const KWinEnv &env) {
        QMap<int, QStringList> launches;
        for (int i = 0; i < profile.slotsList.size(); ++i) {
            const auto &s = profile.slotsList.at(i);
            if (!s.output.isEmpty() && !env.outputs.contains(s.output)) {
                failures[i] = pt::tr("Монітор недоступний: %1", "Output unavailable: %1").arg(s.output);
            } else if (s.desktop < -2 || s.desktop >= env.desktopNames.size()) {
                failures[i] = pt::tr("Стільниця недоступна.", "Desktop unavailable.");
            } else if (!claim(i, env)) {
                if (!s.autoLaunch) {
                    failures[i] = pt::tr("Вікно не знайдено, автозапуск вимкнено.", "Window missing; auto-launch is off.");
                    continue;
                }
                auto cmd = s.command.trimmed();
                if (cmd.isEmpty()) cmd = defaultKnownCommands().value(s.app);
                const auto parts = QProcess::splitCommand(cmd);
                if (parts.isEmpty() || parts.first().isEmpty())
                    failures[i] = pt::tr("Немає команди запуску.", "No launch command.");
                else launches.insert(i, parts);
            }
        }
        if (launches.isEmpty()) return place();
        bridge.submit([this, launches](QString &) {
            QMap<int, qint64> pids;
            for (auto it = launches.cbegin(); it != launches.cend(); ++it) {
                if (canceled.loadRelaxed()) break;
                qint64 pid = 0;
                if (QProcess::startDetached(it.value().first(), it.value().mid(1), {}, &pid))
                    pids.insert(it.key(), pid);
            }
            return pids;
        }, [this, launches](const QMap<int, qint64> &pids, const QString &) {
            pending = pids;
            for (auto it = launches.cbegin(); it != launches.cend(); ++it) {
                if (!pending.contains(it.key()))
                    failures[it.key()] = pt::tr("Не вдалося запустити %1.", "Failed to start %1.").arg(it.value().first());
            }
            elapsed.start();
            poll();
        });
    }

    void poll() {
        if (canceled) return finish();
        if (pending.isEmpty()) return place();
        if (elapsed.elapsed() >= 6000) {
            for (auto it = pending.cbegin(); it != pending.cend(); ++it)
                failures[it.key()] = pt::tr("Після запуску вікно не з’явилося за 6 с.", "No window appeared within 6 s of launch.");
            return place();
        }
        QTimer::singleShot(220, this, [this] {
            if (canceled) return finish();
            bridge.queryEnv([this](const KWinEnv &env, const QString &error) {
                if (!error.isEmpty()) return finish(error);
                for (auto it = pending.begin(); it != pending.end();) {
                    if (claim(it.key(), env, it.value())) it = pending.erase(it);
                    else ++it;
                }
                poll();
            });
        });
    }

    void place() {
        if (canceled || matched.isEmpty()) return finish();
        if (placing) placing();
        QJsonObject requests;
        for (auto it = matched.cbegin(); it != matched.cend(); ++it) {
            const auto &s = profile.slotsList.at(it.key());
            requests[it.value()] = QJsonObject{
                {"x", s.x}, {"y", s.y}, {"w", s.w}, {"h", s.h}, {"output", s.output},
                {"desktop", s.desktop}, {"max", s.maxMode}, {"full", s.full}, {"keepAbove", s.keepAbove}
            };
        }
        apply(requests, false);
    }

    void apply(const QJsonObject &requests, bool verifying) {
        bridge.submit([requests](QString &error) {
            return ScriptReply().run(requests, error).value("results").toObject();
        }, [this, requests, verifying](const QJsonObject &results, const QString &error) {
            if (!error.isEmpty()) return finish(error);
            QJsonObject checks;
            for (auto it = matched.cbegin(); it != matched.cend(); ++it) {
                const auto &id = it.value();
                if (!requests.contains(id)) continue;
                const int index = it.key();
                const auto res = results.value(id).toObject();
                const auto reason = res.value("error").toString();
                if (reason == "missing") failures[index] = pt::tr("Вікно зникло.", "Window disappeared.");
                else if (reason == "output") failures[index] = pt::tr("Монітор недоступний: %1", "Output unavailable: %1")
                    .arg(requests.value(id).toObject().value("output").toString());
                else if (reason == "desktop") failures[index] = pt::tr("Стільниця недоступна.", "Desktop unavailable.");
                else if (reason == "area") failures[index] = pt::tr("Немає робочої області.", "No usable work area.");
                else if (reason == "exception") failures[index] = pt::tr("Помилка KWin: %1", "KWin error: %1").arg(res.value("detail").toString());
                else if (verifying && res.value("applied").toBool()) ++placed;
                else if (!verifying && res.value("rect").isObject()) {
                    auto p = requests.value(id).toObject();
                    p["verify"] = true;
                    p["rect"] = res.value("rect");
                    p["output"] = res.value("output");
                    p["desktop"] = res.value("desktop");
                    checks[id] = p;
                } else failures[index] = pt::tr("KWin не підтвердив розміщення.", "KWin did not confirm placement.");
            }
            if (checks.isEmpty()) return finish();
            // Wayland clients acknowledge configure asynchronously. Inspect the
            // settled state rather than overwriting user changes a second time.
            QTimer::singleShot(350, this, [this, checks] { apply(checks, true); });
        });
    }

public:
    RestoreJob(KWinBridge &bridge, LayoutProfile profile, std::function<void(bool, const QString &)> callback)
        : QObject(&bridge), bridge(bridge), profile(std::move(profile)), complete(std::move(callback)) {}

    std::function<void()> placing;
    void cancel() { canceled = true; }

    void start() {
        if (profile.slotsList.isEmpty()) return finish(pt::tr("У профілі немає вікон.", "Layout has no window slots."));
        bridge.queryEnv([this](const KWinEnv &env, const QString &error) {
            if (canceled || !error.isEmpty()) return finish(error);
            begin(env);
        });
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
        search->setAccessibleName(pt::tr("Пошук програм", "Search applications"));
        auto *list = new QListWidget;
        list->setIconSize({26, 26});
        list->setSpacing(2);
        list->setAccessibleName(pt::tr("Встановлені програми", "Installed applications"));
        list->setUniformItemSizes(true);
        al->addWidget(search);
        al->addWidget(list, 1);

        auto *empty = new QLabel(pt::tr("Збігів немає. Спробуйте інший запит або власну команду.",
                                        "No matches. Try another search or a custom command."));
        empty->setWordWrap(true);
        al->addWidget(empty);
        for (const auto &a : scanInstalledApps()) {
            auto *it = new QListWidgetItem(QIcon::fromTheme(a.icon, QIcon::fromTheme("application-x-executable")), a.name);
            it->setToolTip(Qt::convertFromPlainText(a.execCmd));
            list->addItem(it);
        }
        auto populate = [=](const QString &q) {
            const auto query = q.trimmed();
            int first = -1;
            const auto &apps = scanInstalledApps();
            for (int i = 0; i < list->count(); ++i) {
                auto *item = list->item(i);
                const auto &app = apps.at(i);
                const bool match = app.name.contains(query, Qt::CaseInsensitive) ||
                    app.desktopId.contains(query, Qt::CaseInsensitive) || app.execCmd.contains(query, Qt::CaseInsensitive);
                item->setHidden(!match);
                if (match && first < 0) first = i;
            }
            list->setCurrentRow(first);
            empty->setVisible(first < 0);
        };
        populate({});
        connect(search, &QLineEdit::textChanged, this, populate);

        // Tab 2: Custom Command
        auto *cmdTab = new QWidget;
        auto *cl = new QFormLayout(cmdTab);
        cl->setSpacing(10);
        cl->setRowWrapPolicy(QFormLayout::WrapLongRows);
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
        ok->setDefault(true);
        cancel->setAutoDefault(false);
        auto updateOk = [=] {
            ok->setEnabled(tabs->currentIndex() == 0 ? list->currentItem() != nullptr
                : !QProcess::splitCommand(cCmd->text()).value(0).isEmpty());
        };
        connect(tabs, &QTabWidget::currentChanged, this, updateOk);
        connect(list, &QListWidget::currentRowChanged, this, updateOk);
        connect(cCmd, &QLineEdit::textChanged, this, updateOk);
        updateOk();
        search->setFocus();
        btns->addWidget(cancel);
        btns->addWidget(ok);
        root->addLayout(btns);

        auto commit = [=, this] {
            if (tabs->currentIndex() == 0) {
                if (list->currentRow() < 0) return;
                const auto &app = scanInstalledApps().at(list->currentRow());
                chosenName = app.name;
                chosenAppId = app.desktopId;
                chosenIcon = app.icon;
                chosenCommand = app.execCmd;
                chosenClass = app.wmClass;
            } else {
                chosenCommand = cCmd->text().trimmed();
                if (chosenCommand.isEmpty()) return;
                const auto program = QFileInfo(QProcess::splitCommand(chosenCommand).value(0)).fileName();
                chosenName = cName->text().trimmed().isEmpty() ? program : cName->text().trimmed();
                chosenClass = cClass->text().trimmed().isEmpty() ? program : cClass->text().trimmed();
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
    int filterDesktop = -99; // -99 = show all, >=0 = specific desktop
    int currentDesktop = 0;
    int selectedIdx = -1;
    bool snapGrid = true;

    LayoutCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumSize(250, 170);
        setMouseTracking(true);
    }

    bool slotVisibleHere(const Slot &s) const {
        if (filterDesktop == -99) return true;
        if (s.desktop == -1) return true;
        if (filterDesktop == currentDesktop && s.desktop == -2) return true;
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
        const double mx = qMin(9.0, r.width() / 3);
        const double my = qMin(9.0, r.height() / 3);
        if (!r.adjusted(-mx, -my, mx, my).contains(pos)) return None;
        const bool l = std::abs(pos.x() - r.left()) <= mx;
        const bool ri = std::abs(pos.x() - r.right()) <= mx;
        const bool t = std::abs(pos.y() - r.top()) <= my;
        const bool b = std::abs(pos.y() - r.bottom()) <= my;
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
        p.setBrush(pal.color(QPalette::Base));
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

        bool hasVisibleSlots = false;
        if (slotsPtr) {
            // Paint the selected zone last, matching hit testing on overlapping windows.
            for (int n = 0; n <= slotsPtr->size(); ++n) {
                if (n == selectedIdx) continue;
                const int i = n == slotsPtr->size() ? selectedIdx : n;
                if (i < 0 || i >= slotsPtr->size()) continue;
                const auto &s = slotsPtr->at(i);
                if (!slotVisibleHere(s)) continue;
                hasVisibleSlots = true;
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
                const int titleHeight = qMax(22, fontMetrics().height());
                if (inner.width() > 30 && inner.height() >= titleHeight) {
                    const auto ic = QIcon::fromTheme(s.icon, QIcon::fromTheme("application-x-executable")).pixmap(22, 22);
                    p.drawPixmap(int(inner.left()), int(inner.top()), ic);
                    p.setPen(pal.color(QPalette::Text));
                    QFont f = font();
                    f.setBold(true);
                    p.setFont(f);
                    p.drawText(QRectF(inner.left() + 28, inner.top(), inner.width() - 28, titleHeight),
                               Qt::AlignVCenter | Qt::AlignLeft,
                               p.fontMetrics().elidedText(s.appName.isEmpty() ? s.app : s.appName, Qt::ElideRight, int(inner.width() - 28)));
                }
                if (inner.width() > 30 && inner.height() >= titleHeight * 2 + 4) {
                    p.setFont(font());
                    p.setPen(pal.color(QPalette::Text));
                    const QString deskTag = s.desktop == -1 ? pt::tr("Усі стільниці", "All Desktops")
                                          : s.desktop == -2 ? pt::tr("Поточна", "Current")
                                          : QString("D%1").arg(s.desktop + 1);
                    const QString meta = QString("%1% × %2%  ·  %3")
                                             .arg(qRound(s.w * 100)).arg(qRound(s.h * 100)).arg(deskTag);
                    p.drawText(QRectF(inner.left(), inner.top() + titleHeight + 4, inner.width(), titleHeight),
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

        if (!hasVisibleSlots && mode_ != Create) {
            p.setPen(pal.color(QPalette::Text));
            p.drawText(mon.adjusted(12, 8, -12, -8), Qt::AlignCenter | Qt::TextWordWrap,
                       pt::tr("Додайте вікно або намалюйте зону", "Add a window or drag to draw a zone"));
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
            s.x = qMin(snap(l + dx), 1.0 - s.w);
            s.y = qMin(snap(t + dy), 1.0 - s.h);
        } else {
            if (mode_ == Left || mode_ == TopLeft || mode_ == BottomLeft) l = qMax(0.0, qMin(snap(l + dx), r - 0.05));
            if (mode_ == Right || mode_ == TopRight || mode_ == BottomRight) r = qMin(1.0, qMax(snap(r + dx), l + 0.05));
            if (mode_ == Top || mode_ == TopLeft || mode_ == TopRight) t = qMax(0.0, qMin(snap(t + dy), b - 0.05));
            if (mode_ == Bottom || mode_ == BottomLeft || mode_ == BottomRight) b = qMin(1.0, qMax(snap(b + dy), t + 0.05));
            s.x = l; s.y = t; s.w = r - l; s.h = b - t;
        }
        emit slotsModified();
        update();
    }

    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        if (mode_ == Create && slotsPtr && createRect_.width() >= 0.05 && createRect_.height() >= 0.05) {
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
    int currentProfile_ = 0;
    QTimer saveTimer_;
    QThreadPool writer_;
    QLabel *saveMessage_ = nullptr;
    QPushButton *retrySave_ = nullptr;
    bool dirty_ = false;
    bool saving_ = false;
    bool closing_ = false;
    bool busy_ = false;
    bool closeAfterBusy_ = false;
    RestoreJob *applying_ = nullptr;
    QPushButton *applyBtn_ = nullptr;
    QAction *deleteProfile_ = nullptr;
    QComboBox *profileList_ = nullptr;
    QTabBar *desktopBar_ = nullptr;
    LayoutCanvas *canvas_ = nullptr;
    QLabel *statusLbl_ = nullptr;

    // Inspector widgets
    QComboBox *slotList_ = nullptr;
    QLineEdit *cmdEdit_ = nullptr;
    QLineEdit *classEdit_ = nullptr;
    QComboBox *deskCombo_ = nullptr;
    QComboBox *monCombo_ = nullptr;
    QSpinBox *xSpin_ = nullptr, *ySpin_ = nullptr, *wSpin_ = nullptr, *hSpin_ = nullptr;
    QCheckBox *maxCb_ = nullptr, *fullCb_ = nullptr, *topCb_ = nullptr, *launchCb_ = nullptr;
    QWidget *inspectorBody_ = nullptr;

    LayoutProfile *curProfile() {
        return (currentProfile_ >= 0 && currentProfile_ < profiles_.size()) ? &profiles_[currentProfile_] : nullptr;
    }

    Slot *curSlot() {
        auto *p = curProfile();
        if (!p || canvas_->selectedIdx < 0 || canvas_->selectedIdx >= p->slotsList.size()) return nullptr;
        return &p->slotsList[canvas_->selectedIdx];
    }

    void persist() {
        dirty_ = true;
        saveTimer_.start(180);
    }

    void save() {
        if (saving_ || !dirty_) return;
        saveTimer_.stop();
        saving_ = true;
        dirty_ = false;
        retrySave_->setEnabled(false);
        // The canvas holds a pointer into profiles_. Detach the outer list so
        // a drag can't mutate a slot list object being serialized by the writer.
        auto snapshot = profiles_;
        snapshot.detach();
        writer_.start([this, snapshot = std::move(snapshot)] {
            const auto error = saveAllProfiles(snapshot);
            QMetaObject::invokeMethod(this, [this, error] {
                saving_ = false;
                retrySave_->setEnabled(true);
                saveMessage_->setText(error);
                retrySave_->setVisible(!error.isEmpty());
                saveMessage_->setVisible(!error.isEmpty());
                if (!error.isEmpty()) {
                    dirty_ = true;
                    if (closing_) {
                        closing_ = false;
                        setEnabled(true);
                        const auto answer = QMessageBox::warning(this, pt::tr("Незбережені зміни", "Unsaved changes"),
                            error, QMessageBox::Retry | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
                        if (answer == QMessageBox::Discard) dirty_ = false;
                        if (answer == QMessageBox::Discard || answer == QMessageBox::Retry) close();
                    }
                    return;
                }
                if (dirty_) save();
                else if (closing_) close();
            }, Qt::QueuedConnection);
        });
    }

    void closeEvent(QCloseEvent *event) override {
        if (busy_ || applying_) {
            event->ignore();
            closeAfterBusy_ = true;
            if (applying_ && applyBtn_->isEnabled()) applyBtn_->click();
            return;
        }
        if (!dirty_ && !saving_) return QWidget::closeEvent(event);
        event->ignore();
        closing_ = true;
        setEnabled(false);
        save();
    }

    void startBusy(const QString &message) {
        busy_ = true;
        statusLbl_->setText(message);
        setEnabled(false);
    }

    bool endBusy(const QString &error) {
        busy_ = false;
        setEnabled(true);
        if (!error.isEmpty()) {
            statusLbl_->setText(error);
            closeAfterBusy_ = false;
            return false;
        }
        if (std::exchange(closeAfterBusy_, false)) {
            close();
            return false;
        }
        return true;
    }

    void rebuildProfileList(int selectIdx = -1) {
        const QSignalBlocker blocker(profileList_);
        profileList_->clear();
        for (const auto &p : std::as_const(profiles_))
            profileList_->addItem(p.name);
        deleteProfile_->setEnabled(profiles_.size() > 1);
        currentProfile_ = qBound(0, selectIdx >= 0 ? selectIdx : currentProfile_, int(profiles_.size()) - 1);
        profileList_->setCurrentIndex(currentProfile_);
        bindProfileToCanvas();
    }

    void bindProfileToCanvas() {
        auto *p = curProfile();
        canvas_->slotsPtr = p ? &p->slotsList : nullptr;
        canvas_->selectedIdx = -1;
        rebuildSlots();
    }

    void rebuildSlots() {
        const QSignalBlocker blocker(slotList_);
        slotList_->clear();
        const auto &windows = curProfile()->slotsList;
        applyBtn_->setEnabled(!windows.isEmpty());
        for (int i = 0; i < windows.size(); ++i) {
            const auto &s = windows.at(i);
            if (!canvas_->slotVisibleHere(s)) continue;
            const auto label = QString("%1. %2").arg(i + 1).arg(s.appName.isEmpty() ? s.app : s.appName);
            slotList_->addItem(QIcon::fromTheme(s.icon, QIcon::fromTheme("application-x-executable")), label, i);
        }
        if (slotList_->findData(canvas_->selectedIdx) < 0)
            canvas_->selectedIdx = slotList_->count() ? slotList_->itemData(0).toInt() : -1;
        syncInspector();
        canvas_->update();
    }

    void syncGeometry(const Slot &s) {
        const QSignalBlocker x(xSpin_), y(ySpin_), w(wSpin_), h(hSpin_);
        xSpin_->setValue(qRound(s.x * 100));
        ySpin_->setValue(qRound(s.y * 100));
        wSpin_->setMaximum(100 - xSpin_->value());
        hSpin_->setMaximum(100 - ySpin_->value());
        wSpin_->setValue(qRound(s.w * 100));
        hSpin_->setValue(qRound(s.h * 100));
    }

    void syncInspector() {
        auto *s = curSlot();
        inspectorBody_->setVisible(s != nullptr);
        slotList_->setCurrentIndex(slotList_->findData(canvas_->selectedIdx));
        slotList_->setToolTip(Qt::convertFromPlainText(slotList_->currentText()));
        if (s) {
            cmdEdit_->setText(s->command);
            classEdit_->setText(s->matchClass);
            int dIdx = deskCombo_->findData(s->desktop);
            if (dIdx < 0) {
                deskCombo_->addItem(pt::tr("Стільниця %1 (недоступна)", "Desktop %1 (offline)").arg(s->desktop + 1), s->desktop);
                dIdx = deskCombo_->count() - 1;
            }
            deskCombo_->setCurrentIndex(dIdx);
            int mIdx = monCombo_->findData(s->output);
            if (mIdx < 0 && !s->output.isEmpty()) {
                monCombo_->addItem(pt::tr("%1 (недоступний)", "%1 (offline)").arg(s->output), s->output);
                mIdx = monCombo_->count() - 1;
            }
            monCombo_->setCurrentIndex(mIdx >= 0 ? mIdx : 0);
            syncGeometry(*s);
            maxCb_->setChecked(s->maxMode != 0);
            fullCb_->setChecked(s->full);
            topCb_->setChecked(s->keepAbove);
            launchCb_->setChecked(s->autoLaunch);
        }
    }

    void pickAppForSelected() {
        if (!curSlot()) return;
        AppPickerDialog dlg(curSlot()->command, this);
        if (dlg.exec() == QDialog::Accepted) {
            // Autosave can take a shared snapshot while the dialog is open.
            auto *s = curSlot();
            s->appName = dlg.chosenName;
            s->app = dlg.chosenAppId;
            s->icon = dlg.chosenIcon;
            s->command = dlg.chosenCommand;
            s->matchClass = dlg.chosenClass;
            persist();
            rebuildSlots();
        }
    }

    bool confirmEdit(const QString &action, const QString &text) {
        QMessageBox box(QMessageBox::Warning, action, text, QMessageBox::Cancel, this);
        box.setTextFormat(Qt::PlainText);
        auto *accept = box.addButton(action, QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        return box.clickedButton() == accept;
    }

    void applyTemplate(const QList<QRectF> &rects) {
        auto *p = curProfile();
        if (!p) return;
        const bool all = canvas_->filterDesktop == -99;
        auto affected = [this, all](const Slot &s) {
            return all || (s.desktop != -1 && canvas_->slotVisibleHere(s));
        };
        const int existing = std::count_if(p->slotsList.cbegin(), p->slotsList.cend(), affected);
        if (existing) {
            auto prompt = all
                ? pt::tr("Замінити розташування вікон у всьому профілі?", "Replace window positions across the entire layout?")
                : pt::tr("Замінити розташування вікон на цій стільниці? Закріплені на всіх стільницях вікна не зміняться.",
                         "Replace positions on this desktop? Windows on all desktops will be left alone.");
            if (existing > rects.size())
                prompt += "\n" + pt::tr("З профілю буде вилучено вікон: %1.", "This removes %1 window(s) from the layout.")
                                    .arg(existing - rects.size());
            if (!confirmEdit(pt::tr("Застосувати шаблон", "Apply Template"), prompt)) return;
        }

        int zone = 0;
        auto place = [&](Slot &s) {
            const auto &r = rects.at(zone++);
            s.x = r.x(); s.y = r.y(); s.w = r.width(); s.h = r.height();
            s.maxMode = 0;
            s.full = false;
        };
        for (auto it = p->slotsList.begin(); it != p->slotsList.end();) {
            if (!affected(*it)) { ++it; continue; }
            if (zone >= rects.size()) it = p->slotsList.erase(it);
            else place(*it++);
        }
        while (zone < rects.size()) {
            Slot s;
            s.app = "konsole"; s.appName = "Konsole"; s.icon = "utilities-terminal";
            s.command = "konsole --separate"; s.matchClass = "konsole";
            s.desktop = all ? -2 : canvas_->filterDesktop;
            place(s);
            p->slotsList.append(s);
        }
        persist();
        rebuildSlots();
        statusLbl_->setText(pt::tr("Шаблон застосовано (%1 зон).", "Template applied (%1 zones).").arg(rects.size()));
    }

public:
    LayoutStudioWindow(KWinBridge &bridge, QList<LayoutProfile> profiles)
        : bridge_(bridge), profiles_(std::move(profiles)) {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Студія профілів вікон KWin · KDE PowerToys", "KWin Window Layout Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("preferences-desktop-virtual"));
        resize(1180, 720);

        writer_.setMaxThreadCount(1);
        saveTimer_.setSingleShot(true);
        connect(&saveTimer_, &QTimer::timeout, this, &LayoutStudioWindow::save);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        auto *captureBtn = new QPushButton(QIcon::fromTheme("camera-photo"), pt::tr("Захопити вікна…", "Capture Windows…"));
        applyBtn_ = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Застосувати", "Apply Layout"));
        applyBtn_->setProperty("ptPrimary", true);
        root->addWidget(pt::makeHeader("preferences-desktop-virtual",
            pt::tr("Профілі вікон", "Window Layouts"),
            pt::tr("Зміни зберігаються автоматично. Застосуйте профіль, щоб розмістити відкриті вікна й запустити відсутні програми.",
                   "Edits save automatically. Apply to arrange open windows and launch missing apps."),
            {captureBtn, applyBtn_}));

        auto *editor = new QWidget;
        auto *editorLayout = new QVBoxLayout(editor);
        editorLayout->setContentsMargins(0, 0, 0, 0);
        root->addWidget(editor, 1);
        auto *profilesRow = new QHBoxLayout;
        auto *saved = new QLabel(pt::tr("Профіль:", "Layout:"));
        profileList_ = new QComboBox;
        profileList_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        profileList_->setMinimumContentsLength(8);
        profileList_->setAccessibleName(pt::tr("Збережені профілі", "Saved layouts"));
        saved->setBuddy(profileList_);
        auto *newBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Новий…", "New…"));
        newBtn->setShortcut(QKeySequence::New);
        auto *manage = new QPushButton(QIcon::fromTheme("configure"), pt::tr("Керування", "Manage"));
        auto *menu = new QMenu(manage);
        manage->setMenu(menu);
        auto *dupBtn = menu->addAction(QIcon::fromTheme("edit-copy"), pt::tr("Дублювати профіль", "Duplicate Layout"));
        auto *renBtn = menu->addAction(QIcon::fromTheme("edit-rename"), pt::tr("Перейменувати…", "Rename…"));
        menu->addSeparator();
        auto *impBtn = menu->addAction(QIcon::fromTheme("document-import"), pt::tr("Імпортувати…", "Import…"));
        auto *expBtn = menu->addAction(QIcon::fromTheme("document-export"), pt::tr("Експортувати…", "Export…"));
        menu->addSeparator();
        deleteProfile_ = menu->addAction(QIcon::fromTheme("edit-delete"), pt::tr("Видалити профіль…", "Delete Layout…"));
        profilesRow->addWidget(saved);
        profilesRow->addWidget(profileList_, 1);
        profilesRow->addWidget(newBtn);
        profilesRow->addWidget(manage);
        editorLayout->addLayout(profilesRow);

        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        // === CENTER: Virtual Desktops + Visual Canvas ===
        auto *centerCard = pt::makeCard();
        auto *cl = new QVBoxLayout(centerCard);
        cl->setContentsMargins(12, 12, 12, 12);
        cl->setSpacing(8);

        auto *deskRow = new QHBoxLayout;
        desktopBar_ = new QTabBar;
        desktopBar_->setExpanding(false);
        desktopBar_->setUsesScrollButtons(true);
        desktopBar_->setElideMode(Qt::ElideRight);
        desktopBar_->setAccessibleName(pt::tr("Показати стільницю", "Show desktop"));
        desktopBar_->addTab(pt::tr("Усі стільниці", "All Desktops"));
        desktopBar_->setTabData(0, -99);
        auto *snapCb = new QCheckBox(pt::tr("Сітка 5%", "5% Snap"));
        snapCb->setChecked(true);
        deskRow->addWidget(desktopBar_, 1);
        deskRow->addWidget(snapCb);
        cl->addLayout(deskRow);

        // Quick Zone Templates
        auto *tplRow = new QHBoxLayout;
        auto *templates = new QPushButton(QIcon::fromTheme("view-grid"), pt::tr("Шаблони", "Templates"));
        auto *templateMenu = new QMenu(templates);
        templates->setMenu(templateMenu);
        tplRow->addWidget(templates);
        auto addTpl = [&](const QString &label, const QList<QRectF> &rects) {
            connect(templateMenu->addAction(label), &QAction::triggered, this, [this, rects] { applyTemplate(rects); });
        };
        addTpl("50 / 50", {{0, 0, 0.5, 1}, {0.5, 0, 0.5, 1}});
        addTpl("60 / 40", {{0, 0, 0.6, 1}, {0.6, 0, 0.4, 1}});
        addTpl("70 / 30", {{0, 0, 0.7, 1}, {0.7, 0, 0.3, 1}});
        addTpl(pt::tr("Три стовпці", "Three columns"), {{0, 0, 0.33, 1}, {0.33, 0, 0.34, 1}, {0.67, 0, 0.33, 1}});
        addTpl("2×2", {{0, 0, 0.5, 0.5}, {0.5, 0, 0.5, 0.5}, {0, 0.5, 0.5, 0.5}, {0.5, 0.5, 0.5, 0.5}});
        addTpl(pt::tr("Основне і два бічні", "Main and two stacked"), {{0, 0, 0.6, 1}, {0.6, 0, 0.4, 0.5}, {0.6, 0.5, 0.4, 0.5}});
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
        rightCard->setMinimumWidth(280);
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(12, 12, 12, 12);
        rl->setSpacing(10);

        auto *slotTop = new QHBoxLayout;
        auto *rHead = new QLabel(pt::tr("Вікно", "Window"));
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

        auto *appRow = new QHBoxLayout;
        slotList_ = new QComboBox;
        slotList_->setAccessibleName(pt::tr("Вікна на полотні", "Windows on canvas"));
        slotList_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        slotList_->setMinimumContentsLength(6);
        auto *pickAppBtn = new QPushButton(QIcon::fromTheme("applications-other"), pt::tr("Програма…", "App…"));
        appRow->addWidget(slotList_, 1);
        appRow->addWidget(pickAppBtn);
        il->addLayout(appRow);

        auto *form = new QFormLayout;
        form->setSpacing(7);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        cmdEdit_ = new QLineEdit;
        classEdit_ = new QLineEdit;
        deskCombo_ = new QComboBox;
        deskCombo_->addItem(pt::tr("Поточна стільниця", "Current Desktop"), -2);
        deskCombo_->addItem(pt::tr("На всіх стільницях", "All Desktops (Sticky)"), -1);
        monCombo_ = new QComboBox;
        monCombo_->addItem(pt::tr("Активний монітор", "Active Monitor"), "");
        for (auto *combo : {deskCombo_, monCombo_}) {
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setMinimumContentsLength(8);
        }

        form->addRow(pt::tr("Команда:", "Command:"), cmdEdit_);
        form->addRow(pt::tr("Клас вікна:", "WM Class:"), classEdit_);
        form->addRow(pt::tr("Стільниця:", "Desktop:"), deskCombo_);
        form->addRow(pt::tr("Монітор:", "Monitor:"), monCombo_);
        il->addLayout(form);

        // Geometry spins
        auto *geomGrid = new QGridLayout;
        geomGrid->setSpacing(6);
        auto mkSpin = [](int lo, int hi) {
            auto *s = new QSpinBox;
            s->setRange(lo, hi);
            s->setSuffix("%");
            s->setKeyboardTracking(false);
            return s;
        };
        xSpin_ = mkSpin(0, 95); ySpin_ = mkSpin(0, 95); wSpin_ = mkSpin(5, 100); hSpin_ = mkSpin(5, 100);
        xSpin_->setAccessibleName(pt::tr("Відступ зліва", "Left offset"));
        ySpin_->setAccessibleName(pt::tr("Відступ згори", "Top offset"));
        wSpin_->setAccessibleName(pt::tr("Ширина", "Width"));
        hSpin_->setAccessibleName(pt::tr("Висота", "Height"));
        geomGrid->addWidget(new QLabel("X:"), 0, 0); geomGrid->addWidget(xSpin_, 0, 1);
        geomGrid->addWidget(new QLabel("Y:"), 0, 2); geomGrid->addWidget(ySpin_, 0, 3);
        geomGrid->addWidget(new QLabel("W:"), 1, 0); geomGrid->addWidget(wSpin_, 1, 1);
        geomGrid->addWidget(new QLabel("H:"), 1, 2); geomGrid->addWidget(hSpin_, 1, 3);
        il->addLayout(geomGrid);

        // Position the selected window without replacing the layout.
        auto *snap = new QPushButton(QIcon::fromTheme("transform-move"), pt::tr("Розташувати вікно", "Position Window"));
        auto *snapMenu = new QMenu(snap);
        snap->setMenu(snapMenu);
        auto addSnap = [&](const QString &lbl, double x, double y, double w, double h) {
            connect(snapMenu->addAction(lbl), &QAction::triggered, this, [this, x, y, w, h] {
                if (auto *s = curSlot()) {
                    s->x = x; s->y = y; s->w = w; s->h = h;
                    s->maxMode = 0; s->full = false;
                    persist(); syncInspector(); canvas_->update();
                }
            });
        };
        addSnap(pt::tr("Ліва половина", "Left half"), 0, 0, 0.5, 1);
        addSnap(pt::tr("Права половина", "Right half"), 0.5, 0, 0.5, 1);
        addSnap(pt::tr("Верхня половина", "Top half"), 0, 0, 1, 0.5);
        addSnap(pt::tr("Нижня половина", "Bottom half"), 0, 0.5, 1, 0.5);
        addSnap(pt::tr("По центру", "Center"), 0.15, 0.1, 0.7, 0.8);
        addSnap(pt::tr("Уся робоча область", "Fill work area"), 0, 0, 1, 1);
        il->addWidget(snap);

        maxCb_ = new QCheckBox(pt::tr("Розгорнути", "Maximized"));
        fullCb_ = new QCheckBox(pt::tr("На весь екран", "Fullscreen"));
        topCb_ = new QCheckBox(pt::tr("Поверх усіх вікон", "Always on Top"));
        launchCb_ = new QCheckBox(pt::tr("Запускати, якщо не відкрито", "Launch if not running"));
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
        auto *inspectorScroll = new QScrollArea;
        inspectorScroll->setWidgetResizable(true);
        inspectorScroll->setWidget(rightCard);
        inspectorScroll->setMinimumWidth(240);
        splitter->addWidget(inspectorScroll);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 0);
        splitter->setSizes({760, 360});
        editorLayout->addWidget(splitter, 1);

        auto *saveRow = new QHBoxLayout;
        saveMessage_ = new QLabel;
        saveMessage_->setTextFormat(Qt::PlainText);
        saveMessage_->setWordWrap(true);
        saveMessage_->hide();
        retrySave_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти знову", "Retry Save"));
        retrySave_->hide();
        connect(retrySave_, &QPushButton::clicked, this, &LayoutStudioWindow::save);
        saveRow->addWidget(saveMessage_, 1);
        saveRow->addWidget(retrySave_);
        root->addLayout(saveRow);

        statusLbl_ = new QLabel(pt::tr("Зчитування стану KWin…", "Reading KWin state…"));
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setWordWrap(true);
        statusLbl_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        // Connections
        connect(profileList_, &QComboBox::currentIndexChanged, this, [this](int r) {
            if (r >= 0 && r < profiles_.size()) { currentProfile_ = r; bindProfileToCanvas(); }
        });
        connect(desktopBar_, &QTabBar::currentChanged, this, [this](int idx) {
            canvas_->filterDesktop = desktopBar_->tabData(idx).toInt();
            rebuildSlots();
        });
        connect(slotList_, &QComboBox::activated, this, [this](int row) {
            canvas_->selectedIdx = slotList_->itemData(row).toInt();
            syncInspector();
            canvas_->update();
        });
        connect(snapCb, &QCheckBox::toggled, this, [this](bool on) { canvas_->snapGrid = on; });
        connect(canvas_, &LayoutCanvas::selectionChanged, this, [this](int idx) {
            if (slotList_->findData(idx) < 0) rebuildSlots();
            else syncInspector();
        });
        connect(canvas_, &LayoutCanvas::slotsModified, this, [this] {
            persist();
            if (const auto *s = curSlot()) syncGeometry(*s);
        });
        connect(canvas_, &LayoutCanvas::slotDoubleClicked, this, [this] { pickAppForSelected(); });
        connect(pickAppBtn, &QPushButton::clicked, this, [this] { pickAppForSelected(); });

        // Edit only the changed field. Captured rectangles can have sub-percent
        // coordinates and KWin can maximize on just one axis.
        connect(cmdEdit_, &QLineEdit::textEdited, this, [this](const QString &command) {
            curSlot()->command = command.trimmed();
            persist();
        });
        connect(classEdit_, &QLineEdit::textEdited, this, [this](const QString &cls) {
            curSlot()->matchClass = cls.trimmed();
            persist();
        });
        connect(deskCombo_, &QComboBox::activated, this, [this] {
            auto *s = curSlot();
            s->desktop = deskCombo_->currentData().toInt();
            persist();
            if (!canvas_->slotVisibleHere(*s)) desktopBar_->setCurrentIndex(0);
            else canvas_->update();
        });
        connect(monCombo_, &QComboBox::activated, this, [this] {
            curSlot()->output = monCombo_->currentData().toString();
            persist();
        });
        for (auto *spin : {xSpin_, ySpin_, wSpin_, hSpin_}) {
            connect(spin, &QSpinBox::valueChanged, this, [this, spin](int value) {
                auto *s = curSlot();
                const double v = value / 100.0;
                if (spin == xSpin_) s->x = v;
                if (spin == ySpin_) s->y = v;
                if (spin == wSpin_) s->w = v;
                if (spin == hSpin_) s->h = v;
                s->w = qMin(s->w, 1.0 - s->x);
                s->h = qMin(s->h, 1.0 - s->y);
                syncGeometry(*s);
                persist();
                canvas_->update();
            });
        }
        connect(maxCb_, &QCheckBox::clicked, this, [this](bool on) { curSlot()->maxMode = on ? 3 : 0; persist(); });
        connect(fullCb_, &QCheckBox::clicked, this, [this](bool on) { curSlot()->full = on; persist(); });
        connect(topCb_, &QCheckBox::clicked, this, [this](bool on) { curSlot()->keepAbove = on; persist(); });
        connect(launchCb_, &QCheckBox::clicked, this, [this](bool on) { curSlot()->autoLaunch = on; persist(); });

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
            canvas_->selectedIdx = p->slotsList.size() - 1;
            rebuildSlots();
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
            canvas_->selectedIdx = p->slotsList.size() - 1;
            rebuildSlots();
        });
        connect(rmSlotBtn, &QPushButton::clicked, this, [this] {
            auto *p = curProfile();
            if (!p || canvas_->selectedIdx < 0 || canvas_->selectedIdx >= p->slotsList.size()) return;
            if (!confirmEdit(pt::tr("Вилучити вікно", "Remove Window"),
                pt::tr("Вилучити «%1» з профілю? Відкрите вікно не закриється.",
                       "Remove “%1” from the layout? This will not close the open window.").arg(slotList_->currentText()))) return;
            p->slotsList.removeAt(canvas_->selectedIdx);
            persist();
            rebuildSlots();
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
        connect(dupBtn, &QAction::triggered, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            LayoutProfile c = *p;
            c.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
            c.name += pt::tr(" (копія)", " (Copy)");
            c.builtin = false;
            profiles_.append(c);
            persist();
            rebuildProfileList(profiles_.size() - 1);
        });
        connect(renBtn, &QAction::triggered, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            bool ok = false;
            const QString name = QInputDialog::getText(this, pt::tr("Перейменувати профіль", "Rename Layout"),
                                                       pt::tr("Нова назва:", "New name:"), QLineEdit::Normal, p->name, &ok).trimmed();
            if (!ok || name.isEmpty()) return;
            p->name = name;
            persist();
            profileList_->setItemText(currentProfile_, name);
        });
        connect(deleteProfile_, &QAction::triggered, this, [this] {
            const auto *p = curProfile();
            auto prompt = pt::tr("Видалити профіль «%1»? Це не можна скасувати.",
                                 "Delete layout “%1”? This cannot be undone.").arg(p->name);
            if (p->builtin)
                prompt += "\n" + pt::tr("Скорочення для цього профілю більше не працюватиме.",
                                        "The shortcut for this preset will no longer work.");
            if (!confirmEdit(pt::tr("Видалити профіль", "Delete Layout"), prompt)) return;
            profiles_.removeAt(currentProfile_);
            persist();
            rebuildProfileList(qMax(0, currentProfile_ - 1));
        });
        connect(captureBtn, &QPushButton::clicked, this, [this] {
            QDialog dlg(this);
            dlg.setWindowTitle(pt::tr("Захопити відкриті вікна", "Capture Open Windows"));
            auto *dl = new QVBoxLayout(&dlg);
            auto *nameEd = new QLineEdit(pt::tr("Мій простір", "My Workspace"));
            auto *allDeskCb = new QCheckBox(pt::tr("Усі стільниці, включно зі згорнутими вікнами",
                                                   "All desktops, including minimized windows"));
            allDeskCb->setChecked(true);
            auto *label = new QLabel(pt::tr("Назва нового профілю:", "New layout name:"));
            label->setBuddy(nameEd);
            nameEd->selectAll();
            dl->addWidget(label);
            dl->addWidget(nameEd);
            dl->addWidget(allDeskCb);
            auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            dl->addWidget(bb);
            if (dlg.exec() != QDialog::Accepted) return;

            const auto name = nameEd->text().trimmed();
            startBusy(pt::tr("Захоплення вікон…", "Capturing windows…"));
            bridge_.queryEnv([this, name, all = allDeskCb->isChecked()](const KWinEnv &live, const QString &error) {
                if (!endBusy(error)) return;
                canvas_->currentDesktop = live.currentDesktop;
                LayoutProfile np;
                np.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
                np.name = name.isEmpty() ? pt::tr("Робочий простір", "Workspace") : name;
                for (const auto &w : live.windows) {
                    if (all || w.visible) np.slotsList.append(w);
                }
                if (np.slotsList.isEmpty()) {
                    statusLbl_->setText(pt::tr("Не знайдено відкритих вікон.", "No open windows found."));
                    return;
                }
                desktopBar_->setCurrentIndex(0);
                profiles_.append(np);
                persist();
                rebuildProfileList(profiles_.size() - 1);
                statusLbl_->setText(pt::tr("Захоплено вікон: %1", "Captured %1 window(s).").arg(np.slotsList.size()));
            });
        });
        connect(applyBtn_, &QPushButton::clicked, this, [this, editor, captureBtn] {
            if (applying_) {
                applying_->cancel();
                applyBtn_->setEnabled(false);
                statusLbl_->setText(pt::tr("Скасування…", "Canceling…"));
                return;
            }
            if (auto *p = curProfile()) {
                editor->setEnabled(false);
                captureBtn->setEnabled(false);
                applyBtn_->setText(pt::tr("Скасувати", "Cancel"));
                applyBtn_->setIcon(QIcon::fromTheme("process-stop"));
                statusLbl_->setText(pt::tr("Застосування профілю %1…", "Applying layout %1…").arg(p->name));
                applying_ = new RestoreJob(bridge_, *p, [this, editor, captureBtn](bool ok, const QString &message) {
                    applying_ = nullptr;
                    editor->setEnabled(true);
                    applyBtn_->setText(pt::tr("Застосувати", "Apply Layout"));
                    applyBtn_->setIcon(QIcon::fromTheme("dialog-ok-apply"));
                    applyBtn_->setEnabled(true);
                    captureBtn->setEnabled(true);
                    statusLbl_->setText(message.section('\n', 0, 0));
                    if (std::exchange(closeAfterBusy_, false)) {
                        close();
                        return;
                    }
                    if (!ok && message.contains('\n')) {
                        auto *report = new QMessageBox(QMessageBox::Warning,
                            pt::tr("Не вдалося застосувати профіль повністю", "Layout not fully applied"),
                            message.section('\n', 0, 0), QMessageBox::Ok, this);
                        report->setAttribute(Qt::WA_DeleteOnClose);
                        report->setTextFormat(Qt::PlainText);
                        report->setInformativeText(message.section('\n', 1, 1));
                        report->setDetailedText(message);
                        report->open();
                    }
                });
                applying_->placing = [this] {
                    applyBtn_->setEnabled(false);
                    applyBtn_->setText(pt::tr("Застосування…", "Applying…"));
                    applyBtn_->setIcon(QIcon::fromTheme("dialog-ok-apply"));
                    statusLbl_->setText(pt::tr("Розміщення й перевірка вікон…", "Placing and checking windows…"));
                };
                applying_->start();
            }
        });
        connect(expBtn, &QAction::triggered, this, [this] {
            auto *p = curProfile();
            if (!p) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Експортувати профіль", "Export Layout"),
                                                             p->id + ".json", "JSON (*.json)");
            if (dst.isEmpty()) return;
            startBusy(pt::tr("Експорт профілю…", "Exporting layout…"));
            writer_.start([this, dst, profile = *p] {
                const auto error = QFileInfo(dst) == QFileInfo(layoutsStoragePath())
                    ? pt::tr("Не можна замінити файл збережених профілів.", "Cannot overwrite the saved layouts file.")
                    : writeJson(dst, QJsonDocument(profile.toJson()));
                QMetaObject::invokeMethod(this, [this, dst, error] {
                    if (endBusy(error)) statusLbl_->setText(pt::tr("Експортовано: ", "Exported: ") + dst);
                }, Qt::QueuedConnection);
            });
        });
        connect(impBtn, &QAction::triggered, this, [this] {
            const QString src = QFileDialog::getOpenFileName(this, pt::tr("Імпортувати профіль", "Import Layout"), {}, "JSON (*.json)");
            if (src.isEmpty()) return;
            startBusy(pt::tr("Імпорт профілю…", "Importing layout…"));
            writer_.start([this, src] {
                QFile file(src);
                QString error;
                LayoutProfile profile;
                if (!file.open(QIODevice::ReadOnly)) error = file.errorString();
                else {
                    const auto obj = QJsonDocument::fromJson(file.readAll()).object();
                    profile = LayoutProfile::fromJson(obj);
                    if (file.error() != QFileDevice::NoError) error = file.errorString();
                    else if (!obj.value("slots").isArray() || obj.value("slots").toArray().size() != profile.slotsList.size())
                        error = pt::tr("Пошкоджений профіль вікон.", "Invalid layout profile.");
                }
                if (profile.name.trimmed().isEmpty()) profile.name = QFileInfo(src).completeBaseName();
                QMetaObject::invokeMethod(this, [this, p = std::move(profile), error]() mutable {
                    if (!endBusy(error)) return;
                    QStringList commands;
                    for (const auto &s : std::as_const(p.slotsList)) {
                        if (!s.autoLaunch) continue;
                        const auto cmd = s.command.trimmed().isEmpty() ? defaultKnownCommands().value(s.app) : s.command;
                        if (!cmd.isEmpty() && !commands.contains(cmd)) commands << cmd;
                    }
                    if (!commands.isEmpty()) {
                        QMessageBox warning(QMessageBox::Warning, pt::tr("Імпорт профілю", "Import Layout"),
                            pt::tr("Під час застосування профілю можуть виконуватися команди. Імпортуйте його лише з надійного джерела.",
                                   "Applying this layout can run commands. Only import it if you trust the source."),
                            QMessageBox::Cancel, this);
                        warning.setDetailedText(commands.join('\n'));
                        auto *accept = warning.addButton(pt::tr("Імпортувати", "Import"), QMessageBox::AcceptRole);
                        warning.setDefaultButton(QMessageBox::Cancel);
                        warning.exec();
                        if (warning.clickedButton() != accept) {
                            statusLbl_->setText(pt::tr("Імпорт скасовано.", "Import canceled."));
                            return;
                        }
                    }
                    p.id = "user-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
                    p.builtin = false;
                    desktopBar_->setCurrentIndex(0);
                    profiles_.append(p);
                    persist();
                    rebuildProfileList(profiles_.size() - 1);
                    statusLbl_->setText(pt::tr("Імпортовано: ", "Imported: ") + p.name);
                }, Qt::QueuedConnection);
            });
        });

        setEnabled(false);
        bridge_.queryEnv([this](const KWinEnv &env, const QString &error) {
            canvas_->currentDesktop = env.currentDesktop;
            for (int i = 0; i < env.desktopNames.size(); ++i) {
                const auto label = QString("%1. %2").arg(i + 1).arg(env.desktopNames.at(i));
                const int tab = desktopBar_->addTab(label);
                desktopBar_->setTabData(tab, i);
                deskCombo_->addItem(label, i);
            }
            for (const auto &out : env.outputs) monCombo_->addItem(out, out);
            statusLbl_->setText(error.isEmpty()
                ? pt::tr("Готово · стільниць KWin: %1 · моніторів: %2", "Ready · KWin virtual desktops: %1 · monitors: %2")
                    .arg(env.desktopNames.size()).arg(env.outputs.size()) : error);
            rebuildProfileList(0);
            setEnabled(true);
        });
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
    const int rIdx = args.indexOf("--restore");
    QString error;
    auto profiles = loadAllProfiles(error);
    if (!error.isEmpty()) {
        if (pIdx >= 0 || rIdx >= 0) QTextStream(stderr) << error << '\n';
        else QMessageBox::critical(nullptr, pt::tr("Не вдалося відкрити профілі", "Cannot open layouts"), error);
        return 1;
    }
    if (pIdx >= 0 || rIdx >= 0) {
        const auto wanted = args.value((pIdx >= 0 ? pIdx : rIdx) + 1);
        int index = -1;
        if (pIdx >= 0) {
            const int number = wanted.toInt();
            if (number > 4 && number <= profiles.size()) index = number - 1;
            // Deleting a preset must not retarget a global shortcut to another
            // layout, especially an imported one with launch commands.
            const auto id = QStringLiteral("preset-%1").arg(number);
            for (int i = 0; i < profiles.size(); ++i) {
                if (profiles.at(i).builtin && profiles.at(i).id == id) { index = i; break; }
            }
        } else if (!wanted.isEmpty()) {
            for (int i = 0; i < profiles.size(); ++i) {
                const auto &p = profiles.at(i);
                if (p.id == wanted || p.name == wanted) { index = i; break; }
            }
        }
        if (index < 0) {
            QTextStream(stderr) << pt::tr("Профіль не знайдено: %1", "Layout not found: %1").arg(wanted) << '\n';
            return 1;
        }
        auto *job = new RestoreJob(bridge, profiles.at(index), [](bool ok, const QString &message) {
            if (!ok) QTextStream(stderr) << message << '\n';
            QCoreApplication::exit(ok ? 0 : 1);
        });
        QTimer::singleShot(0, job, &RestoreJob::start);
        return app.exec();
    }

    LayoutStudioWindow win(bridge, std::move(profiles));
    win.show();
    return app.exec();
}

#include "main.moc"
