#include <KFileItem>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QDrag>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGenericPlugin>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QGraphicsWidget>
#include <QImageWriter>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPointer>
#include <QProcess>
#include <QPromise>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThreadPool>
#include <QTimer>
#include <QToolTip>
#include <cerrno>
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <memory>
#include <system_error>
#include <unistd.h>
#include "../theme_i18n.h"

// Dolphin exports these methods but ships no view development headers. Resolve
// only in the host process, so a missing export disables just that gesture.
namespace Dolphin {
template<class T> T resolve(const char *name) { return reinterpret_cast<T>(dlsym(RTLD_DEFAULT, name)); }
const auto selected = resolve<KFileItemList (*)(const QWidget *)>("_ZNK11DolphinView13selectedItemsEv");
const auto folder = resolve<QUrl (*)(const QWidget *)>("_ZNK11DolphinView3urlEv");
const auto index = resolve<int (*)(const QGraphicsWidget *)>("_ZNK15KItemListWidget5indexEv");
const auto model = resolve<const QObject *(*)(const QGraphicsWidget *)>("_ZNK13KItemListView5modelEv");
const auto url = resolve<QUrl (*)(const QObject *, int)>("_ZNK14KFileItemModel3urlEi");
}

struct PasteResult {
    QString name;
    QString error;
};

static PasteResult savePng(const QImage &image, const QDir &dir, const QString &base) {
    QTemporaryFile file(dir.filePath(".pt-clipboard-XXXXXX"));
    if (!file.open()) return {{}, file.errorString()};
    {
        QImageWriter writer(&file, "PNG");
        if (!writer.write(image)) return {{}, writer.errorString()};
    }
    if (!file.flush()) return {{}, file.errorString()};
    const auto source = QFile::encodeName(file.fileName());
    if (source.isEmpty()) return {{}, file.errorString()};
    file.close();
    if (file.error() != QFileDevice::NoError) return {{}, file.errorString()};

    // Publish only complete files. Neither operation replaces an existing
    // destination, even if another paste wins the race or a symlink dangles.
    for (quint64 i = 1; ; ++i) {
        const auto name = i == 1 ? base + ".png" : QString("%1-%2.png").arg(base).arg(i);
        const auto dest = QFile::encodeName(dir.filePath(name));
#ifdef RENAME_NOREPLACE
        if (::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, dest.constData(), RENAME_NOREPLACE) == 0) {
            file.setAutoRemove(false);
            return {name, {}};
        }
        if (errno == EEXIST) continue;
        if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
            return {{}, QString::fromLocal8Bit(std::generic_category().message(errno).c_str())};
#endif
        if (::link(source.constData(), dest.constData()) == 0) return {name, {}};
        if (errno != EEXIST)
            return {{}, QString::fromLocal8Bit(std::generic_category().message(errno).c_str())};
    }
}

class Hooks final : public QObject {
    QSettings settings{"KDEPowerToys", "kde-powertoys"};
    const QString bin;
    const bool gwenview;
    QPointer<QWidget> viewport;
    QPointer<QLabel> overlay;
    QPointer<QGraphicsWidget> hovered;
    QProcess job;
    QTimer delay, jobTimeout;
    QString movie, running;
    QPoint hoverPos;
    double duration = 0;
    int percent = 0, requested = -1;
    quint64 generation = 0, jobGen = 0;
    bool probing = false;
    bool handlingShortcut = false;

