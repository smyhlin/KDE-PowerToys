#include <QtWidgets>
#include <QtDBus>
#include <LayerShellQt/Window>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <utility>
#include "../theme_i18n.h"

namespace {
constexpr auto portal = "org.freedesktop.portal.Desktop";
constexpr auto desktop = "/org/freedesktop/portal/desktop";
constexpr auto cast = "org.freedesktop.portal.ScreenCast";
constexpr auto request = "org.freedesktop.portal.Request";
constexpr auto session = "org.freedesktop.portal.Session";
using Layer = LayerShellQt::Window;

struct MappedFrame {
    GstSample *sample = nullptr;
    GstVideoFrame frame{};
};

class Preview : public QWidget {
public:
    QImage image;
    QRectF crop;
    std::function<void()> selected;
    Preview() { setCursor(Qt::CrossCursor); setMinimumSize(260, 150); }
private:
    QPoint start, end;
    bool dragging = false;
    QRect bounds() const {
        if (image.isNull() || size().isEmpty()) return {};
        QRect r(QPoint(), image.size().scaled(size(), Qt::KeepAspectRatio));
        r.moveCenter(rect().center());
        return r;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::black);
        if (image.isNull()) return;
        const QRect b = bounds();
        if (b.isEmpty()) return;
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(b, image);
        if (dragging) {
            QRect box = QRect(start, end).normalized().intersected(b);
            p.setPen(QPen(Qt::white, 2));
            p.setBrush(QColor(35, 140, 245, 70));
            p.drawRect(box);
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton || image.isNull() || !bounds().contains(e->pos())) return;
        dragging = true;
        start = end = e->pos();
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (dragging) { end = e->pos(); update(); }
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (!dragging || e->button() != Qt::LeftButton) return;
        dragging = false;
        update();
        const QRect b = bounds();
        if (b.width() <= 0 || b.height() <= 0) return;
        QRect r = QRect(start, e->pos()).normalized().intersected(b);
        if (r.width() < 4 || r.height() < 4) return;
        r.translate(-b.topLeft());
        crop = QRectF(double(r.x()) / b.width(), double(r.y()) / b.height(),
                      double(r.width()) / b.width(), double(r.height()) / b.height());
        if (selected) selected();
    }
};

class Pin : public QWidget {
    Preview &source;
    Layer *layer = nullptr;
    QPoint grabPoint;
    QPoint offset{32, 60};
    QSize safeScreenSize() const {
        QScreen *sc = screen() ? screen() : QGuiApplication::primaryScreen();
        return sc ? sc->size() : QSize(1920, 1080);
    }
    void place() {
        if (!layer) return;
        const QSize area = safeScreenSize();
        offset.setX(qBound(0, offset.x(), qMax(0, area.width() - width())));
        offset.setY(qBound(0, offset.y(), qMax(0, area.height() - height())));
        layer->setMargins({offset.x(), offset.y(), 0, 0});
        update();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::black);
        const auto &img = source.image;
        const auto r = source.crop;
        if (img.isNull() || r.width() <= 0.0 || r.height() <= 0.0) return;
        QRectF src(r.x() * img.width(), r.y() * img.height(), r.width() * img.width(), r.height() * img.height());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(rect(), img, src);
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton) {
            grabPoint = e->pos();
            if (!layer && windowHandle()) windowHandle()->startSystemMove();
        }
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (layer && e->buttons().testFlag(Qt::LeftButton)) {
            offset += e->pos() - grabPoint;
            place();
        }
    }
    void wheelEvent(QWheelEvent *e) override {
        scale(qRound(width() * (e->angleDelta().y() > 0 ? 1.12 : 1.0 / 1.12)));
    }
    void closeEvent(QCloseEvent *e) override {
        if (onClosed) onClosed();
        QWidget::closeEvent(e);
    }
    void scale(int w) {
        const double cw = source.crop.width() * source.image.width();
        const double ch = source.crop.height() * source.image.height();
        const double ratio = (cw > 1.0 && ch > 1.0) ? (ch / cw) : (9.0 / 16.0);
        const int clampedW = qMax(120, w);
        QSize s(clampedW, qMax(48, qRound(clampedW * ratio)));
        const QSize limit = safeScreenSize() * 0.85;
        if (s.width() > limit.width() || s.height() > limit.height()) s.scale(limit, Qt::KeepAspectRatio);
        s = s.expandedTo({64, 42});
        setFixedSize(s);
        if (layer) layer->setDesiredSize(s);
        place();
    }
