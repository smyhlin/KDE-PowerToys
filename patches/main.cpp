#include <QtWidgets>
#include <algorithm>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "../ui_kit.h"

namespace {

struct KEntry {
    QString file, group, key, onVal;
};

struct PatchDef {
    QString id, icon, reload;
    bool recommended;
    QString badgeUk, badgeEn;
    QString nameUk, nameEn;
    QString sumUk, sumEn;
    QString detUk, detEn;
    QList<KEntry> kentries;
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

const QList<PatchDef> &allPatches() {
    static const QList<PatchDef> list = {
        {
            "ark_dnd", "ark", "", true,
            "Патч Ark", "Ark Patch",
            "Ark: універсальний Drag & Drop (KDE #408233)",
            "Ark: Universal Drag & Drop (KDE #408233)",
            "Дозволяє перетягувати файли з архівів Ark напряму в браузери, Telegram, Kate та будь-які програми.",
            "Drag files directly from Ark archives into browsers, Telegram, Kate, and any app accepting file drops.",
            "Змінює локальну команду запуску Ark і ярлик у меню програм. Перетягнуті файли розпаковуються в тимчасову теку сеансу й можуть залишатися там до виходу із системи.",
            "Changes your local Ark launcher and app menu entry. Dragged files are extracted to the session runtime folder and may remain there until logout.",
            {}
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
                {"klipperrc", "General", "SaveImages", "true"},
                {"klipperrc", "General", "KeepClipboardContents", "true"},
                {"klipperrc", "General", "NoEmptyClipboard", "true"},
                {"klipperrc", "General", "MaxClipItems", "100"},
            }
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
                {"spectaclerc", "General", "clipboardGroup", "PostScreenshotCopyImage"},
                {"spectaclerc", "General", "autoSaveImage", "true"},
                {"spectaclerc", "GuiConfig", "quitAfterSaveCopyExport", "true"},
            }
        },
        {
            "dolphin_power", "system-file-manager", "", true,
            "Dolphin", "Dolphin",
            "Dolphin: вкладки, повний шлях і прев’ю великих файлів",
            "Dolphin: Tabs, Full Path & Large File Thumbnails",
            "Зовнішні теки відкриваються в новій вкладці, видно повний шлях і працюють мініатюри на зовнішніх дисках.",
            "Opens external folders in new tabs, displays full paths, and unlocks thumbnails on external drives.",
            "dolphinrc: OpenExternallyCalledFolderInNewTab=true, RememberOpenedTabs=true, ShowFullPath=true, ShowFullPathInTitlebar=true. kdeglobals: MaximumRemoteSize=52428800.",
            "dolphinrc: OpenExternallyCalledFolderInNewTab=true, RememberOpenedTabs=true, ShowFullPath=true, ShowFullPathInTitlebar=true. kdeglobals: MaximumRemoteSize=52428800.",
            {
                {"dolphinrc", "General", "OpenExternallyCalledFolderInNewTab", "true"},
                {"dolphinrc", "General", "RememberOpenedTabs", "true"},
                {"dolphinrc", "General", "ShowFullPath", "true"},
                {"dolphinrc", "General", "ShowFullPathInTitlebar", "true"},
                {"kdeglobals", "PreviewSettings", "MaximumRemoteSize", "52428800"},
            }
        },
        {
            "kwin_focus", "preferences-system-windows", "kwin", false,
            "KWin", "KWin",
            "KWin: блокування перехоплення фокусу (завжди)",
            "KWin: Block Focus Stealing (Always On)",
            "KWin не вміє визначати текстові поля на Wayland — коли увімкнено, нові вікна та спливаючі діалоги можуть лишатися позаду навіть коли ви не друкуєте.",
            "KWin cannot detect text inputs on Wayland — when enabled, new windows and popups may stay behind even when you are not typing.",
            "FocusStealingPreventionLevel=2 (Medium). Вимкнення відновлює попереднє значення.",
            "FocusStealingPreventionLevel=2 (Medium). Reverting restores the previous value.",
            {{"kwinrc", "Windows", "FocusStealingPreventionLevel", "2"}}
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
            {{"kwinrc", "Windows", "Placement", "Centered"}}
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
            {}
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
            {}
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
                },
            }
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
                {"okularpartrc", "General", "ObeyDRM", "false"},
                {"okularrc", "General", "ShellOpenFileInTabs", "true"},
            }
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
                {"katerc", "General", "Stash new unsaved files", "true"},
                {"katerc", "General", "Stash unsaved file changes", "true"},
            }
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
            {{"mimeapps.list", "Default Applications", "inode/directory", "org.kde.dolphin.desktop"}}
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
            {{"kdeglobals", "KDE", "AnimationDurationFactor", "0.5"}}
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
                {"kwinrc", "Wayland", "EnablePrimarySelection", "false"},
                {"klipperrc", "General", "SaveSelection", "false"},
                {"klipperrc", "General", "SyncClipboards", "false"},
                {"gtk-3.0/settings.ini", "Settings", "gtk-enable-primary-paste", "false"},
                {"gtk-4.0/settings.ini", "Settings", "gtk-enable-primary-paste", "false"},
            }
        },
    };
    return list;
}

