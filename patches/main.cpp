#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "../ui_kit.h"

namespace {

struct KEntry {
    QString file, group, key, onVal, offVal; // offVal == "__DELETE__" deletes key
};

struct PatchDef {
    QString id, icon, reload;
    bool recommended;
    QString badgeUk, badgeEn;
    QString nameUk, nameEn;
    QString sumUk, sumEn;
    QString detUk, detEn;
    QList<KEntry> kentries;
    QString checkFile, checkGroup, checkKey, checkExpected;
};

constexpr auto kArkMarker = "# Managed by KDE PowerToys (ark_dnd)";
constexpr auto kManagedStart = "# >>> KDE PowerToys managed >>>";
constexpr auto kManagedEnd = "# <<< KDE PowerToys managed <<<";

QString installRoot() {
    return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("..");
}

QString arkLibPath() {
    const QString rel = QDir::cleanPath(installRoot() + "/lib/pt-patches/libpt-ark-dnd.so");
    if (QFileInfo::exists(rel)) return rel;
    const QString loc = QDir::homePath() + "/.local/lib/pt-patches/libpt-ark-dnd.so";
    if (QFileInfo::exists(loc)) return loc;
    return "/usr/lib/pt-patches/libpt-ark-dnd.so";
}

QString kread(const QString &file, const QString &group, const QString &key, const QString &def = {}) {
    QProcess p;
    p.start("kreadconfig6", {"--file", file, "--group", group, "--key", key, "--default", def});
    if (!p.waitForFinished(4000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return def;
    }
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

bool kwrite(const QString &file, const QString &group, const QString &key, const QString &val, QString *errOut = nullptr) {
    QStringList args{"--notify", "--file", file, "--group", group, "--key", key};
    if (val == "__DELETE__") {
        args << "--delete";
    } else {
        if (val == "true" || val == "false") args << "--type" << "bool";
        args << val;
    }
    QProcess p;
    p.start("kwriteconfig6", args);
    if (!p.waitForFinished(4000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (errOut) {
            const QString se = QString::fromUtf8(p.readAllStandardError()).trimmed();
            *errOut = QString("kwriteconfig6 failed (%1/%2/%3): %4")
                          .arg(file, group, key, se.isEmpty() ? p.errorString() : se);
        }
        return false;
    }
    return true;
}

QString shSingleQuote(QString s) {
    s.replace('\'', "'\\''");
    return "'" + s + "'";
}

void reloadSubsystem(const QString &kind) {
    if (kind == "kwin" || kind == "plasma") {
        QProcess::execute("dbus-send", {"--session", "--type=signal", "/KGlobalSettings",
                                        "org.kde.KGlobalSettings.notifyChange", "int32:3", "int32:0"});
        QProcess::execute("qdbus6", {"org.kde.KWin", "/KWin", "org.kde.KWin.reconfigure"});
    } else if (kind == "klipper") {
        QProcess::execute("qdbus6", {"org.kde.klipper", "/klipper", "org.kde.klipper.klipper.reloadConfig"});
    } else if (kind == "baloo") {
        QProcess::startDetached("balooctl6", {"check"});
    }
}

bool readFileText(const QString &path, QString &out) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    out = QString::fromUtf8(f.readAll());
    return true;
}

bool writeFileText(const QString &path, const QString &text, QFile::Permissions perms = {}) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(text.toUtf8());
    if (!f.commit()) return false;
    if (perms != QFile::Permissions{}) QFile::setPermissions(path, perms);
    return true;
}

bool setManagedBlock(const QString &path, const QString &blockBody, bool enable) {
    QString existing;
    readFileText(path, existing);
    const int s = existing.indexOf(kManagedStart);
    const int e = existing.indexOf(kManagedEnd);
    if (s >= 0 && e > s) {
        int endPos = e + int(strlen(kManagedEnd));
        if (endPos < existing.size() && existing[endPos] == '\n') ++endPos;
        existing.remove(s, endPos - s);
    }
    if (!enable) {
        if (existing.trimmed().isEmpty()) {
            QFile::remove(path);
            return true;
        }
        return writeFileText(path, existing);
    }
    if (!existing.isEmpty() && !existing.endsWith('\n')) existing += '\n';
    existing += QString(kManagedStart) + "\n" + blockBody.trimmed() + "\n" + kManagedEnd + "\n";
    return writeFileText(path, existing);
}

bool hasManagedBlock(const QString &path) {
    QString text;
    return readFileText(path, text) && text.contains(kManagedStart);
}

const QList<PatchDef> &allPatches() {
    static const QList<PatchDef> list = {
        {
            "ark_dnd", "ark", "", true,
            "Патч Ark", "Ark Patch",
            "Ark: універсальний Drag & Drop (KDE #408233)",
            "Ark: Universal Drag & Drop (KDE #408233)",
            "Дозволяє перетягувати файли з архівів Ark напряму в браузери, Telegram, Kate та будь-які програми.",
            "Drag files directly from Ark archives into browsers, Telegram, Kate, and any app accepting file drops.",
            "Версійно-незалежний Qt6-хук (libpt-ark-dnd.so): використовує публічний D-Bus API Ark і переживає оновлення.",
            "Version-independent Qt6 hook (libpt-ark-dnd.so): invokes Ark’s public D-Bus API and survives future ark updates.",
            {}, {}, {}, {}, {}
        },
        {
            "klipper_images", "klipper", "klipper", true,
            "Klipper", "Klipper",
            "Klipper: збереження зображень і 100 записів історії",
            "Klipper: Save Images & 100-Item History",
            "Вмикає збереження скопійованих зображень в історії буфера Plasma та розширює ліміт із 20 до 100.",
            "Stores copied images in Plasma’s clipboard history and raises the cap from 20 to 100 items.",
            "klipperrc: SaveImages=true, KeepClipboardContents=true, NoEmptyClipboard=true, MaxClipItems=100.",
            "klipperrc: SaveImages=true, KeepClipboardContents=true, NoEmptyClipboard=true, MaxClipItems=100.",
            {
                {"klipperrc", "General", "SaveImages", "true", "false"},
                {"klipperrc", "General", "KeepClipboardContents", "true", "true"},
                {"klipperrc", "General", "NoEmptyClipboard", "true", "true"},
                {"klipperrc", "General", "MaxClipItems", "100", "20"},
            },
            "klipperrc", "General", "SaveImages", "true"
        },
        {
            "spectacle_instant", "spectacle", "", true,
            "Spectacle", "Spectacle",
            "Spectacle: миттєве копіювання і тихе автозбереження",
            "Spectacle: Instant Copy & Silent Auto-Save",
            "Після скриншота зображення автоматично копіюється в буфер обміну та зберігається без зайвих діалогів.",
            "Automatically copies screenshots to clipboard and saves silently without extra dialogs.",
            "spectaclerc: clipboardGroup=PostScreenshotCopyImage, autoSaveImage=true, quitAfterSaveCopyExport=true.",
            "spectaclerc: clipboardGroup=PostScreenshotCopyImage, autoSaveImage=true, quitAfterSaveCopyExport=true.",
            {
                {"spectaclerc", "General", "clipboardGroup", "PostScreenshotCopyImage", "PostScreenshotDoNothing"},
                {"spectaclerc", "General", "autoSaveImage", "true", "false"},
                {"spectaclerc", "GuiConfig", "quitAfterSaveCopyExport", "true", "false"},
            },
            "spectaclerc", "General", "clipboardGroup", "PostScreenshotCopyImage"
        },
        {
            "dolphin_power", "system-file-manager", "", true,
            "Dolphin", "Dolphin",
            "Dolphin: вкладки, повний шлях і прев’ю великих файлів",
            "Dolphin: Tabs, Full Path & Large File Thumbnails",
            "Зовнішні теки відкриваються в новій вкладці, видно повний шлях і працюють мініатюри на зовнішніх дисках.",
            "Opens external folders in new tabs, displays full paths, and unlocks thumbnails on external drives.",
            "dolphinrc: OpenExternallyCalledFolderInNewTab=true, ShowFullPath=true, ShowFullPathInTitlebar=true, MaximumRemoteSize=52428800.",
            "dolphinrc: OpenExternallyCalledFolderInNewTab=true, ShowFullPath=true, ShowFullPathInTitlebar=true, MaximumRemoteSize=52428800.",
            {
                {"dolphinrc", "General", "OpenExternallyCalledFolderInNewTab", "true", "false"},
                {"dolphinrc", "General", "RememberOpenedTabs", "true", "true"},
                {"dolphinrc", "General", "ShowFullPath", "true", "false"},
                {"dolphinrc", "General", "ShowFullPathInTitlebar", "true", "false"},
                {"kdeglobals", "PreviewSettings", "MaximumRemoteSize", "52428800", "__DELETE__"},
            },
            "dolphinrc", "General", "OpenExternallyCalledFolderInNewTab", "true"
        },
        {
            "kwin_focus", "preferences-system-windows", "kwin", false,
            "KWin", "KWin",
            "KWin: блокування перехоплення фокусу (завжди)",
            "KWin: Block Focus Stealing (Always On)",
            "KWin не вміє визначати текстові поля на Wayland — коли увімкнено, нові вікна та спливаючі діалоги можуть лишатися позаду навіть коли ви не друкуєте.",
            "KWin cannot detect text inputs on Wayland — when enabled, new windows and popups may stay behind even when you are not typing.",
            "Увімк.: FocusStealingPreventionLevel=2 (Medium) · Вимк.: 0 (None, рекомендовано для миттєвого показу вікон) + живий KWin.reconfigure.",
            "On: FocusStealingPreventionLevel=2 (Medium) · Off: 0 (None, recommended so popups/apps always come to front) + live KWin.reconfigure.",
            {{"kwinrc", "Windows", "FocusStealingPreventionLevel", "2", "0"}},
            "kwinrc", "Windows", "FocusStealingPreventionLevel", "2"
        },
        {
            "kwin_center", "window-new", "kwin", true,
            "KWin", "KWin",
            "KWin: нові вікна по центру екрана",
            "KWin: Center New Windows",
            "Нові вікна відкриваються акуратно по центру активного монітора замість випадкового кута.",
            "Places newly opened windows neatly centered on the active monitor.",
            "kwinrc [Windows]: Placement=Centered + живий KWin.reconfigure.",
            "kwinrc [Windows]: Placement=Centered + live KWin.reconfigure.",
            {{"kwinrc", "Windows", "Placement", "Centered", "__DELETE__"}},
            "kwinrc", "Windows", "Placement", "Centered"
        },
        {
            "portal_everywhere", "document-open-folder", "", true,
            "Portal", "Portal",
            "Нативний діалог файлів KDE у GTK / Firefox / Electron",
            "Native KDE File Picker Everywhere (GTK / Portal)",
            "Змушує GTK-програми та браузери використовувати рідний діалог файлів KDE Plasma замість чужого GTK-вікна.",
            "Forces GTK and cross-toolkit apps to use Plasma’s native KDE file picker with Places and previews.",
            "~/.config/environment.d/90-kde-powertoys-portal.conf: GTK_USE_PORTAL=1 (діє після повторного входу).",
            "~/.config/environment.d/90-kde-powertoys-portal.conf: GTK_USE_PORTAL=1 (takes effect on next login).",
            {}, {}, {}, {}, {}
        },
        {
            "electron_wayland", "preferences-desktop-display", "", true,
            "Wayland HiDPI", "Wayland HiDPI",
            "Electron / Chromium: нативний Wayland, чіткий HiDPI та IME",
            "Electron / Chromium: Native Wayland, Crisp HiDPI & IME",
            "Прибирає розмитий XWayland-текст і ламаний ввід у VS Code, Electron і Chromium на Wayland.",
            "Eliminates blurry XWayland text and broken Wayland IME in Electron, Chromium, and VS Code.",
            "Керований блок --ozone-platform-hint=auto --enable-wayland-ime у ~/.config/{electron,code,chromium}-flags.conf.",
            "Managed --ozone-platform-hint=auto --enable-wayland-ime block in ~/.config/{electron,code,chromium}-flags.conf.",
            {}, {}, {}, {}, {}
        },
        {
            "tame_baloo", "edit-find", "baloo", true,
            "Baloo", "Baloo",
            "Baloo: виключити теки розробки (node_modules, .venv, build, .git)",
            "Tame Baloo: Exclude Dev & Model Folders",
            "Забороняє індексатору Baloo навантажувати CPU й SSD на величезних теках розробки та AI-моделях.",
            "Stops KDE’s Baloo indexer from burning CPU/SSD on build artifacts, virtualenvs, and model weights.",
            "baloofilerc [General]: виключення node_modules, .venv, build, target, .cargo, .git, __pycache__, *.gguf, *.safetensors.",
            "baloofilerc [General]: excludes node_modules, .venv, build, target, .cargo, .git, __pycache__, *.gguf, *.safetensors.",
            {
                {"baloofilerc", "General", "exclude filters",
                 "*~,*.part,*.o,*.la,*.lo,*.loT,*.moc,moc_*.cpp,qrc_*.cpp,ui_*.h,cmake_install.cmake,CMakeCache.txt,CTestTestfile.cmake,libtool,config.status,confdefs.h,autom4te,conftest,confstat,Makefile.am,*.gcode,.ninja_deps,.ninja_log,build.ninja,*.csproj,*.m4,*.rej,*.gmo,*.pc,*.omf,*.aux,*.tmp,*.po,*.vm*,*.nvram,*.rcore,*.swp,*.swap,lzo,litmain.sh,*.orig,.histfile.*,.xsession-errors*,*.map,*.so,*.a,*.db,*.qrc,*.ini,*.init,*.img,*.vdi,*.vbox*,vbox.log,*.qcow2,*.vmdk,*.vhd,*.vhdx,*.sql,*.sql.gz,*.ytdl,*.class,*.pyc,*.pyo,*.elc,*.qmlc,*.jsc,*.fastq,*.fq,*.gb,*.fasta,*.fna,*.gbff,*.faa,po,CVS,.svn,.git,_darcs,.bzr,.hg,CMakeFiles,CMakeTmp,CMakeTmpQmake,.moc,.obj,.pch,.uic,.npm,.yarn,.yarn-cache,__pycache__,node_modules,node_packages,nbproject,.venv,venv,build,target,.cargo,*.gguf,*.safetensors,*.pth,*.ckpt",
                 "__DELETE__"},
            },
            "baloofilerc", "General", "exclude filters", ""
        },
        {
            "okular_power", "okular", "", true,
            "Okular", "Okular",
            "Okular: вкладки для PDF та ігнорування DRM-обмежень копіювання",
            "Okular: Open PDFs in Tabs & Ignore Copy-DRM",
            "Відкриває нові PDF у вкладках одного вікна й дозволяє копіювати текст із PDF із забороною копіювання.",
            "Opens PDFs in tabs inside one window and lets you copy text from copy-restricted PDFs.",
            "okularpartrc [General]: ObeyDRM=false; okularrc [General]: ShellOpenFileInTabs=true.",
            "okularpartrc [General]: ObeyDRM=false; okularrc [General]: ShellOpenFileInTabs=true.",
            {
                {"okularpartrc", "General", "ObeyDRM", "false", "true"},
                {"okularrc", "General", "ShellOpenFileInTabs", "true", "false"},
            },
            "okularpartrc", "General", "ObeyDRM", "false"
        },
        {
            "kate_scratchpad", "kate", "", true,
            "Kate", "Kate",
            "Kate: режим чернеток без запитів «Зберегти файл?»",
            "Kate: Crash-Proof Unsaved Scratchpad Mode",
            "Зберігає незбережені вкладки Kate при закритті (як у Notepad++ / VS Code) без набридливих діалогів.",
            "Stashes untitled and unsaved tabs across closes/restarts (like Notepad++ / VS Code) without nag dialogs.",
            "katerc [General]: Stash new unsaved files=true, Stash unsaved file changes=true.",
            "katerc [General]: Stash new unsaved files=true, Stash unsaved file changes=true.",
            {
                {"katerc", "General", "Stash new unsaved files", "true", "false"},
                {"katerc", "General", "Stash unsaved file changes", "true", "false"},
            },
            "katerc", "General", "Stash new unsaved files", "true"
        },
        {
            "mime_repair", "inode-directory", "", true,
            "MIME", "MIME",
            "Ремонт MIME: завжди відкривати теки в Dolphin",
            "MIME Guard: Always Open Folders in Dolphin",
            "Виправляє викрадення асоціації inode/directory (коли теки починають відкриватися у VS Code чи Wine).",
            "Repairs hijacked inode/directory associations when VS Code, Wine, or Flatpaks steal folder opening.",
            "mimeapps.list [Default Applications]: inode/directory=org.kde.dolphin.desktop.",
            "mimeapps.list [Default Applications]: inode/directory=org.kde.dolphin.desktop.",
            {{"mimeapps.list", "Default Applications", "inode/directory", "org.kde.dolphin.desktop", "__DELETE__"}},
            "mimeapps.list", "Default Applications", "inode/directory", "org.kde.dolphin.desktop"
        },
        {
            "kwin_snappy", "preferences-desktop-effects", "plasma", false,
            "Plasma", "Plasma",
            "Plasma: швидші анімації інтерфейсу (×2)",
            "Plasma: Snappier Animations (2×)",
            "Прискорює анімації вікон, меню та Plasma вдвічі — інтерфейс відчувається чуйнішим без втрати плавності.",
            "Makes window, menu, and Plasma animations twice as fast for a snappier feel while staying smooth.",
            "kdeglobals [KDE]: AnimationDurationFactor=0.5 з --notify + KGlobalSettings.notifyChange + KWin.reconfigure.",
            "kdeglobals [KDE]: AnimationDurationFactor=0.5 with --notify + KGlobalSettings.notifyChange + KWin.reconfigure.",
            {{"kdeglobals", "KDE", "AnimationDurationFactor", "0.5", "__DELETE__"}},
            "kdeglobals", "KDE", "AnimationDurationFactor", "0.5"
        },
        {
            "wayland_no_midpaste", "input-mouse", "kwin", false,
            "Wayland", "Wayland",
            "Wayland: вимкнути вставку середньою кнопкою миші",
            "Wayland: Disable Middle-Click Paste",
            "Прибирає випадкову вставку виділеного тексту при натисканні на коліщатко миші — миттєво наживо (Wayland, XWayland, GTK, Klipper) без перелогіну.",
            "Stops accidental primary-selection pasting on middle-click immediately (Wayland, XWayland, GTK, Klipper) — no logout needed.",
            "kwinrc EnablePrimarySelection=false + gtk-3/4 gtk-enable-primary-paste=false + klipperrc SaveSelection=false + живий нейтралізатор у фоні.",
            "kwinrc EnablePrimarySelection=false + gtk-3/4 gtk-enable-primary-paste=false + klipperrc SaveSelection=false + live background neutralizer.",
            {
                {"kwinrc", "Wayland", "EnablePrimarySelection", "false", "true"},
                {"klipperrc", "General", "SaveSelection", "false", "true"},
                {"klipperrc", "General", "SyncClipboards", "false", "false"},
            },
            "kwinrc", "Wayland", "EnablePrimarySelection", "false"
        },
    };
    return list;
}

bool isApplied(const QString &id) {
    if (id == "ark_dnd") {
        QSettings s("KDEPowerToys", "kde-powertoys");
        const bool enabled = s.value("patches/ark_dnd", true).toBool();
        QString txt;
        const QString bin = QDir::homePath() + "/.local/bin/ark";
        return enabled && QFileInfo::exists(arkLibPath()) && QFileInfo(bin).isExecutable() &&
               readFileText(bin, txt) && txt.contains("libpt-ark-dnd.so");
    }
    if (id == "portal_everywhere") {
        return QFileInfo::exists(QDir::homePath() + "/.config/environment.d/90-kde-powertoys-portal.conf");
    }
    if (id == "electron_wayland") {
        return hasManagedBlock(QDir::homePath() + "/.config/electron-flags.conf");
    }
    if (id == "tame_baloo") {
        return kread("baloofilerc", "General", "exclude filters").contains("*.safetensors");
    }
    for (const auto &p : allPatches()) {
        if (p.id == id) {
            return kread(p.checkFile, p.checkGroup, p.checkKey).compare(p.checkExpected, Qt::CaseInsensitive) == 0;
        }
    }
    return false;
}

bool setPatch(const QString &id, bool enable, QString *errOut = nullptr) {
    if (id == "ark_dnd") {
        const QString bin = QDir::homePath() + "/.local/bin/ark";
        const QString desk = QDir::homePath() + "/.local/share/applications/org.kde.ark.desktop";
        if (enable) {
            const QString lib = arkLibPath();
            if (!QFileInfo::exists(lib)) {
                if (errOut) *errOut = "Missing library: " + lib;
                return false;
            }
            const QString script = QString(
                "#!/bin/sh\n%1\nLIB=%2\n"
                "if [ ! -r \"$LIB\" ]; then LIB=\"$HOME/.local/lib/pt-patches/libpt-ark-dnd.so\"; fi\n"
                "if [ ! -r \"$LIB\" ]; then LIB=\"/usr/lib/pt-patches/libpt-ark-dnd.so\"; fi\n"
                "if [ -r \"$LIB\" ]; then\n    export LD_PRELOAD=\"$LIB${LD_PRELOAD:+:$LD_PRELOAD}\"\nfi\n"
                "exec /usr/bin/ark \"$@\"\n").arg(kArkMarker, shSingleQuote(lib));
            if (!writeFileText(bin, script,
                               QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                               QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther)) {
                if (errOut) *errOut = "Cannot write " + bin;
                return false;
            }
            const QString quotedBin = bin.contains(' ') ? ('"' + bin + '"') : bin;
            QString sysDesk;
            if (readFileText("/usr/share/applications/org.kde.ark.desktop", sysDesk)) {
                QStringList outLines;
                for (auto line : sysDesk.split('\n')) {
                    if (line.startsWith("Exec=/usr/bin/ark")) line.replace(0, 17, "Exec=" + quotedBin);
                    else if (line.startsWith("Exec=ark")) line.replace(0, 8, "Exec=" + quotedBin);
                    outLines << line;
                }
                if (!writeFileText(desk, outLines.join('\n'))) {
                    if (errOut) *errOut = "Cannot write " + desk;
                    return false;
                }
                QProcess::startDetached("kbuildsycoca6", {});
            }
        } else {
            QString txt;
            if (readFileText(bin, txt) && txt.contains(kArkMarker)) {
                QFile::remove(bin);
            }
            QString dtxt;
            if (readFileText(desk, dtxt) && dtxt.contains(bin)) {
                QFile::remove(desk);
                QProcess::startDetached("kbuildsycoca6", {});
            }
        }
        QSettings s("KDEPowerToys", "kde-powertoys");
        s.setValue("patches/ark_dnd", enable);
        s.sync();
        return true;
    }
    if (id == "portal_everywhere") {
        const QString p = QDir::homePath() + "/.config/environment.d/90-kde-powertoys-portal.conf";
        if (enable) return writeFileText(p, QString(kManagedStart) + "\nGTK_USE_PORTAL=1\n" + kManagedEnd + "\n");
        QFile::remove(p);
        return true;
    }
    if (id == "electron_wayland") {
        const QString flags = "--ozone-platform-hint=auto\n--enable-wayland-ime";
        bool ok = true;
        for (const char *name : {"electron-flags.conf", "code-flags.conf", "chromium-flags.conf"}) {
            ok = setManagedBlock(QDir::homePath() + "/.config/" + name, flags, enable) && ok;
        }
        return ok;
    }
    if (id == "tame_baloo") {
        const QStringList devExcludes = {
            ".git", "__pycache__", "node_modules", "node_packages", ".venv", "venv",
            "build", "target", ".cargo", "*.gguf", "*.safetensors", "*.pth", "*.ckpt"
        };
        // Clean up any legacy [Basic Settings] key from older versions
        kwrite("baloofilerc", "Basic Settings", "exclude filters", "__DELETE__");
        const QString current = kread("baloofilerc", "General", "exclude filters");
        QStringList items = current.split(',', Qt::SkipEmptyParts);
        for (auto &it : items) it = it.trimmed();
        if (enable) {
            if (items.isEmpty()) {
                // Start from KDE Baloo defaults + dev/model excludes
                for (const auto &p : allPatches()) {
                    if (p.id == "tame_baloo" && !p.kentries.isEmpty()) {
                        items = p.kentries.first().onVal.split(',', Qt::SkipEmptyParts);
                        break;
                    }
                }
            }
            for (const QString &ex : devExcludes) {
                if (!items.contains(ex)) items << ex;
            }
            if (!kwrite("baloofilerc", "General", "exclude filters", items.join(','), errOut)) return false;
        } else {
            for (const QString &ex : devExcludes) items.removeAll(ex);
            const QString val = items.isEmpty() ? QStringLiteral("__DELETE__") : items.join(',');
            if (!kwrite("baloofilerc", "General", "exclude filters", val, errOut)) return false;
        }
        reloadSubsystem("baloo");
        return true;
    }
    if (id == "wayland_no_midpaste") {
        if (!kwrite("kwinrc", "Wayland", "EnablePrimarySelection", enable ? "false" : "true", errOut)) return false;
        if (!kwrite("klipperrc", "General", "SaveSelection", enable ? "false" : "true", errOut)) return false;
        kwrite("klipperrc", "General", "SyncClipboards", "false");
        // Clean up legacy Plasma 5 key if written by older PowerToys version
        kwrite("klipperrc", "General", "IgnoreSelection", "__DELETE__");
        for (const char *ver : {"gtk-3.0", "gtk-4.0"}) {
            const QString iniPath = QDir::homePath() + QString("/.config/%1/settings.ini").arg(ver);
            QString text;
            readFileText(iniPath, text);
            QStringList lines = text.isEmpty() ? QStringList{} : text.split('\n');
            bool inSettings = false, hasSettings = false, replaced = false;
            int insertIdx = -1;
            for (int i = 0; i < lines.size(); ++i) {
                const QString trLine = lines[i].trimmed();
                if (trLine.startsWith('[') && trLine.endsWith(']')) {
                    if (inSettings && !replaced && insertIdx < 0) insertIdx = i;
                    inSettings = (trLine == "[Settings]");
                    if (inSettings) hasSettings = true;
                    continue;
                }
                if (inSettings && trLine.contains('=')) {
                    const QString keyName = trLine.section('=', 0, 0).trimmed();
                    if (keyName == QLatin1String("gtk-enable-primary-paste")) {
                        lines[i] = QString("gtk-enable-primary-paste=%1").arg(enable ? "false" : "true");
                        replaced = true;
                    }
                }
            }
            const QString kv = QString("gtk-enable-primary-paste=%1").arg(enable ? "false" : "true");
            if (!replaced) {
                if (!hasSettings) {
                    lines << "[Settings]" << kv;
                } else if (insertIdx >= 0) {
                    lines.insert(insertIdx, kv);
                } else {
                    lines << kv;
                }
            }
            if (!writeFileText(iniPath, lines.join('\n').trimmed() + "\n")) {
                if (errOut) *errOut = "Cannot write " + iniPath;
                return false;
            }
        }
        QProcess::execute("gsettings", {"set", "org.gnome.desktop.interface", "gtk-enable-primary-paste",
                                        enable ? "false" : "true"});
        if (enable) {
            QProcess::execute("wl-copy", {"--primary", "--clear"});
        }
        reloadSubsystem("klipper");
        reloadSubsystem("kwin");
        const QString panelBin = QCoreApplication::applicationDirPath() + "/kde-powertoys";
        if (QFileInfo::exists(panelBin)) {
            QProcess::startDetached(panelBin, {"--sync-patches"});
        }
        return true;
    }
    for (const auto &p : allPatches()) {
        if (p.id != id) continue;
        for (const auto &e : p.kentries) {
            if (!kwrite(e.file, e.group, e.key, enable ? e.onVal : e.offVal, errOut)) return false;
        }
        reloadSubsystem(p.reload);
        return true;
    }
    if (errOut) *errOut = "Unknown patch: " + id;
    return false;
}

QJsonArray statusJson(const QString &lang) {
    pt::setLangOverride(lang);
    QJsonArray arr;
    for (const auto &p : allPatches()) {
        QJsonObject o;
        o["id"] = p.id;
        o["icon"] = p.icon;
        o["recommended"] = p.recommended;
        o["badge"] = pt::tr(p.badgeUk, p.badgeEn);
        o["name"] = pt::tr(p.nameUk, p.nameEn);
        o["summary"] = pt::tr(p.sumUk, p.sumEn);
        o["detail"] = pt::tr(p.detUk, p.detEn);
        if (p.id == QLatin1String("ark_dnd"))
            o["url"] = QStringLiteral("https://bugs.kde.org/show_bug.cgi?id=408233");
        o["applied"] = isApplied(p.id);
        arr.append(o);
    }
    return arr;
}

} // namespace

int main(int argc, char **argv) {
    // Handle pure CLI flags fast without even needing a display server
    QStringList rawArgs;
    for (int i = 1; i < argc; ++i) rawArgs << QString::fromLocal8Bit(argv[i]);
    QString langOverride;
    for (int i = 0; i + 1 < rawArgs.size(); ++i) {
        if (rawArgs[i] == "--lang") langOverride = rawArgs[i + 1];
    }
    const bool cliMode = rawArgs.contains("--status") || rawArgs.contains("--apply") ||
                         rawArgs.contains("--revert") || rawArgs.contains("--apply-recommended") ||
                         rawArgs.contains("--reset-all");
    if (cliMode) {
        QCoreApplication app(argc, argv);
        const QString normOv = pt::normalizeLangCode(langOverride);
        const QString lang = normOv.isEmpty() ? pt::resolvedLang() : normOv;
        if (rawArgs.contains("--status")) {
            QTextStream(stdout) << QString::fromUtf8(QJsonDocument(statusJson(lang)).toJson(QJsonDocument::Compact)) << "\n";
            return 0;
        }
        QString err;
        if (rawArgs.contains("--apply-recommended")) {
            for (const auto &p : allPatches())
                if (p.recommended && !setPatch(p.id, true, &err)) {
                    QTextStream(stderr) << err << "\n";
                    return 1;
                }
            return 0;
        }
        if (rawArgs.contains("--reset-all")) {
            bool ok = true;
            for (const auto &p : allPatches()) {
                if (!setPatch(p.id, false, &err)) {
                    QTextStream(stderr) << err << "\n";
                    ok = false;
                }
            }
            return ok ? 0 : 1;
        }
        for (int i = 0; i < rawArgs.size(); ++i) {
            if (rawArgs[i] == "--apply" || rawArgs[i] == "--revert") {
                if (i + 1 >= rawArgs.size()) {
                    QTextStream(stderr) << "Missing patch id for " << rawArgs[i] << "\n";
                    return 2;
                }
                if (!setPatch(rawArgs[i + 1], rawArgs[i] == "--apply", &err)) {
                    QTextStream(stderr) << err << "\n";
                    return 2;
                }
                return 0;
            }
        }
        return 2;
    }

    QApplication app(argc, argv);
    app.setApplicationName("pt-patches");
    app.setDesktopFileName("local.kde-powertoys");
    app.setWindowIcon(QIcon::fromTheme("configure"));
    pt::applyModernStyle(app);
    if (!langOverride.isEmpty()) pt::setLangOverride(langOverride);

    QWidget win;
    win.setWindowTitle(pt::tr("Системні патчі та твіки Plasma 6 · KDE PowerToys",
                              "Plasma 6 System Patches & Tweaks · KDE PowerToys"));
    win.resize(760, 640);
    auto *root = new QVBoxLayout(&win);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(12);

    auto *title = new QLabel(pt::tr("Системні патчі та твіки Plasma 6", "Plasma 6 System Patches & Tweaks"));
    auto tf = title->font();
    tf.setPointSize(15);
    tf.setBold(true);
    title->setFont(tf);
    root->addWidget(title);

    auto *bar = new QHBoxLayout;
    auto *recBtn = new QPushButton(QIcon::fromTheme("dialog-ok-apply"),
                                   pt::tr("Застосувати рекомендовані", "Apply Recommended"));
    auto *rstBtn = new QPushButton(QIcon::fromTheme("edit-undo"),
                                   pt::tr("Скинути всі", "Reset All"));
    bar->addWidget(recBtn);
    bar->addWidget(rstBtn);
    bar->addStretch();
    root->addLayout(bar);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget;
    auto *bl = new QVBoxLayout(body);
    bl->setSpacing(10);

    QHash<QString, QCheckBox *> boxes;
    auto *status = new QLabel(pt::tr("Готово", "Ready"));

    for (const auto &p : allPatches()) {
        auto *card = new QFrame;
        card->setFrameShape(QFrame::StyledPanel);
        auto *hl = new QHBoxLayout(card);
        hl->setContentsMargins(12, 10, 12, 10);
        auto *ic = new QLabel;
        ic->setPixmap(QIcon::fromTheme(p.icon, QIcon::fromTheme("configure")).pixmap(26, 26));
        hl->addWidget(ic, 0, Qt::AlignTop);
        auto *col = new QVBoxLayout;
        const QString label = pt::tr(p.nameUk, p.nameEn) + (p.recommended ? (QStringLiteral("  ") + pt::tr("★ Рекомендовано", "★ Recommended")) : "");
        auto *cb = new QCheckBox(label);
        auto bf = cb->font();
        bf.setBold(true);
        cb->setFont(bf);
        cb->setChecked(isApplied(p.id));
        boxes.insert(p.id, cb);
        col->addWidget(cb);
        auto *s = new QLabel(pt::tr(p.sumUk, p.sumEn));
        s->setWordWrap(true);
        col->addWidget(s);
        auto *d = new QLabel(pt::tr(p.detUk, p.detEn));
        d->setWordWrap(true);
        d->setEnabled(false);
        col->addWidget(d);
        if (p.id == QLatin1String("ark_dnd")) {
            auto *lnk = new QLabel(QStringLiteral("<a href=\"https://bugs.kde.org/show_bug.cgi?id=408233\">https://bugs.kde.org/show_bug.cgi?id=408233</a>"));
            lnk->setOpenExternalLinks(true);
            lnk->setTextFormat(Qt::RichText);
            lnk->setTextInteractionFlags(Qt::TextBrowserInteraction);
            col->addWidget(lnk);
        }
        hl->addLayout(col, 1);
        bl->addWidget(card);

        QObject::connect(cb, &QCheckBox::toggled, &win, [pid = p.id, status, cb](bool on) {
            QString err;
            if (!setPatch(pid, on, &err)) {
                QMessageBox::warning(nullptr, "KDE PowerToys", err);
                cb->blockSignals(true);
                cb->setChecked(!on);
                cb->blockSignals(false);
                return;
            }
            status->setText(pid + " → " + (on ? "ON" : "OFF"));
        });
    }
    bl->addStretch();
    scroll->setWidget(body);
    root->addWidget(scroll, 1);
    root->addWidget(status);

    auto refresh = [&] {
        for (auto it = boxes.begin(); it != boxes.end(); ++it) {
            it.value()->blockSignals(true);
            it.value()->setChecked(isApplied(it.key()));
            it.value()->blockSignals(false);
        }
    };
    QObject::connect(recBtn, &QPushButton::clicked, &win, [&] {
        QStringList errs;
        for (const auto &p : allPatches()) {
            QString e;
            if (p.recommended && !setPatch(p.id, true, &e)) errs << e;
        }
        refresh();
        if (!errs.isEmpty()) QMessageBox::warning(&win, "KDE PowerToys", errs.join('\n'));
        status->setText(errs.isEmpty()
                            ? pt::tr("Рекомендовані патчі застосовано.", "Recommended patches applied.")
                            : pt::tr("Застосовано з помилками: %1", "Applied with %1 error(s).").arg(errs.size()));
    });
    QObject::connect(rstBtn, &QPushButton::clicked, &win, [&] {
        QStringList errs;
        for (const auto &p : allPatches()) {
            QString e;
            if (!setPatch(p.id, false, &e)) errs << e;
        }
        refresh();
        if (!errs.isEmpty()) QMessageBox::warning(&win, "KDE PowerToys", errs.join('\n'));
        status->setText(errs.isEmpty()
                            ? pt::tr("Усі твіки скинуто.", "All tweaks reset.")
                            : pt::tr("Скинуто з помилками: %1", "Reset with %1 error(s).").arg(errs.size()));
    });

    win.show();
    return app.exec();
}
