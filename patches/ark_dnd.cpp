#include <QCoreApplication>
#include <QDBusConnection>
#include <QDir>
#include <QDirIterator>
#include <QDrag>
#include <QEventLoop>
#include <QFileInfo>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <stdlib.h>
#include <string>
#include <vector>

namespace {

std::mutex g_dirsMutex;
std::vector<std::unique_ptr<QTemporaryDir>> g_extractDirs;
bool g_quitHookInstalled = false;
constexpr size_t kMaxRetainedDirs = 5;

void registerExtractDir(std::unique_ptr<QTemporaryDir> dir) {
    if (!dir) return;
    std::lock_guard<std::mutex> lock(g_dirsMutex);
    if (!g_quitHookInstalled && QCoreApplication::instance()) {
        g_quitHookInstalled = true;
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [] {
            std::lock_guard<std::mutex> lk(g_dirsMutex);
            g_extractDirs.clear();
        });
    }
    while (g_extractDirs.size() >= kMaxRetainedDirs) {
        g_extractDirs.erase(g_extractDirs.begin());
    }
    g_extractDirs.push_back(std::move(dir));
}

// Remove ourselves from LD_PRELOAD immediately so child apps launched by Ark
// (Kate, Gwenview, browsers, etc.) never inherit this interposer.
__attribute__((constructor))
void cleanPreloadEnv() {
    const char *env = getenv("LD_PRELOAD");
    if (!env || !*env) return;
    std::string val(env);
    std::string out;
    size_t pos = 0;
    while (pos <= val.size()) {
        size_t next = val.find_first_of(": ", pos);
        if (next == std::string::npos) next = val.size();
        std::string token = val.substr(pos, next - pos);
        if (!token.empty() && token.find("libpt-ark-dnd.so") == std::string::npos) {
            if (!out.empty()) out += ':';
            out += token;
        }
        if (next == val.size()) break;
        pos = next + 1;
    }
    if (out.empty()) unsetenv("LD_PRELOAD");
    else setenv("LD_PRELOAD", out.c_str(), 1);
}

bool isEnabled() {
    QSettings s("KDEPowerToys", "kde-powertoys");
    return s.value("patches/ark_dnd", true).toBool();
}