// A null value means absent, never an empty string. File snapshots include the
// original bytes and mode so even a non-text Ark wrapper can be restored.
enum class Kind { Key, Block, ArkFile, ArkPreference, PrimaryPaste };
struct Target {
    Kind kind;
    QString name;
    QString group, key;
    QString expected;
};

QString configRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
}

QString statePath() {
    return configRoot() + "/kde-powertoys/patches.json";
}

bool command(const QString &program, const QStringList &args, QString &error, QString *output = nullptr) {
    QProcess proc;
    proc.start(program, args);
    if (!proc.waitForFinished(5000) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode()) {
        const auto detail = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        error = program + ": " + (detail.isEmpty()
            ? (proc.state() == QProcess::NotRunning && proc.exitCode() != 0
                ? pt::tr("Код виходу %1", "Exit code %1").arg(proc.exitCode()) : proc.errorString())
            : detail);
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(1000);
        }
        return false;
    }
    if (output) {
        *output = QString::fromUtf8(proc.readAllStandardOutput());
        if (output->endsWith('\n')) output->chop(1);
    }
    return true;
}

bool readBytes(const QString &path, QByteArray &bytes, QString &error) {
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        bytes = file.readAll();
        if (file.error() == QFileDevice::NoError) return true;
    }
    error = path + ": " + file.errorString();
    return false;
}

bool saveBytes(const QString &path, const QByteArray &bytes, QFile::Permissions mode, QString &error) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        error = pt::tr("Не вдалося створити теку для %1", "Cannot create directory for %1").arg(path);
        return false;
    }
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.setPermissions(mode) &&
        file.write(bytes) == bytes.size() && file.commit()) return true;
    error = path + ": " + file.errorString();
    return false;
}

QJsonObject fileValue(const QByteArray &bytes, QFile::Permissions mode) {
    return {{"data", QString::fromLatin1(bytes.toBase64())}, {"mode", int(mode)}};
}

QByteArray contents(const QJsonValue &value) {
    return QByteArray::fromBase64(value.toObject().value("data").toString().toLatin1());
}

constexpr auto ownerRW = QFile::ReadOwner | QFile::WriteOwner;
constexpr auto normalMode = ownerRW | QFile::ReadGroup | QFile::ReadOther;
constexpr auto executableMode = normalMode | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;
constexpr auto modeMask = executableMode | QFile::WriteGroup | QFile::WriteOther;

QFile::Permissions permissions(const QJsonValue &value) {
    return QFile::Permissions::fromInt(value.toObject().value("mode").toInt(int(normalMode)));
}

QStringList keyArgs(const Target &t) {
    return {"--file", t.name, "--group", t.group, "--key", t.key};
}

const QString primarySchema = QStringLiteral("org.gnome.desktop.interface");
const QString primaryKey = QStringLiteral("gtk-enable-primary-paste");

bool readTarget(const Target &t, QJsonValue &value, QString &error) {
    value = QJsonValue::Null;
    if (t.kind == Kind::Key) {
        const auto missing = QUuid::createUuid().toString();
        QString text;
        if (!command("kreadconfig6", keyArgs(t) << "--default" << missing, error, &text)) return false;
        if (text != missing) value = text;
    } else if (t.kind == Kind::PrimaryPaste) {
        QString text;
        if (!command("dconf", {"read", t.name}, error, &text)) return false;
        if (!text.isEmpty()) value = text;
    } else if (t.kind == Kind::ArkPreference) {
        QSettings s("KDEPowerToys", "kde-powertoys");
        s.setFallbacksEnabled(false);
        if (s.contains(t.name)) value = s.value(t.name).toString();
        if (s.status() != QSettings::NoError) {
            error = s.fileName();
            return false;
        }
    } else {
        const QFileInfo info(t.name);
        if (info.isSymLink() || (info.exists() && !info.isFile())) {
            error = pt::tr("Не звичайний файл: %1", "Not a regular file: %1").arg(t.name);
            return false;
        }
        if (!info.exists()) return true;
        QByteArray bytes;
        if (!readBytes(t.name, bytes, error)) return false;
        value = fileValue(bytes, info.permissions() & modeMask);
    }
    return true;
}

