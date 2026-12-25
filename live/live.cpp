#include <QtWidgets>
#include <QtDBus>
#include <LayerShellQt/Window>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include "../theme_i18n.h"

namespace {
constexpr auto portal = "org.freedesktop.portal.Desktop";
constexpr auto desktop = "/org/freedesktop/portal/desktop";
constexpr auto cast = "org.freedesktop.portal.ScreenCast";
constexpr auto request = "org.freedesktop.portal.Request";
constexpr auto session = "org.freedesktop.portal.Session";
using Layer = LayerShellQt::Window;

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
        QRect r(QPoint(), image.size().scaled(size(), Qt::KeepAspectRatio));
        r.moveCenter(rect().center());
        return r;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::black);
        if (image.isNull()) return;
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(bounds(), image);
        if (dragging) {
            QRect box = QRect(start, end).normalized().intersected(bounds());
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
        QRect r = QRect(start, e->pos()).normalized().intersected(b);
        if (r.width() < 4 || r.height() < 4) return;
        r.translate(-b.topLeft());
        crop = QRectF(double(r.x()) / b.width(), double(r.y()) / b.height(),
                      double(r.width()) / b.width(), double(r.height()) / b.height());
        selected();
    }
};

class Pin : public QWidget {
    Preview &source;
    Layer *layer = nullptr;
    QPoint grabPoint;
    QPoint offset{32, 60};
    void place() {
        if (!layer) return;
        QSize area = screen()->size();
        offset.setX(qBound(0, offset.x(), area.width() - width()));
        offset.setY(qBound(0, offset.y(), area.height() - height()));
        layer->setMargins({offset.x(), offset.y(), 0, 0});
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::black);
        const auto &img = source.image;
        const auto r = source.crop;
        QRectF src(r.x()*img.width(), r.y()*img.height(), r.width()*img.width(), r.height()*img.height());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(rect(), img, src);
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton) {
            grabPoint = e->pos();
            if (!layer) windowHandle()->startSystemMove();
        }
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (layer && e->buttons().testFlag(Qt::LeftButton)) {
            offset += e->pos() - grabPoint;
            place();
        }
    }
    void wheelEvent(QWheelEvent *e) override {
        scale(width() * (e->angleDelta().y() > 0 ? 1.12 : 1/1.12));
    }
    void scale(int w) {
        const double ratio = source.crop.height()*source.image.height() / (source.crop.width()*source.image.width());
        QSize s(qMax(120, w), qMax(48, qRound(qMax(120, w)*ratio)));
        const QSize limit = screen()->size()*0.85;
        if (s.width() > limit.width() || s.height() > limit.height()) s.scale(limit, Qt::KeepAspectRatio);
        s = s.expandedTo({64, 42});
        setFixedSize(s);
        if (layer) layer->setDesiredSize(s);
        place();
    }
public:
    explicit Pin(Preview &preview) : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), source(preview) {
        setWindowTitle(pt::tr("Живий фрагмент", "Live Crop"));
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
            layer = Layer::get(windowHandle());
            layer->setScope("pt-live");
            layer->setLayer(Layer::LayerOverlay);
            layer->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
            layer->setExclusiveZone(-1);
            layer->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
            layer->setCloseOnDismissed(true);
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
        pin.reset();
        preview.hide();
        status->setText(why);
        choose->show();
        show();
    }
    void ask(const QString &method, QVariantList args, QVariantMap options) {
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
        if (error) {
            QString reason = QString::fromUtf8(error->message);
            g_error_free(error);
            return fail(pt::tr("Не вдалося відкрити відеопотік: ", "Failed to open video stream: ") + reason);
        }
        sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "frames"));
        messages = gst_element_get_bus(pipeline);
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            return fail(pt::tr("Не вдалося запустити трансляцію.", "Failed to start playback."));
        status->setText(pt::tr("Очікуємо на перший кадр…", "Waiting for first frame…"));
        timer.start(33);
    }
    void refresh() {
        if (auto m = gst_bus_pop_filtered(messages, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
            gst_message_unref(m);
            return fail(pt::tr("Трансляцію завершено.", "Stream ended."));
        }
        auto sample = gst_app_sink_try_pull_sample(sink, 0);
        if (!sample) return;
        GstVideoInfo info;
        auto frame = new GstVideoFrame{};
        if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) ||
            !gst_video_frame_map(frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
            delete frame;
            gst_sample_unref(sample);
            return fail(pt::tr("Не вдалося прочитати кадр.", "Failed to map video frame."));
        }
        gst_sample_unref(sample);
        const bool first = preview.image.isNull();
        preview.image = QImage(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(frame, 0)),
            info.width, info.height, GST_VIDEO_FRAME_PLANE_STRIDE(frame, 0), QImage::Format_RGB32,
            [](void *data) {
                auto f = static_cast<GstVideoFrame *>(data);
                gst_video_frame_unmap(f);
                delete f;
            }, frame);
        if (first) {
            status->setText(pt::tr("Обведіть фрагмент мишею. Перетягуйте закріплене вікно, коліщатком змінюйте розмір. × — зупинити.",
                                   "Drag to crop a region. Drag the floating window to move, scroll to resize, × to stop."));
            resize(screen()->availableGeometry().size()*0.7);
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
            pin->show();
            hide();
        };
    }
    ~Live() override { stop(); }
};
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    gst_init(nullptr, nullptr);
    Live live;
    live.show();
    return app.exec();
}
#include "live.moc"