void populateArkDragUrls(QPointer<QDrag> selfGuard, QPointer<QMimeData> data) {
    if (!data || data->hasUrls()) return;
    if (!data->hasFormat(QStringLiteral("application/x-kde-ark-dndextract-path"))) return;
    if (!isEnabled()) return;

    const QString dbusPath = QString::fromUtf8(
        data->data(QStringLiteral("application/x-kde-ark-dndextract-path")));
    if (dbusPath.isEmpty()) return;

    QPointer<QObject> target = QDBusConnection::sessionBus().objectRegisteredAt(dbusPath);
    if (!target) return;

    auto dir = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/pt-ark-dnd-XXXXXX"));
    if (!dir->isValid()) return;

    QEventLoop loop;
    bool completed = false;
    bool sawBusy = false;
    const QMetaObject *mo = target->metaObject();
    const bool hasReadySignal = (mo->indexOfSignal("ready()") >= 0);
    const bool hasBusySignal = (mo->indexOfSignal("busy()") >= 0);

    QMetaObject::Connection readyConn;
    QMetaObject::Connection busyConn;
    QMetaObject::Connection destroyedConn;

    if (hasReadySignal) {
        readyConn = QObject::connect(target, SIGNAL(ready()), &loop, SLOT(quit()));
    }
    // Use a helper QObject lambda receiver to track completion accurately
    QObject receiver;
    if (hasReadySignal) {
        QObject::connect(target, SIGNAL(ready()), &receiver, SLOT(deleteLater()));
        QObject::connect(&receiver, &QObject::destroyed, &loop, [&] {
            completed = true;
            loop.quit();
        });
    }
    QObject busyTracker;
    if (hasBusySignal) {
        QObject::connect(target, SIGNAL(busy()), &busyTracker, SLOT(deleteLater()));
        QObject::connect(&busyTracker, &QObject::destroyed, &loop, [&] {
            sawBusy = true;
        });
    }
    destroyedConn = QObject::connect(target, &QObject::destroyed, &loop, &QEventLoop::quit);

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

    QObject *invoker = target.data();
    if (invoker->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") < 0) {
        for (QObject *child : target->children()) {
            if (child && child->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") >= 0) {
                invoker = child;
                break;
            }
        }
    }

    // Invoke Ark's public DndExtract slot in-process
    const bool invoked = QMetaObject::invokeMethod(
        invoker, "extractSelectedFilesTo", Qt::DirectConnection, Q_ARG(QString, dir->path()));
    if (!invoked) {
        if (readyConn) QObject::disconnect(readyConn);
        if (destroyedConn) QObject::disconnect(destroyedConn);
        return;
    }

    // If Ark started an asynchronous ExtractJob (it emits busy() then ready()), wait cleanly
    // without ExcludeUserInputEvents so password prompts for encrypted archives remain usable.
    if (!completed && (sawBusy || hasReadySignal || QDir(dir->path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty())) {
        // Give Ark up to 30s (encrypted archives / solid .7z) when ready() signal exists, else short poll
        timeout.start(hasReadySignal ? 30000 : 10000);
        QTimer poll;
        int stableTicks = 0;
        qint64 lastTotalSize = -1;
        if (!hasReadySignal) {
            QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
                if (!target || !data || !selfGuard) { loop.quit(); return; }
                qint64 total = 0;
                int count = 0;
                QDirIterator it(dir->path(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
                while (it.hasNext()) {
                    it.next();
                    total += it.fileInfo().size();
                    ++count;
                }
                if (count > 0 && total == lastTotalSize) {
                    if (++stableTicks >= 4) {
                        completed = true;
                        loop.quit();
                    }
                } else {
                    stableTicks = 0;
                    lastTotalSize = total;
                }
            });
            poll.start(100);
        }
        loop.exec();
        poll.stop();
        timeout.stop();
    }

    if (readyConn) QObject::disconnect(readyConn);
    if (destroyedConn) QObject::disconnect(destroyedConn);

    // If extraction timed out or target/drag died before ready(), keep temp dir alive until quit
    // (never delete out from under a running ExtractJob) and do NOT attach partial files!
    if (!completed || !target || !data || !selfGuard) {
        registerExtractDir(std::move(dir));
        return;
    }

    // Collect extracted entries safely (reject symlinks to prevent link attacks)
    QList<QUrl> urls;
    QDirIterator checkIt(dir->path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                         QDirIterator::Subdirectories);
    while (checkIt.hasNext()) {
        checkIt.next();
        if (checkIt.fileInfo().isSymLink()) {
            registerExtractDir(std::move(dir));
            return;
        }
    }
    const auto topEntries = QDir(dir->path()).entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    for (const auto &info : topEntries) {
        if (info.isSymLink()) {
            registerExtractDir(std::move(dir));
            return;
        }
        urls.append(QUrl::fromLocalFile(info.absoluteFilePath()));
    }
    if (urls.isEmpty()) return;

    data->setUrls(urls);
    registerExtractDir(std::move(dir));
}

} // namespace

// Interpose QDrag::setMimeData(QMimeData *) (Qt6 stable ABI)
extern "C" void _ZN5QDrag11setMimeDataEP9QMimeData(QDrag *self, QMimeData *data) {
    using RealFn = void (*)(QDrag *, QMimeData *);
    static RealFn realFn = reinterpret_cast<RealFn>(dlsym(RTLD_NEXT, "_ZN5QDrag11setMimeDataEP9QMimeData"));
    static thread_local bool inHook = false;
    QPointer<QDrag> selfGuard(self);
    QPointer<QMimeData> dataGuard(data);
    if (!inHook) {
        struct Guard {
            bool &flag;
            explicit Guard(bool &f) : flag(f) { flag = true; }
            ~Guard() { flag = false; }
        } guard(inHook);
        populateArkDragUrls(selfGuard, dataGuard);
    }
    if (realFn && selfGuard) realFn(selfGuard.data(), dataGuard.data());
}