bool writeTarget(const Target &t, const QJsonValue &value, QString &error) {
    if (t.kind == Kind::Key) {
        auto args = keyArgs(t);
        args << "--notify";
        if (value.isNull()) args << "--delete";
        else args << "--" << value.toString();
        return command("kwriteconfig6", args, error);
    }
    if (t.kind == Kind::PrimaryPaste) {
        QStringList args{value.isNull() ? "reset" : "set", primarySchema, primaryKey};
        if (!value.isNull()) args << value.toString();
        return command("gsettings", args, error);
    }
    if (t.kind == Kind::ArkPreference) {
        QSettings s("KDEPowerToys", "kde-powertoys");
        if (value.isNull()) s.remove(t.name);
        else s.setValue(t.name, value.toString());
        s.sync();
        if (s.status() == QSettings::NoError) return true;
        error = s.fileName();
        return false;
    }
    const QFileInfo info(t.name);
    if (info.exists() && !info.isWritable()) {
        error = pt::tr("Файл лише для читання: %1", "Read-only file: %1").arg(t.name);
        return false;
    }
    if (!value.isNull()) return saveBytes(t.name, contents(value), permissions(value), error);
    QFile file(t.name);
    if (file.remove()) return true;
    error = t.name + ": " + file.errorString();
    return false;
}

QList<Target> targets(const PatchDef &patch) {
    QList<Target> result;
    for (const auto &e : patch.kentries)
        result.append(Target{Kind::Key, configRoot() + "/" + e.file, e.group, e.key, e.onVal});
    if (patch.id == "wayland_no_midpaste")
        result.append(Target{Kind::PrimaryPaste, "/org/gnome/desktop/interface/gtk-enable-primary-paste", {}, {}, "false"});
    if (patch.id == "ark_dnd") {
        const auto bin = QDir::homePath() + "/.local/bin/ark";
        const auto desk = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                          + "/applications/org.kde.ark.desktop";
        result.append(Target{Kind::ArkFile, bin, {}, {}, {}});
        result.append(Target{Kind::ArkFile, desk, {}, {}, {}});
        result.append(Target{Kind::ArkPreference, "patches/ark_dnd", {}, {}, "true"});
    }
    auto block = [&](const QString &name, const QString &body) {
        result.append(Target{Kind::Block, configRoot() + "/" + name, {}, {},
                             QString(kManagedStart) + "\n" + body + "\n" + kManagedEnd + "\n"});
    };
    if (patch.id == "portal_everywhere")
        block("environment.d/90-kde-powertoys-portal.conf", "GTK_USE_PORTAL=1");
    if (patch.id == "electron_wayland")
        for (const char *name : {"electron-flags.conf", "code-flags.conf", "chromium-flags.conf"})
            block(name, "--ozone-platform-hint=auto\n--enable-wayland-ime");
    return result;
}

QString arkScript() {
    QString lib = arkLibPath();
    lib.replace('\'', "'\\''");
    return QString(
        "#!/bin/sh\n%1\nLIB='%2'\n"
        "if [ ! -r \"$LIB\" ]; then LIB=\"$HOME/.local/lib/pt-patches/libpt-ark-dnd.so\"; fi\n"
        "if [ ! -r \"$LIB\" ]; then LIB=\"/usr/lib/pt-patches/libpt-ark-dnd.so\"; fi\n"
        "if [ -r \"$LIB\" ]; then\n    export LD_PRELOAD=\"$LIB${LD_PRELOAD:+:$LD_PRELOAD}\"\nfi\n"
        "exec /usr/bin/ark \"$@\"\n").arg(kArkMarker, lib);
}

QString arkExec() {
    QString bin = QDir::homePath() + "/.local/bin/ark";
    bin.replace("\\", "\\\\\\\\").replace("\"", "\\\\\"").replace("$", "\\\\$")
        .replace("`", "\\\\`").replace("%", "%%");
    return "Exec=\"" + bin + "\"";
}

bool arkLaunchesWrapper(const QByteArray &bytes) {
    const auto legacy = "Exec=" + QDir::homePath() + "/.local/bin/ark";
    bool mainEntry = false;
    for (const auto &line : QString::fromUtf8(bytes).split('\n')) {
        if (line.startsWith('[')) mainEntry = line.trimmed() == "[Desktop Entry]";
        if (mainEntry && line.startsWith("Exec=")) {
            const auto exec = arkExec();
            return line == exec || line.startsWith(exec + " ") ||
                   line == legacy || line.startsWith(legacy + " ");
        }
    }
    return false;
}