public:
    std::function<void()> onClosed;
    explicit Pin(Preview &preview) : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), source(preview) {
        setWindowTitle(pt::tr("Живий фрагмент", "Live Crop"));
        setWindowIcon(QIcon::fromTheme("video-display"));
        setCursor(Qt::SizeAllCursor);
        auto closeButton = new QPushButton("×", this);
        closeButton->setToolTip(pt::tr("Зупинити трансляцію", "Stop stream"));
        closeButton->setFixedSize(30, 30);
        closeButton->setCursor(Qt::ArrowCursor);
        connect(closeButton, &QPushButton::clicked, this, &QWidget::close);
        auto row = new QHBoxLayout(this);
        row->setContentsMargins(4, 4, 4, 4);
        row->addWidget(closeButton, 0, Qt::AlignTop | Qt::AlignRight);
        if (QGuiApplication::platformName().startsWith("wayland")) {
            winId();
            if (windowHandle()) {
                layer = Layer::get(windowHandle());
                if (layer) {
                    layer->setScope("pt-live");
                    layer->setLayer(Layer::LayerOverlay);
                    layer->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
                    layer->setExclusiveZone(-1);
                    layer->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
                    layer->setCloseOnDismissed(true);
                }
            }
        }
        scale(420);
    }
};

class Live : public QWidget {
    Q_OBJECT
    Preview preview;
    std::unique_ptr<Pin> pin;
    QLabel *status = new QLabel;
    QPushButton *choose = new QPushButton(pt::tr("Вибрати вікно або екран", "Choose Window or Screen"));
    QDBusConnection bus = QDBusConnection::sessionBus();
    QString handle, pending, stage;
    QDBusUnixFileDescriptor remote;
    GstElement *pipeline = nullptr;
    GstAppSink *sink = nullptr;
    GstBus *messages = nullptr;
    QTimer timer;