    bool enabled(const QString &key) const {
        return settings.value("dolphin/enabled", true).toBool() && settings.value("dolphin/" + key, true).toBool();
    }
    void clear() {
        ++generation;
        delay.stop();
        jobTimeout.stop();
        if (overlay) overlay->hide();
        hovered.clear();
        movie.clear();
        duration = 0;
        requested = -1;
        if (job.state() != QProcess::NotRunning) job.kill();
    }
    void render() {
        if (!hovered || !viewport || movie.isEmpty() || job.state() != QProcess::NotRunning) return;
        running = movie;
        jobGen = generation;
        probing = duration == 0;
        if (!probing && requested == percent) return;
        jobTimeout.start(10000);
        if (probing) {
            job.start("ffprobe", {"-v", "error", "-protocol_whitelist", "file", "-show_entries", "format=duration", "-of", "csv=p=0", movie});
        } else {
            requested = percent;
            job.start("ffmpeg", {"-nostdin", "-v", "error", "-protocol_whitelist", "file", "-ss", QString::number(duration * percent / 100), "-threads", "2", "-i", movie, "-map", "0:V:0", "-frames:v", "1", "-vf", "scale=320:180:force_original_aspect_ratio=decrease", "-f", "image2pipe", "-c:v", "png", "-"});
        }
    }
    bool currentJob() {
        if (!hovered || !viewport || movie.isEmpty()) return false;
        if (jobGen == generation && running == movie) return true;
        // A previous process may have been stopping when the hover timer fired.
        if (!delay.isActive()) delay.start(0);
        return false;
    }
    void previewFailed(const QString &message) {
        movie.clear();
        if (overlay) overlay->hide();
        QToolTip::showText(viewport->mapToGlobal(hoverPos), message, viewport);
    }
    void complete(int code, QProcess::ExitStatus status) {
        jobTimeout.stop();
        const auto output = job.readAllStandardOutput();
        if (!currentJob()) return;
        const bool ok = status == QProcess::NormalExit && code == 0;
        if (probing) {
            duration = ok ? output.trimmed().toDouble() : 0;
            if (duration > 0 && qIsFinite(duration)) delay.start(0);
            else previewFailed(pt::tr("ffprobe не визначив тривалість. Перевірте доступ до файлу та формат відео.",
                                      "ffprobe could not read the duration. Check file permissions and video format."));
            return;
        }
        QPixmap frame;
        if (ok && frame.loadFromData(output, "PNG")) {
            if (!overlay || overlay->parentWidget() != viewport) {
                if (overlay) overlay->deleteLater();
                overlay = new QLabel(viewport);
                overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
            }
            overlay->setPixmap(frame);
            overlay->resize(frame.deviceIndependentSize().toSize());
            const auto cursor = hoverPos;
            const int top = cursor.y() - overlay->height() - 12;
            overlay->move(qBound(0, cursor.x() - overlay->width()/2, qMax(0, viewport->width()-overlay->width())),
                          top >= 0 ? top : qMax(0, qMin(cursor.y()+12, viewport->height()-overlay->height())));
            overlay->raise();
            overlay->show();
        } else if (requested == percent) {
            previewFailed(pt::tr("ffmpeg не зміг декодувати кадр. Перевірте файл і встановлені кодеки.",
                                 "ffmpeg could not decode a frame. Check the file and installed codecs."));
            return;
        }
        if (requested != percent) delay.start(0);
    }
    void hover(QGraphicsView *graphics, QPoint pos) {
        if (!Dolphin::index || !Dolphin::model || !Dolphin::url) return;
        auto item = graphics->itemAt(pos);
        while (item && (!item->toGraphicsObject() || !item->toGraphicsObject()->inherits("KItemListWidget"))) item = item->parentItem();
        if (!item) { if (viewport) clear(); return; }
        auto widget = static_cast<QGraphicsWidget *>(item);
        if (widget != hovered) {
            clear();
            viewport = graphics->viewport();
            hovered = widget;
            auto parent = widget->parentWidget();
            while (parent && !parent->inherits("KItemListView")) parent = parent->parentWidget();
            if (!parent) return;
            const auto model = Dolphin::model(parent);
            const int index = Dolphin::index(widget);
            if (!model || !model->inherits("KFileItemModel") || index < 0) return;
            const auto path = Dolphin::url(model, index).toLocalFile();
            if (path.isEmpty() || !QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchExtension).name().startsWith("video/")) return;
            settings.sync();
            if (!enabled("scrub") || !QFileInfo(path).isFile()) return;
            movie = path;
            delay.start(220);
        }
        if (movie.isEmpty()) return;
        hoverPos = pos;
        auto local = widget->mapFromScene(graphics->mapToScene(pos));
        percent = qBound(0, int(100 * local.x() / qMax(1., widget->size().width())), 99);
        if (!delay.isActive() && job.state() == QProcess::NotRunning && percent != requested) delay.start(55);
    }
    bool paste(QWidget *view, bool execute) {
        if (!enabled("paste") || !Dolphin::folder) return false;
        const auto dir = Dolphin::folder(view).toLocalFile();
        if (dir.isEmpty()) return false;
        const auto data = QApplication::clipboard()->mimeData();
        if (!data || data->hasUrls() || !data->hasImage()) return false;
        const QFileInfo folder(dir);
        if (!folder.isDir() || !folder.isWritable()) {
            QToolTip::showText(QCursor::pos(), pt::tr("Виберіть теку з правом запису, щоб вставити PNG.",
                                                       "Choose a writable folder to paste a PNG."), view);
            return false;
        }
        if (!execute) return true;
        QPointer<QWidget> owner(view);
        const auto image = qvariant_cast<QImage>(data->imageData());
        if (!owner) return false;
        if (image.isNull()) {
            QToolTip::showText(QCursor::pos(), pt::tr("Скопіюйте зображення ще раз: не вдалося прочитати буфер обміну.",
                                                       "Copy the image again: the clipboard image could not be read."), owner);
            return false;
        }
        const QString base = QStringLiteral("Clipboard-%1").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
        auto *watcher = new QFutureWatcher<PasteResult>(owner);
        connect(watcher, &QFutureWatcher<PasteResult>::finished, owner, [watcher, owner] {
            const auto result = watcher->result();
            watcher->deleteLater();
            const QString message = result.name.isEmpty()
                ? pt::tr("Не вдалося зберегти PNG: %1", "Could not save PNG: %1").arg(result.error)
                : result.name;
            QToolTip::showText(QCursor::pos(), message, owner);
        });
        auto promise = std::make_shared<QPromise<PasteResult>>();
        watcher->setFuture(promise->future());
        QThreadPool::globalInstance()->start([promise, image, dir, base] {
            promise->start();
            promise->addResult(savePng(image, QDir(dir), base));
            promise->finish();
        });
        return true;
    }
    bool launchShortcut(const QString &name, const QStringList &args, bool execute) {
        const QFileInfo tool(bin + '/' + name);
        if (!tool.isFile() || !tool.isExecutable()) {
            QToolTip::showText(QCursor::pos(),
                pt::tr("Немає виконуваного файлу %1. Перевстановіть KDE PowerToys.",
                       "Missing or non-executable %1. Reinstall KDE PowerToys.").arg(tool.filePath()));
            return false;
        }
        if (!execute) return true;
        QProcess process;
        process.setProgram(tool.filePath());
        process.setArguments(args);
        if (process.startDetached()) return true;
        QToolTip::showText(QCursor::pos(), pt::tr("Не вдалося запустити %1: %2", "Could not launch %1: %2")
                                           .arg(name, process.errorString()));
        return false;
    }
    bool shortcut(QKeyEvent *key) {
        if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) return false;
        const bool execute = key->type() == QEvent::KeyPress && !key->isAutoRepeat();
        if (gwenview) {
            if (key->key() != Qt::Key_O || key->modifiers() != (Qt::ControlModifier | Qt::ShiftModifier)) return false;
            settings.sync();
            if (!enabled("ocr")) return false;
            if (!settings.value("OCR/enabled", true).toBool()) {
                QToolTip::showText(QCursor::pos(), pt::tr("Увімкніть OCR у KDE PowerToys.",
                                                           "Enable OCR in KDE PowerToys."));
                return false;
            }
            for (const auto &name : {QStringLiteral("spectacle"), QStringLiteral("tesseract")}) {
                if (QStandardPaths::findExecutable(name).isEmpty()) {
                    QToolTip::showText(QCursor::pos(), pt::tr("Для OCR встановіть %1 і перевірте PATH.",
                                                               "For OCR, install %1 and check PATH.").arg(name));
                    return false;
                }
            }
            return launchShortcut("kde-powertoys", {"--region-ocr"}, execute);
        }
        const bool space = key->key() == Qt::Key_Space && !key->modifiers();
        if (!space && !(key->key() == Qt::Key_V && key->modifiers() == Qt::ControlModifier)) return false;
        settings.sync();
        QWidget *view = QApplication::focusWidget();
        // Inline rename editors may be embedded in the graphics scene: the
        // view still owns keyboard focus, but the editor must receive paste/space.
        if (auto *graphics = qobject_cast<QGraphicsView *>(view)) {
            auto *item = graphics->scene() ? graphics->scene()->focusItem() : nullptr;
            if (item && item->toGraphicsObject() && item->toGraphicsObject()->inherits("QGraphicsProxyWidget"))
                return false;
        } else if (view && view->testAttribute(Qt::WA_InputMethodEnabled)) {
            return false;
        }
        while (view && !view->inherits("DolphinView")) view = view->parentWidget();
        if (!space) return view && paste(view, execute);
        if (!settings.value("look/enabled", true).toBool()) return false;
        QString path;
        auto window = QApplication::activeWindow();
        auto drag = window ? window->findChild<QDrag *>() : nullptr;
        if (drag && drag->mimeData() && drag->mimeData()->hasUrls()) {
            if (!enabled("drag")) return false;
            path = drag->mimeData()->urls().value(0).toLocalFile();
        } else {
            if (!view || !Dolphin::selected || !enabled("preview")) return false;
            path = Dolphin::selected(view).value(0).url().toLocalFile();
        }
        if (path.isEmpty() || !QFileInfo(path).isFile()) return false;
        return launchShortcut("pt-look", {path}, execute);
    }
    bool eventFilter(QObject *obj, QEvent *event) override {
        const auto type = event->type();
        if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
            // Don't retry a failed launch as Qt propagates the same key to parents.
            QWidget *focus = QApplication::focusWidget();
            if (handlingShortcut || obj != (focus ? focus : QApplication::activeWindow())) return false;
            QScopedValueRollback<bool> guard(handlingShortcut, true);
            if (shortcut(static_cast<QKeyEvent *>(event))) { event->accept(); return true; }
        } else if (!gwenview && type == QEvent::MouseMove) {
            auto graphics = qobject_cast<QGraphicsView *>(obj->parent());
            if (graphics && obj == graphics->viewport()) hover(graphics, static_cast<QMouseEvent *>(event)->position().toPoint());
        } else if (obj == viewport && (type == QEvent::Leave || type == QEvent::Wheel || type == QEvent::Hide || type == QEvent::MouseButtonPress)) clear();
        return false;
    }