bool arkDesktop(QJsonValue &value, QString &error) {
    QByteArray bytes;
    if (!readBytes("/usr/share/applications/org.kde.ark.desktop", bytes, error)) return false;
    auto lines = QString::fromUtf8(bytes).split('\n');
    const QRegularExpression exec("^Exec=(?:/usr/bin/)?ark(?=\\s|$)");
    for (auto &line : lines) {
        const auto match = exec.match(line);
        if (match.hasMatch()) {
            line.replace(0, match.capturedLength(), arkExec());
        }
    }
    bytes = lines.join('\n').toUtf8();
    if (!arkLaunchesWrapper(bytes)) {
        error = pt::tr("Не знайдено команду запуску Ark", "Ark launch command not found");
        return false;
    }
    value = fileValue(bytes, normalMode);
    return true;
}

const QStringList devExcludes = {
    ".git", "__pycache__", "node_modules", "node_packages", ".venv", "venv",
    "build", "target", ".cargo", "*.gguf", "*.safetensors", "*.pth", "*.ckpt"
};

bool containsFilter(const QStringList &items, const QString &filter) {
    return std::any_of(items.cbegin(), items.cend(), [&](const QString &s) { return s.trimmed() == filter; });
}

bool desired(const Target &t, const QJsonValue &current, QJsonValue &value, QString &error) {
    if (t.kind == Kind::ArkFile) {
        if (t.name.endsWith(".desktop")) return arkDesktop(value, error);
        if (!QFileInfo(arkLibPath()).isReadable()) {
            error = pt::tr("Недоступна бібліотека: %1", "Library unavailable: %1").arg(arkLibPath());
            return false;
        }
        value = fileValue(arkScript().toUtf8(), executableMode);
    } else if (t.kind == Kind::Block) {
        auto bytes = contents(current);
        const auto block = t.expected.toUtf8();
        if (bytes.contains(kManagedStart) || bytes.contains(kManagedEnd)) {
            if (bytes.count(kManagedStart) != 1 || bytes.count(kManagedEnd) != 1 || !bytes.contains(block)) {
                error = pt::tr("Змінений або неповний блок: %1", "Modified or incomplete block: %1").arg(t.name);
                return false;
            }
            value = current;
            return true;
        }
        if (!bytes.isEmpty() && !bytes.endsWith('\n')) bytes += '\n';
        bytes += block;
        value = fileValue(bytes, permissions(current));
    } else if (t.key == "exclude filters") {
        auto items = (current.toString().isEmpty() ? t.expected : current.toString()).split(',');
        for (const auto &filter : devExcludes)
            if (!containsFilter(items, filter)) items.append(filter);
        value = items.join(',');
    } else {
        value = t.expected;
    }
    return true;
}

QJsonValue restored(const Target &t, const QJsonValue &current, const QJsonObject &record) {
    const auto before = record.value("before");
    const auto after = record.value("after");
    if (current == after) return before;
    // Only remove our additions from lists/files edited after enable.
    if (t.key == "exclude filters" && current.isString()) {
        auto items = current.toString().split(',');
        const auto original = before.toString().split(',');
        const auto added = after.toString().split(',');
        for (const auto &filter : added)
            if (!containsFilter(original, filter)) items.removeOne(filter);
        return items.join(',');
    }
    if (t.kind == Kind::Block && current.isObject()) {
        auto bytes = contents(current);
        const auto block = t.expected.toUtf8();
        const auto pos = bytes.indexOf(block);
        if (pos >= 0 && (pos == 0 || bytes.at(pos - 1) == '\n') && bytes.count(block) == 1) {
            const auto original = contents(before);
            if (!original.isEmpty() && !original.endsWith('\n') && pos == original.size() + 1 &&
                bytes.startsWith(original) && pos + block.size() == bytes.size())
                bytes.remove(pos - 1, block.size() + 1);
            else
                bytes.remove(pos, block.size());
            return fileValue(bytes, permissions(current));
        }
    }
    return current;
}

bool loadState(QJsonObject &state, QString &error) {
    if (!QFileInfo::exists(statePath())) return true;
    QByteArray bytes;
    if (!readBytes(statePath(), bytes, error)) return false;
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        error = pt::tr("Некоректна резервна копія: %1", "Invalid patch backup: %1").arg(statePath());
        return false;
    }
    state = doc.object();
    return true;
}

QString targetId(const Target &t) {
    return t.name + "\n" + t.group + "\n" + t.key;
}

struct Change {
    Target target;
    QJsonValue before, after;
};