    void stop() {
        timer.stop();
        preview.image = {};
        if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
        if (sink) gst_object_unref(std::exchange(sink, nullptr));
        if (messages) gst_object_unref(std::exchange(messages, nullptr));
        if (pipeline) gst_object_unref(std::exchange(pipeline, nullptr));
        remote = {};
        if (!pending.isEmpty()) {
            bus.disconnect(portal, pending, request, "Response", this, SLOT(response(uint,QVariantMap)));
            bus.send(QDBusMessage::createMethodCall(portal, pending, request, "Close"));
            pending.clear();
        }
        if (!handle.isEmpty()) {
            bus.disconnect(portal, handle, session, "Closed", this, SLOT(ended()));
            bus.send(QDBusMessage::createMethodCall(portal, handle, session, "Close"));
            handle.clear();
        }
    }
    void fail(const QString &why) {
        stop();
        if (pin) {
            pin->onClosed = {};
            pin.reset();
        }
        preview.hide();
        status->setText(why);
        choose->show();
        show();
    }
    void ask(const QString &method, QVariantList args, QVariantMap options) {
        if (!bus.isConnected() || bus.baseService().isEmpty())
            return fail(pt::tr("Сеансова шина D-Bus недоступна.", "Session D-Bus is unavailable."));
        stage = method;
        const QString token = "live" + QUuid::createUuid().toString(QUuid::Id128);
        options.insert("handle_token", token);
        args << options;
        pending = QString(desktop) + "/request/" + bus.baseService().mid(1).replace('.', '_') + '/' + token;
        if (!bus.connect(portal, pending, request, "Response", this, SLOT(response(uint,QVariantMap))))
            return fail(pt::tr("Не вдалося підключитися до порталу.", "Could not connect to portal."));
        auto msg = QDBusMessage::createMethodCall(portal, desktop, cast, method);
        msg.setArguments(args);
        QDBusReply<QDBusObjectPath> result = bus.call(msg);
        if (!result.isValid()) return fail(pt::tr("Помилка порталу: ", "Portal error: ") + result.error().message());
        if (result.value().path() != pending) return fail(pt::tr("Портал повернув неочікуваний ідентифікатор запиту.", "Portal returned an unexpected request handle."));
    }
    void stream(uint node) {
        auto msg = QDBusMessage::createMethodCall(portal, desktop, cast, "OpenPipeWireRemote");
        msg << QVariant::fromValue(QDBusObjectPath(handle)) << QVariantMap{};
        QDBusReply<QDBusUnixFileDescriptor> reply = bus.call(msg);
        if (!reply.isValid() || !reply.value().isValid()) return fail(pt::tr("Помилка PipeWire: ", "PipeWire error: ") + reply.error().message());
        remote = reply.value();
        const auto description = QString("pipewiresrc fd=%1 path=%2 always-copy=true ! videoconvert ! "
            "video/x-raw,format=BGRA ! appsink name=frames sync=false max-buffers=1 drop=true enable-last-sample=false")
            .arg(remote.fileDescriptor()).arg(node).toUtf8();
        GError *error = nullptr;
        pipeline = gst_parse_launch(description.constData(), &error);
        if (error || !pipeline) {
            QString reason = error ? QString::fromUtf8(error->message) : pt::tr("Невідома помилка GStreamer.", "Unknown GStreamer error.");
            if (error) g_error_free(error);
            return fail(pt::tr("Не вдалося відкрити відеопотік: ", "Failed to open video stream: ") + reason);
        }
        GstElement *sinkEl = gst_bin_get_by_name(GST_BIN(pipeline), "frames");
        if (!sinkEl) return fail(pt::tr("Не вдалося знайти appsink у конвеєрі GStreamer.", "Failed to locate GStreamer appsink."));
        sink = GST_APP_SINK(sinkEl);
        messages = gst_element_get_bus(pipeline);
        if (!messages) return fail(pt::tr("Не вдалося отримати шину GStreamer.", "Failed to get GStreamer bus."));
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            return fail(pt::tr("Не вдалося запустити трансляцію.", "Failed to start playback."));
        status->setText(pt::tr("Очікуємо на перший кадр…", "Waiting for first frame…"));
        timer.start(33);
    }
    void refresh() {
        if (!sink || !messages) return;
        if (auto m = gst_bus_pop_filtered(messages, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
            gst_message_unref(m);
            return fail(pt::tr("Трансляцію завершено.", "Stream ended."));
        }
        auto sample = gst_app_sink_try_pull_sample(sink, 0);
        if (!sample) return;
        GstCaps *caps = gst_sample_get_caps(sample);
        GstBuffer *buf = gst_sample_get_buffer(sample);
        if (!caps || !buf) {
            gst_sample_unref(sample);
            return fail(pt::tr("Не вдалося прочитати кадр.", "Failed to read video frame."));
        }
        GstVideoInfo info;
        auto *mapped = new MappedFrame{sample, {}};
        if (!gst_video_info_from_caps(&info, caps) ||
            !gst_video_frame_map(&mapped->frame, &info, buf, GST_MAP_READ)) {
            gst_sample_unref(mapped->sample);
            delete mapped;
            return fail(pt::tr("Не вдалося прочитати кадр.", "Failed to map video frame."));
        }
        const bool first = preview.image.isNull();
        // Hold GstSample reference until QImage is destroyed so the mapped GstBuffer never becomes a dangling pointer
        preview.image = QImage(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&mapped->frame, 0)),
            info.width, info.height, GST_VIDEO_FRAME_PLANE_STRIDE(&mapped->frame, 0), QImage::Format_RGB32,
            [](void *data) {
                auto *m = static_cast<MappedFrame *>(data);
                gst_video_frame_unmap(&m->frame);
                gst_sample_unref(m->sample);
                delete m;
            }, mapped);
        if (first) {
            status->setText(pt::tr("Обведіть фрагмент мишею. Перетягуйте закріплене вікно, коліщатком змінюйте розмір. × — зупинити.",
                                   "Drag to crop a region. Drag the floating window to move, scroll to resize, × to stop."));
            if (QScreen *sc = screen() ? screen() : QGuiApplication::primaryScreen()) {
                resize(sc->availableGeometry().size() * 0.7);
            }
            preview.show();
        }
        if (pin) pin->update(); else preview.update();
    }