public:
    Hooks(QString path, bool viewer) : bin(std::move(path)), gwenview(viewer) {
        delay.setSingleShot(true);
        jobTimeout.setSingleShot(true);
        connect(&jobTimeout, &QTimer::timeout, this, [this] {
            if (currentJob())
                previewFailed(pt::tr("Час очікування кадру вичерпано.", "Video preview timed out."));
            job.kill();
        });
        job.setStandardErrorFile(QProcess::nullDevice());
        connect(&delay, &QTimer::timeout, this, &Hooks::render);
        connect(&job, &QProcess::finished, this, &Hooks::complete);
        connect(&job, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
            if (err != QProcess::FailedToStart) return;
            jobTimeout.stop();
            if (currentJob()) {
                previewFailed(pt::tr("Не вдалося запустити %1. Встановіть FFmpeg і перевірте PATH: %2",
                                     "Cannot start %1. Install FFmpeg and check PATH: %2")
                                  .arg(job.program(), job.errorString()));
            }
        });
        QCoreApplication::instance()->installEventFilter(this);
    }
};

class Plugin final : public QGenericPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QGenericPluginFactoryInterface_iid FILE "hooks.json")
public:
    QObject *create(const QString &, const QString &) override {
        const auto bin = qEnvironmentVariable("PT_DOLPHIN_BIN");
        const auto host = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
        if (bin.isEmpty() || (host != "dolphin" && host != "gwenview")) return nullptr;
        qunsetenv("PT_DOLPHIN_BIN");
        const QByteArray expected = QDir::cleanPath(bin + "/../lib/pt-dolphin").toUtf8();
        auto paths = qgetenv("QT_PLUGIN_PATH").split(':');
        paths.removeAll(expected);
        paths.removeAll(QByteArray());
        if (paths.isEmpty()) qunsetenv("QT_PLUGIN_PATH");
        else qputenv("QT_PLUGIN_PATH", paths.join(':'));
        return new Hooks(bin, host == "gwenview");
    }
};
#include "hooks.moc"