bool stage(const PatchDef &patch, bool enable, QJsonObject &state, QList<Change> &changes, QString &error) {
    auto records = state.value(patch.id).toObject();
    if (!enable && records.isEmpty()) return true;
    for (const auto &t : targets(patch)) {
        const auto key = targetId(t);
        const auto old = records.value(key).toObject();
        if (!enable && old.isEmpty()) continue;
        QJsonValue current, next;
        if (!readTarget(t, current, error)) return false;
        // If the user replaced a managed wrapper, keep both their replacement
        // and the pre-install file instead of discarding the only backup.
        if (t.kind == Kind::ArkFile && old.value("before").isObject() &&
            current != old.value("after") && current != old.value("before")) {
            auto backup = t;
            backup.name += ".pre-powertoys";
            QJsonValue existing;
            if (!readTarget(backup, existing, error)) return false;
            if (!existing.isNull() && existing != old.value("before")) {
                error = pt::tr("Резервна копія вже існує: %1", "Backup already exists: %1").arg(backup.name);
                return false;
            }
            if (existing.isNull()) changes.append(Change{backup, existing, old.value("before")});
        }
        if (enable) {
            if (!desired(t, current, next, error)) return false;
            if (current == next) continue;
            // On repair use the user's intervening edits as the new baseline.
            const auto baseline = old.isEmpty() ? current : restored(t, current, old);
            records.insert(key, QJsonObject{{"before", baseline}, {"after", next}});
        } else {
            next = restored(t, current, old);
            records.remove(key);
        }
        if (current != next) changes.append(Change{t, current, next});
    }
    if (records.isEmpty()) state.remove(patch.id);
    else state.insert(patch.id, records);
    return true;
}

bool applyChanges(const QList<Change> &changes, const QJsonObject &original, const QJsonObject &state,
                  bool enable, QString &error) {
    const auto save = [&](const QJsonObject &data) {
        return saveBytes(statePath(), QJsonDocument(data).toJson(QJsonDocument::Compact), ownerRW, error);
    };
    // Persist originals before any writes; keep them until a revert commits.
    if (enable && original != state && !save(state)) return false;
    qsizetype attempted = 0;
    for (const auto &change : changes) {
        QJsonValue actual;
        if (!readTarget(change.target, actual, error) || actual != change.before) {
            if (error.isEmpty()) error = pt::tr("Змінено під час операції", "Changed during operation");
            error.prepend(change.target.name + ": ");
            break;
        }
        ++attempted;
        if (!writeTarget(change.target, change.after, error) ||
            !readTarget(change.target, actual, error) || actual != change.after) {
            if (error.isEmpty()) error = pt::tr("Не вдалося перевірити запис", "Write verification failed");
            error.prepend(change.target.name + ": ");
            break;
        }
    }
    if (error.isEmpty() && (enable || original == state || save(state))) return true;

    const QString cause = error;
    QStringList failures;
    while (attempted) {
        const auto &change = changes.at(--attempted);
        QJsonValue actual;
        error.clear();
        if (readTarget(change.target, actual, error)) {
            if (actual == change.before) continue;
            if (actual == change.after && writeTarget(change.target, change.before, error) &&
                readTarget(change.target, actual, error) && actual == change.before) continue;
        }
        failures << change.target.name + ": " + error;
    }
    if (enable && original != state && failures.isEmpty() && !save(original)) failures << error;
    error = cause;
    if (!failures.isEmpty())
        error += pt::tr("\nНе вдалося відкотити: ", "\nRollback failed: ") + failures.join("; ");
    return false;
}

void reload(const PatchDef &patch, bool enable, QStringList &failures) {
    auto run = [&](const QString &program, const QStringList &args) {
        QString error;
        if (!command(program, args, error)) failures << error;
    };
    if (patch.reload == "kwin" || patch.reload == "plasma") {
        run("dbus-send", {"--session", "--type=signal", "/KGlobalSettings",
                          "org.kde.KGlobalSettings.notifyChange", "int32:3", "int32:0"});
        run("qdbus6", {"org.kde.KWin", "/KWin", "org.kde.KWin.reconfigure"});
    }
    if (patch.reload == "klipper" || patch.id == "wayland_no_midpaste")
        run("qdbus6", {"org.kde.klipper", "/klipper", "org.kde.klipper.klipper.reloadConfig"});
    if (patch.reload == "baloo") run("balooctl6", {"check"});
    if (patch.id == "ark_dnd") run("kbuildsycoca6", {});
    if (patch.id == "wayland_no_midpaste") {
        if (enable) run("wl-copy", {"--primary", "--clear"});
        const auto panel = QCoreApplication::applicationDirPath() + "/kde-powertoys";
        if (!QProcess::startDetached(panel, {"--sync-patches"})) failures << panel;
    }
}

