#include <KFileItem>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QDrag>
#include <QGenericPlugin>
#include <QGraphicsView>
#include <QGraphicsWidget>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QFile>
#include <QFileInfo>
#include "../theme_i18n.h"
#include <QTimer>
#include <QToolTip>
#include <dlfcn.h>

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

class Hooks final : public QObject {
    QSettings settings{"KDEPowerToys", "kde-powertoys"};
    const QString bin;
    const bool gwenview;
    QPointer<QWidget> viewport;
    QPointer<QLabel> overlay;
    QPointer<QGraphicsWidget> hovered;
    QProcess job;
    QTimer delay;
    QString movie, running;
    QPoint hoverPos;
    double duration = 0;
    int percent = 0, requested = -1;
    quint64 generation = 0, jobGen = 0;
    bool probing = false;

    bool enabled(const QString &key) const {
        return settings.value("dolphin/enabled", true).toBool() && settings.value("dolphin/" + key, true).toBool();
    }
    void clear() {
        ++generation;
        delay.stop();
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
        if (probing) {
            job.start("ffprobe", {"-v", "error", "-protocol_whitelist", "file", "-show_entries", "format=duration", "-of", "csv=p=0", movie});
        } else if (requested != percent) {
            requested = percent;
            job.start("ffmpeg", {"-nostdin", "-v", "error", "-protocol_whitelist", "file", "-ss", QString::number(duration * percent / 100), "-threads", "2", "-i", movie, "-map", "0:V:0", "-frames:v", "1", "-vf", "scale=320:180:force_original_aspect_ratio=decrease", "-f", "image2pipe", "-c:v", "png", "-"});
        }
    }
    void complete(int code, QProcess::ExitStatus status) {
        const auto output = job.readAllStandardOutput();
        if (jobGen != generation || !hovered || !viewport || movie.isEmpty()) return;
        if (running != movie) {
            if (!delay.isActive()) render();
            return;
        }
        if (probing) {
            if (status != QProcess::NormalExit || code != 0) {
                movie.clear();
                return;
            }
            duration = output.trimmed().toDouble();
            if (duration > 0) render();
            else movie.clear();
            return;
        }
        QPixmap frame;
        if (status == QProcess::NormalExit && !code && frame.loadFromData(output, "PNG")) {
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
        }
        if (requested != percent) render();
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
        if (!execute) return true;
        const auto image = qvariant_cast<QImage>(data->imageData());
        if (image.isNull()) return false;
        const QString base = QStringLiteral("Clipboard-%1").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
        QString outPath = QDir(dir).filePath(base + ".png");
        for (int i = 2; QFileInfo::exists(outPath); ++i) {
            outPath = QDir(dir).filePath(QString("%1-%2.png").arg(base).arg(i));
        }
        QFile file(outPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && image.save(&file, "PNG") && file.flush()) {
            QToolTip::showText(QCursor::pos(), QFileInfo(outPath).fileName(), view);
        } else {
            QToolTip::showText(QCursor::pos(), pt::tr("Не вдалося зберегти PNG", "Failed to save PNG"), view);
        }
        return true;
    }
    bool shortcut(QKeyEvent *key) {
        if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) return false;
        const bool execute = key->type() == QEvent::KeyPress && !key->isAutoRepeat();
        if (gwenview) {
            if (key->key() != Qt::Key_O || key->modifiers() != (Qt::ControlModifier | Qt::ShiftModifier)) return false;
            settings.sync();
            if (!enabled("ocr")) return false;
            if (execute) QProcess::startDetached(bin + "/kde-powertoys", {"--region-ocr"});
            return true;
        }
        const bool space = key->key() == Qt::Key_Space && !key->modifiers();
        if (!space && !(key->key() == Qt::Key_V && key->modifiers() == Qt::ControlModifier)) return false;
        settings.sync();
        QWidget *view = QApplication::focusWidget();
        if (view && (view->testAttribute(Qt::WA_InputMethodEnabled) && !view->inherits("QGraphicsView"))) return false;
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
        if (execute && !QProcess::startDetached(bin + "/pt-look", {path}))
            QToolTip::showText(QCursor::pos(), pt::tr("Не вдалося запустити pt-look", "Failed to launch pt-look"));
        return true;
    }
    bool eventFilter(QObject *obj, QEvent *event) override {
        const auto type = event->type();
        if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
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
        job.setStandardErrorFile(QProcess::nullDevice());
        connect(&delay, &QTimer::timeout, this, &Hooks::render);
        connect(&job, &QProcess::finished, this, &Hooks::complete);
        connect(&job, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) movie.clear();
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
