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

void populateArkDragUrls(QMimeData *data) {
    if (!data || data->hasUrls()) return;
    if (!data->hasFormat(QStringLiteral("application/x-kde-ark-dndextract-path"))) return;
    if (!isEnabled()) return;

    const QString dbusPath = QString::fromUtf8(
        data->data(QStringLiteral("application/x-kde-ark-dndextract-path")));
    if (dbusPath.isEmpty()) return;

    QObject *target = QDBusConnection::sessionBus().objectRegisteredAt(dbusPath);
    if (!target) return;

    // Avoid re-entrancy if Ark is currently busy
    bool busy = false;
    if (target->metaObject()->indexOfMethod("isBusy()") >= 0) {
        QMetaObject::invokeMethod(target, "isBusy", Qt::DirectConnection, Q_RETURN_ARG(bool, busy));
        if (busy) return;
    }

    auto dir = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/pt-ark-dnd-XXXXXX"));
    if (!dir->isValid()) return;

    QEventLoop loop;
    bool finished = false;
    const QMetaObject *mo = target->metaObject();
    QMetaObject::Connection readyConn;
    if (mo->indexOfSignal("ready()") >= 0) {
        readyConn = QObject::connect(target, SIGNAL(ready()), &loop, SLOT(quit()));
    }
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

    QObject *invoker = target;
    if (invoker->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") < 0) {
        for (QObject *child : target->children()) {
            if (child->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") >= 0) {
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
        return;
    }

    // If Ark started an asynchronous ExtractJob (it emits busy() / isBusy() == true),
    // wait for ready() signal with a safe fallback timer.
    bool stillBusy = false;
    if (mo->indexOfMethod("isBusy()") >= 0) {
        QMetaObject::invokeMethod(target, "isBusy", Qt::DirectConnection, Q_RETURN_ARG(bool, stillBusy));
    }
    if (stillBusy || QDir(dir->path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty()) {
        timeout.start(10000);
        // Also poll briefly in case a version of Ark doesn't emit ready() on DndExtract
        QTimer poll;
        int stableTicks = 0;
        qint64 lastTotalSize = -1;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (mo->indexOfMethod("isBusy()") >= 0) {
                bool b = false;
                QMetaObject::invokeMethod(target, "isBusy", Qt::DirectConnection, Q_RETURN_ARG(bool, b));
                if (!b && !QDir(dir->path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty()) {
                    finished = true;
                    loop.quit();
                    return;
                }
            } else {
                qint64 total = 0;
                int count = 0;
                QDirIterator it(dir->path(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
                while (it.hasNext()) {
                    it.next();
                    total += it.fileInfo().size();
                    ++count;
                }
                if (count > 0 && total == lastTotalSize) {
                    if (++stableTicks >= 2) {
                        finished = true;
                        loop.quit();
                        return;
                    }
                } else {
                    stableTicks = 0;
                    lastTotalSize = total;
                }
            }
        });
        poll.start(80);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        poll.stop();
        timeout.stop();
        (void)finished;
    }
    if (readyConn) QObject::disconnect(readyConn);

    // Collect extracted entries safely (reject symlinks to prevent link attacks)
    QList<QUrl> urls;
    QDirIterator checkIt(dir->path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                         QDirIterator::Subdirectories);
    while (checkIt.hasNext()) {
        checkIt.next();
        if (checkIt.fileInfo().isSymLink()) return;
    }
    const auto topEntries = QDir(dir->path()).entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    for (const auto &info : topEntries) {
        if (info.isSymLink()) return;
        urls.append(QUrl::fromLocalFile(info.absoluteFilePath()));
    }
    if (urls.isEmpty()) return;

    data->setUrls(urls);
    std::lock_guard<std::mutex> lock(g_dirsMutex);
    g_extractDirs.push_back(std::move(dir));
}

} // namespace

// Interpose QDrag::setMimeData(QMimeData *) (Qt6 stable ABI)
extern "C" void _ZN5QDrag11setMimeDataEP9QMimeData(QDrag *self, QMimeData *data) {
    using RealFn = void (*)(QDrag *, QMimeData *);
    static RealFn realFn = reinterpret_cast<RealFn>(dlsym(RTLD_NEXT, "_ZN5QDrag11setMimeDataEP9QMimeData"));
    static thread_local bool inHook = false;
    if (!inHook) {
        inHook = true;
        populateArkDragUrls(data);
        inHook = false;
    }
    if (realFn) realFn(self, data);
}