int configure(const QString &id, bool enable, bool batch) {
    QString error;
    QJsonObject original;
    QDir().mkpath(QFileInfo(statePath()).absolutePath());
    QLockFile lock(statePath() + ".lock");
    if (!lock.tryLock())
        error = pt::tr("Сховище патчів зайняте або недоступне", "Patch storage busy or unavailable");
    else loadState(original, error);
    auto state = original;
    QList<Change> changes;
    QList<const PatchDef *> affected;
    bool found = false;
    for (const auto &patch : allPatches()) {
        if (!error.isEmpty()) break;
        if (batch ? (enable && !patch.recommended) : patch.id != id) continue;
        found = true;
        const auto count = changes.size();
        if (!stage(patch, enable, state, changes, error)) {
            error.prepend(patch.id + ": ");
            break;
        }
        if (changes.size() != count || (!batch && (enable || original.contains(id))))
            affected << &patch;
    }
    if (!found && error.isEmpty()) error = pt::tr("Невідомий патч: ", "Unknown patch: ") + id;
    if (!error.isEmpty() || !applyChanges(changes, original, state, enable, error)) {
        QTextStream(stderr) << pt::tr("Помилка конфігурації: ", "Configuration failed: ") << error << '\n';
        return batch ? 1 : 2;
    }
    QStringList failures;
    for (const auto *patch : affected) reload(*patch, enable, failures);
    if (failures.isEmpty()) return 0;
    QTextStream(stderr) << pt::tr("Налаштування збережено. Помилка оновлення: ",
                                   "Configuration saved. Live reload failed: ") << failures.join("; ") << '\n';
    return 3;
}

void inspect(const PatchDef &patch, QJsonObject &object, const QJsonObject &state, QString error) {
    const bool managed = state.contains(patch.id);
    bool any = managed, complete = true;
    for (const auto &t : targets(patch)) {
        QJsonValue current;
        QString issue;
        if (!readTarget(t, current, issue)) {
            if (error.isEmpty()) error = issue;
            complete = false;
            continue;
        }
        if (t.kind == Kind::ArkPreference) {
            complete &= current.isNull() || current.toString() == "true";
        } else if (t.kind == Kind::ArkFile) {
            const auto bytes = contents(current);
            const bool desktop = t.name.endsWith(".desktop");
            const bool matches = desktop
                ? arkLaunchesWrapper(bytes)
                : bytes == arkScript().toUtf8() && QFileInfo(t.name).isExecutable() && QFileInfo(arkLibPath()).isReadable();
            any |= matches || bytes.contains(kArkMarker);
            complete &= matches;
        } else if (t.kind == Kind::Block) {
            const auto bytes = contents(current);
            any |= bytes.contains(kManagedStart) || bytes.contains(kManagedEnd);
            complete &= bytes.count(kManagedStart) == 1 && bytes.count(kManagedEnd) == 1 &&
                        bytes.contains(t.expected.toUtf8());
        } else if (t.key == "exclude filters") {
            const auto items = current.toString().split(',');
            for (const auto &filter : devExcludes) {
                const bool match = containsFilter(items, filter);
                any |= match;
                complete &= match;
            }
        } else {
            const bool matches = current.toString() == t.expected;
            any |= matches;
            complete &= matches;
        }
    }
    object["managed"] = managed;
    object["applied"] = complete && error.isEmpty();
    object["partial"] = any && !complete;
    object["error"] = error;
}