private slots:
    void ended() { if (!handle.isEmpty()) fail(pt::tr("Доступ до трансляції припинено.", "ScreenCast session closed.")); }
    void response(uint code, const QVariantMap &results) {
        if (pending.isEmpty()) return;
        bus.disconnect(portal, pending, request, "Response", this, SLOT(response(uint,QVariantMap)));
        pending.clear();
        if (code) return fail(code == 1 ? pt::tr("Вибір скасовано.", "Selection cancelled.") : pt::tr("Портал відхилив запит.", "Portal rejected the request."));
        if (stage == "CreateSession") {
            handle = results.value("session_handle").toString();
            if (handle.isEmpty()) return fail(pt::tr("Портал не створив сеанс.", "Portal did not create a session."));
            bus.connect(portal, handle, session, "Closed", this, SLOT(ended()));
            ask("SelectSources", {QVariant::fromValue(QDBusObjectPath(handle))}, {{"types", 3u}, {"multiple", false}});
        } else if (stage == "SelectSources") {
            ask("Start", {QVariant::fromValue(QDBusObjectPath(handle)), QString()}, {});
        } else {
            const auto streams = results.value("streams").value<QDBusArgument>();
            if (streams.currentSignature() != "a(ua{sv})") return fail(pt::tr("Портал не надав відеопотоку.", "Portal did not provide a stream."));
            uint node = 0;
            QVariantMap properties;
            streams.beginArray();
            while (!streams.atEnd()) {
                streams.beginStructure();
                streams >> node >> properties;
                streams.endStructure();
            }
            streams.endArray();
            if (!node) return fail(pt::tr("Джерело не вибрано.", "No source selected."));
            stream(node);
        }
    }
public:
    Live() {
        setWindowTitle(pt::tr("Живий фрагмент", "Live Screen Crop"));
        setWindowIcon(QIcon::fromTheme("video-display"));
        auto layout = new QVBoxLayout(this);
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        status->setText(pt::tr("Надайте доступ через системний діалог, потім обведіть потрібну ділянку. Якщо транслюєте весь екран, перемістіть це вікно за межі ділянки.",
                               "Grant access in the system dialog, then drag to select a region. If sharing the whole screen, move this window outside the area."));
        layout->addWidget(status);
        layout->addWidget(choose);
        layout->addWidget(&preview, 1);
        preview.hide();
        resize(440, 130);
        connect(choose, &QPushButton::clicked, this, [this] {
            choose->hide();
            status->setText(pt::tr("Виберіть джерело в системному діалозі…", "Choose a source in the system dialog…"));
            ask("CreateSession", {}, {{"session_handle_token", "s" + QUuid::createUuid().toString(QUuid::Id128)}});
        });
        connect(&timer, &QTimer::timeout, this, &Live::refresh);
        preview.selected = [this] {
            pin = std::make_unique<Pin>(preview);
            pin->onClosed = [this] {
                stop();
                QTimer::singleShot(0, qApp, &QCoreApplication::quit);
            };
            pin->show();
            hide();
        };
    }
    ~Live() override { stop(); }
};
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-live");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyTheme(app);
    gst_init(nullptr, nullptr);
    Live live;
    live.show();
    return app.exec();
}
#include "live.moc"
