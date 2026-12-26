#include <QDBusConnection>
#include <QDrag>
#include <QEventLoop>
#include <QFileInfo>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <dlfcn.h>
#include <filesystem>
#include <memory>
#include <stdlib.h>
#include <string>

namespace {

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

// Ark can emit both signals inside extractSelectedFilesTo(). Keep this relay
// synchronous and, after a timeout, keep watching the same job until ready().
class ArkExtractWaiter final : public QObject {
    Q_OBJECT
public:
    explicit ArkExtractWaiter(const QString &root, bool hasBusy)
        : dir(root + QStringLiteral("/pt-ark-dnd-XXXXXX")), started(!hasBusy) {
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    }

    QTemporaryDir dir;
    QEventLoop loop;
    QTimer timeout;
    bool started;
    bool completed = false;

public slots:
    void onReady() {
        if (!started) return;
        completed = true;
        if (parent()) {
            // Late result: no URLs were published, so cleanup is now safe.
            dir.setAutoRemove(true);
            deleteLater();
        } else if (loop.isRunning()) {
            loop.quit();
        }
    }
    void onBusy() {
        started = true;
        if (timeout.isActive()) timeout.start(30000);
    }
};

void populateArkDragUrls(QPointer<QDrag> selfGuard, QPointer<QMimeData> data) {
    if (!data || data->hasUrls()) return;
    if (!data->hasFormat(QStringLiteral("application/x-kde-ark-dndextract-path"))) return;
    if (!isEnabled()) return;

    const QString dbusPath = QString::fromUtf8(
        data->data(QStringLiteral("application/x-kde-ark-dndextract-path")));
    if (dbusPath.isEmpty()) return;

    QPointer<QObject> target = QDBusConnection::sessionBus().objectRegisteredAt(dbusPath);
    if (!target || target->thread() != QThread::currentThread()) return;
    // A previous extraction may still issue ready() on this same Part.
    if (target->findChild<ArkExtractWaiter *>(QString(), Qt::FindDirectChildrenOnly)) return;
    const QMetaObject *mo = target->metaObject();
    if (mo->indexOfSignal("ready()") < 0) return;
    const bool hasBusy = mo->indexOfSignal("busy()") >= 0;

    // Drop targets can open the URLs asynchronously, even after Ark exits.
    // Hand published files to the session runtime directory, not a drag FIFO.
    const QString root = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (root.isEmpty()) return;
    auto waiter = std::make_unique<ArkExtractWaiter>(root, hasBusy);
    if (!waiter->dir.isValid()) return;
    if (!QObject::connect(target, SIGNAL(ready()), waiter.get(), SLOT(onReady()), Qt::DirectConnection)) return;
    if (hasBusy && !QObject::connect(target, SIGNAL(busy()), waiter.get(), SLOT(onBusy()), Qt::DirectConnection)) return;
    QObject::connect(target, &QObject::destroyed, &waiter->loop, &QEventLoop::quit);
    QObject::connect(selfGuard, &QObject::destroyed, &waiter->loop, &QEventLoop::quit);
    QObject::connect(data, &QObject::destroyed, &waiter->loop, &QEventLoop::quit);

    QObject *invoker = target.data();
    if (invoker->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") < 0) {
        for (QObject *child : target->children()) {
            if (child && child->metaObject()->indexOfMethod("extractSelectedFilesTo(QString)") >= 0) {
                invoker = child;
                break;
            }
        }
    }

    const QString path = waiter->dir.path();
    if (!QMetaObject::invokeMethod(invoker, "extractSelectedFilesTo", Qt::DirectConnection, Q_ARG(QString, path)))
        return;

    // Preserve the pending mouse release for QDrag::exec(). Password dialogs
    // still process input in their own modal event loop.
    if (!waiter->completed && target && data && selfGuard) {
        waiter->timeout.start(waiter->started ? 30000 : 1500);
        waiter->loop.exec(QEventLoop::ExcludeUserInputEvents);
        waiter->timeout.stop();
    }

    if (!waiter->completed) {
        // Destruction of the Part does not prove that a worker has stopped.
        waiter->dir.setAutoRemove(false);
        if (target) waiter.release()->setParent(target);
        return;
    }
    if (!target || !data || !selfGuard) return;

    // Do not publish a directory that could not be checked in full, or let
    // a drop target traverse links or block on a special file such as a FIFO.
    namespace fs = std::filesystem;
    std::error_code ec;
    QList<QUrl> urls;
    fs::recursive_directory_iterator it(QFileInfo(path).filesystemAbsoluteFilePath(), ec), end;
    for (; it != end; it.increment(ec)) {
        const auto type = it->symlink_status(ec);
        if (ec || (!fs::is_regular_file(type) && !fs::is_directory(type))) return;
        if (it.depth() == 0) urls.append(QUrl::fromLocalFile(QFileInfo(it->path()).filePath()));
    }
    if (ec || urls.isEmpty()) return;

    waiter->dir.setAutoRemove(false);
    data->setUrls(urls);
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

#include "ark_dnd.moc"