QJsonArray statusJson(const QString &lang) {
    pt::setLangOverride(lang);
    QJsonArray arr;
    QJsonObject state;
    QString error;
    loadState(state, error);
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
        inspect(p, o, state, error);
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
        pt::setLangOverride(lang);
        if (rawArgs.contains("--apply-recommended")) return configure({}, true, true);
        if (rawArgs.contains("--reset-all")) return configure({}, false, true);
        for (int i = 0; i < rawArgs.size(); ++i) {
            if (rawArgs[i] != "--apply" && rawArgs[i] != "--revert") continue;
            if (i + 1 >= rawArgs.size()) {
                QTextStream(stderr) << pt::tr("Не вказано патч для ", "Missing patch id for ") << rawArgs[i] << '\n';
                return 2;
            }
            return configure(rawArgs[i + 1], rawArgs[i] == "--apply", false);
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

    win.setProperty("ptRoot", true);
    auto *refresh = new QToolButton;
    refresh->setIcon(QIcon::fromTheme("view-refresh"));
    refresh->setToolTip(pt::tr("Оновити стан", "Refresh status"));
    refresh->setAccessibleName(refresh->toolTip());
    refresh->setShortcut(QKeySequence::Refresh);
    root->addWidget(pt::makeHeader("configure",
        pt::tr("Системні патчі та твіки Plasma 6", "Plasma 6 System Patches & Tweaks"), {}, {refresh}));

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
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget;
    auto *bl = new QVBoxLayout(body);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(10);

    scroll->verticalScrollBar()->setSingleStep(32);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    struct Row {
        QCheckBox *box;
        QLabel *state;
        QPushButton *undo;
    };
    QHash<QString, Row> rows;
    auto *status = new QLabel;
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);

    // Keep the CLI transaction alive if the user closes the window mid-write.
    QProcess worker;
    app.setQuitOnLastWindowClosed(false);
    QObject::connect(&app, &QGuiApplication::lastWindowClosed, &app, [&] {
        if (worker.state() == QProcess::NotRunning) app.quit();
    });
    QPointer<QWidget> restoreFocus;
    QString result;
    auto start = [&](QStringList args) {
        if (worker.state() != QProcess::NotRunning) return;
        if (!restoreFocus) restoreFocus = win.focusWidget();
        refresh->setEnabled(false);
        recBtn->setEnabled(false);
        rstBtn->setEnabled(false);
        body->setEnabled(false);
        status->setText(pt::tr("Оновлення…", "Updating…"));
        if (!langOverride.isEmpty()) args << "--lang" << langOverride;
        worker.start(QCoreApplication::applicationFilePath(), args);
    };

    for (const auto &p : allPatches()) {
        auto *card = pt::makeCard();
        auto *hl = new QHBoxLayout(card);
        hl->setContentsMargins(12, 10, 12, 10);
        auto *ic = new QLabel;
        ic->setPixmap(QIcon::fromTheme(p.icon, QIcon::fromTheme("configure")).pixmap(26, 26));
        hl->addWidget(ic, 0, Qt::AlignTop);
        auto *col = new QVBoxLayout;
        const QString label = pt::tr(p.nameUk, p.nameEn) + (p.recommended ? (QStringLiteral("  ") + pt::tr("★ Рекомендовано", "★ Recommended")) : "");
        auto *cb = new QCheckBox;
        cb->setAccessibleName(label);
        auto *heading = new QHBoxLayout;
        auto *name = new QLabel(label);
        name->setWordWrap(true);
        heading->addWidget(cb);
        heading->addWidget(name, 1);
        auto *undo = new QPushButton(pt::tr("Відновити", "Revert"));
        undo->setAccessibleName(undo->text() + " · " + pt::tr(p.nameUk, p.nameEn));
        undo->hide();
        heading->addWidget(undo);
        col->addLayout(heading);
        auto bf = cb->font();
        bf.setBold(true);
        name->setFont(bf);
        auto *state = new QLabel;
        state->setWordWrap(true);
        state->setTextFormat(Qt::PlainText);
        col->addWidget(state);
        rows.insert(p.id, Row{cb, state, undo});
        auto *s = new QLabel(pt::tr(p.sumUk, p.sumEn));
        s->setWordWrap(true);
        col->addWidget(s);
        auto *details = new QToolButton;
        details->setAutoRaise(true);
        details->setCheckable(true);
        details->setArrowType(Qt::RightArrow);
        details->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        details->setText(pt::tr("Подробиці", "Details"));
        details->setAccessibleName(details->text() + " · " + pt::tr(p.nameUk, p.nameEn));
        col->addWidget(details, 0, Qt::AlignLeft);
        auto *d = new QLabel(pt::tr(p.detUk, p.detEn));
        d->setTextFormat(Qt::PlainText);
        d->setWordWrap(true);
        d->setProperty("ptMuted", true);
        d->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        d->hide();
        col->addWidget(d);
        QObject::connect(details, &QToolButton::toggled, d, [details, d](bool open) {
            details->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            d->setVisible(open);
        });
        if (p.id == QLatin1String("ark_dnd")) {
            auto *lnk = new QLabel(QStringLiteral("<a href=\"https://bugs.kde.org/show_bug.cgi?id=408233\">KDE #408233</a>"));
            lnk->setOpenExternalLinks(true);
            lnk->setTextFormat(Qt::RichText);
            lnk->setTextInteractionFlags(Qt::TextBrowserInteraction);
            lnk->hide();
            col->addWidget(lnk);
            QObject::connect(details, &QToolButton::toggled, lnk, &QWidget::setVisible);
        }
        hl->addLayout(col, 1);
        bl->addWidget(card);

        QObject::connect(cb, &QCheckBox::clicked, &win, [&, cb, pid = p.id](bool on) {
            cb->setChecked(!on); // Wait for the saved state before showing a change.
            start({on ? "--apply" : "--revert", pid});
        });
        QObject::connect(undo, &QPushButton::clicked, &win, [&, pid = p.id] {
            start({"--revert", pid});
        });
    }
    bl->addStretch();
    scroll->setWidget(body);
    body->setAutoFillBackground(false);
    root->addWidget(scroll, 1);
    root->addWidget(status);
    QObject::connect(refresh, &QToolButton::clicked, &win, [&] {
        result.clear();
        start({"--status"});
    });
    QObject::connect(recBtn, &QPushButton::clicked, &win, [&] {
        QDialog dialog(&win);
        dialog.setWindowTitle(recBtn->text());
        auto *layout = new QVBoxLayout(&dialog);
        auto *prompt = new QLabel(pt::tr("Застосувати ці зміни до налаштувань вашого облікового запису?",
                                         "Apply these changes to your desktop settings?"));
        prompt->setWordWrap(true);
        layout->addWidget(prompt);
        auto *list = new QListWidget;
        list->setAccessibleName(recBtn->text());
        list->setSelectionMode(QAbstractItemView::NoSelection);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setWordWrap(true);
        list->setResizeMode(QListView::Adjust);
        list->setTextElideMode(Qt::ElideNone);
        for (const auto &p : allPatches()) {
            if (!p.recommended) continue;
            auto *entry = new QListWidgetItem(QIcon::fromTheme(p.icon), pt::tr(p.nameUk, p.nameEn), list);
            entry->setToolTip(pt::tr(p.sumUk, p.sumEn));
        }
        layout->addWidget(list);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        auto *apply = buttons->addButton(pt::tr("Застосувати", "Apply"), QDialogButtonBox::AcceptRole);
        apply->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        buttons->button(QDialogButtonBox::Cancel)->setFocus();
        layout->addWidget(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        dialog.resize(qMin(640, win.width()), qMin(520, win.height()));
        if (dialog.exec() == QDialog::Accepted) start({"--apply-recommended"});
    });
    QObject::connect(rstBtn, &QPushButton::clicked, &win, [&] {
        if (QMessageBox::question(&win, pt::tr("Скинути системні твіки", "Reset System Tweaks"),
                pt::tr("Скасувати всі зміни, внесені PowerToys?", "Revert all changes made by PowerToys?"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
            start({"--reset-all"});
    });
    QObject::connect(&worker, &QProcess::errorOccurred, &win, [&](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        if (!win.isVisible()) app.quit();
        status->setText(worker.errorString());
        refresh->setEnabled(true);
        restoreFocus.clear();
    });
    QObject::connect(&worker, &QProcess::finished, &win, [&](int code, QProcess::ExitStatus exit) {
        if (!win.isVisible()) {
            app.quit();
            return;
        }
        const auto message = QString::fromUtf8(worker.readAllStandardError()).trimmed();
        const auto data = worker.readAllStandardOutput();
        const bool ok = exit == QProcess::NormalExit && code == 0;
        const auto failure = message.isEmpty() ? pt::tr("Помилка операції", "Operation failed") : message;
        if (worker.arguments().first() != "--status") {
            result = ok ? pt::tr("Готово", "Done") : failure;
            start({"--status"});
            return;
        }
        refresh->setEnabled(true);
        const auto list = QJsonDocument::fromJson(data).array();
        if (!ok || list.size() != rows.size()) {
            status->setText(result.isEmpty() ? failure : result + "\n" + failure);
            restoreFocus.clear();
            return;
        }
        bool hasManaged = false;
        for (const auto &item : list) {
            const auto obj = item.toObject();
            const auto row = rows.value(obj.value("id").toString());
            if (!row.box) continue;
            const bool applied = obj.value("applied").toBool();
            const bool managed = obj.value("managed").toBool();
            hasManaged |= managed;
            const auto error = obj.value("error").toString();
            row.box->setChecked(applied);
            row.box->setEnabled(error.isEmpty() && (!applied || managed));
            row.undo->setVisible(managed && !applied);
            QString note = error;
            if (note.isEmpty() && obj.value("partial").toBool())
                note = pt::tr("Застосовано частково. Увімкніть, щоб відновити патч.",
                              "Partially applied. Enable to repair this patch.");
            if (applied && !managed)
                note = pt::tr("Уже налаштовано користувачем", "Already configured by the user");
            row.box->setAccessibleDescription(note);
            row.state->setText(note);
            row.state->setVisible(!note.isEmpty());
        }
        body->setEnabled(true);
        recBtn->setEnabled(true);
        rstBtn->setEnabled(hasManaged);
        status->setText(result.isEmpty() ? pt::tr("Готово", "Ready") : result);
        if (restoreFocus && restoreFocus->isVisible() && restoreFocus->isEnabled())
            restoreFocus->setFocus();
        restoreFocus.clear();
    });
    win.show();
    start({"--status"});
    return app.exec();
}
