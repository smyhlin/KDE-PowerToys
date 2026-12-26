#include <QtWidgets>
#include <QtDBus>
#include "../pinned_surface.h"
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <memory>
#include <utility>
#include "../theme_i18n.h"

namespace {
constexpr auto portal = "org.freedesktop.portal.Desktop";
constexpr auto desktop = "/org/freedesktop/portal/desktop";
constexpr auto cast = "org.freedesktop.portal.ScreenCast";
constexpr auto request = "org.freedesktop.portal.Request";
constexpr auto session = "org.freedesktop.portal.Session";

struct MappedFrame {
    GstSample *sample;
    GstVideoFrame frame{};
    static void release(void *data) {
        auto *mapped = static_cast<MappedFrame *>(data);
        gst_video_frame_unmap(&mapped->frame);
        gst_sample_unref(mapped->sample);
        delete mapped;
    }
};

class Preview : public QWidget {
public:
    QImage image;
    QRectF crop;
    std::function<void()> selected;
    Preview() {
        setCursor(Qt::CrossCursor);
        setMinimumSize(260, 150);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(pt::tr("Область захоплення", "Capture region"));
        setAccessibleDescription(pt::tr("Стрілки — рух, Shift зі стрілками — розмір, Enter — закріпити.",
                                        "Arrow keys move, Shift with arrows resizes, Enter pins the crop."));
    }
    void reset() {
        dragging = false;
        keyboardBox = {};
        image = {};
        crop = {};
        hide();
    }
private:
    QPoint start, end;
    QRect keyboardBox;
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
        if (dragging || !keyboardBox.isEmpty()) {
            const QRect box = (dragging ? QRect(start, end).normalized() : keyboardBox).intersected(b);
            p.setClipRegion(QRegion(b).subtracted(QRegion(box)));
            p.fillRect(b, QColor(0, 0, 0, 110));
            p.setClipping(false);
            p.setPen(QPen(Qt::white, 2));
            p.drawRect(box);
            p.setPen(QPen(Qt::black, 1, Qt::DashLine));
            p.drawRect(box);
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton || image.isNull() || !bounds().contains(e->pos())) return;
        keyboardBox = {};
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
        select(QRect(start, e->pos()).normalized());
    }
    void keyPressEvent(QKeyEvent *e) override {
        const QRect b = bounds();
        if (dragging || b.width() < 4 || b.height() < 4) return QWidget::keyPressEvent(e);
        const int step = e->modifiers().testFlag(Qt::ControlModifier) ? 1 : 8;
        QPoint delta;
        switch (e->key()) {
        case Qt::Key_Left: delta.setX(-step); break;
        case Qt::Key_Right: delta.setX(step); break;
        case Qt::Key_Up: delta.setY(-step); break;
        case Qt::Key_Down: delta.setY(step); break;
        case Qt::Key_Enter:
        case Qt::Key_Return:
            if (!keyboardBox.isEmpty()) select(keyboardBox);
            return;
        default: return QWidget::keyPressEvent(e);
        }
        if (!b.contains(keyboardBox)) {
            keyboardBox = QRect(QPoint(), (b.size() / 2).expandedTo({4, 4}));
            keyboardBox.moveCenter(b.center());
        }
        if (e->modifiers().testFlag(Qt::ShiftModifier)) {
            keyboardBox.setWidth(qBound(4, keyboardBox.width() + delta.x(), b.right() - keyboardBox.left() + 1));
            keyboardBox.setHeight(qBound(4, keyboardBox.height() + delta.y(), b.bottom() - keyboardBox.top() + 1));
        } else {
            keyboardBox.moveTo(qBound(b.left(), keyboardBox.x() + delta.x(), b.right() - keyboardBox.width() + 1),
                               qBound(b.top(), keyboardBox.y() + delta.y(), b.bottom() - keyboardBox.height() + 1));
        }
        update();
    }
    void select(QRect r) {
        const QRect b = bounds();
        r = r.intersected(b);
        if (r.width() < 4 || r.height() < 4) return;
        keyboardBox = {};
        r.translate(-b.topLeft());
        crop = QRectF(double(r.x()) / b.width(), double(r.y()) / b.height(),
                      double(r.width()) / b.width(), double(r.height()) / b.height());
        if (selected) selected();
    }
};

class Pin : public pt::PinnedSurface {
    Preview &source;
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::black);
        const auto &img = source.image;
        const auto r = source.crop;
        if (img.isNull() || r.width() <= 0.0 || r.height() <= 0.0) return;
        QRectF src(r.x() * img.width(), r.y() * img.height(), r.width() * img.width(), r.height() * img.height());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        QRectF dst(QPointF(), src.size().scaled(size(), Qt::KeepAspectRatio));
        dst.moveCenter(QRectF(rect()).center());
        p.drawImage(dst, img, src);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && onReselect)
            QTimer::singleShot(0, this, onReselect);
    }
    void wheelEvent(QWheelEvent *e) override {
        const int delta = e->angleDelta().y();
        if (!delta) return;
        scale(qRound(qMax(width(), height()) * (delta > 0 ? 1.12 : 1.0 / 1.12)));
    }
    void closeEvent(QCloseEvent *e) override {
        if (onClosed) onClosed();
        QWidget::closeEvent(e);
    }
    void scale(int longEdge) {
        // Clamp the long edge, not width: a tall crop can be narrower than 120 px even at full height.
        const QSizeF region(source.crop.width() * source.image.width(), source.crop.height() * source.image.height());
        longEdge = qMax(120, longEdge);
        const QSize limit = QSize(longEdge, longEdge).boundedTo(safeScreenSize() * 0.85);
        const QSize s = region.scaled(limit, Qt::KeepAspectRatio).toSize().expandedTo({64, 42});
        resizePin(s);
    }
public:
    std::function<void()> onClosed;
    std::function<void()> onReselect;
    explicit Pin(Preview &preview)
        : pt::PinnedSurface("pt-live", pt::tr("Зупинити трансляцію", "Stop stream")), source(preview) {
        setWindowTitle(pt::tr("Живий фрагмент", "Live Crop"));
        setWindowIcon(QIcon::fromTheme("video-display"));
        setToolTip(pt::tr("Перетягніть, щоб перемістити. Коліщатко — розмір. Подвійне клацання — вибрати іншу ділянку.",
                          "Drag to move. Scroll to resize. Double-click to select another region."));
        scale(420);
    }
};

class Live : public QWidget {
    Q_OBJECT
    Preview preview;
    std::unique_ptr<Pin> pin;
    QLabel *status = new QLabel;
    QPushButton *choose = new QPushButton(pt::tr("Вибрати вікно або екран", "Choose Window or Screen"));
    QPushButton *cancel = new QPushButton;
    QDBusConnection bus = QDBusConnection::sessionBus();
    QString handle, pending, stage;
    QDBusPendingCallWatcher *inFlight = nullptr;
    QHash<QString, QPair<uint, QVariantMap>> earlyResponses;
    QTimer deadline;
    QDBusUnixFileDescriptor remote;
    GstElement *pipeline = nullptr;
    GstAppSink *sink = nullptr;
    GstBus *messages = nullptr;
    QTimer timer;

    void releaseRequest(bool cancelRequest) {
        deadline.stop();
        earlyResponses.clear();
        if (pending.isEmpty()) return;
        bus.disconnect(portal, {}, request, "Response", this, SLOT(response(uint,QVariantMap,QDBusMessage)));
        if (cancelRequest)
            bus.send(QDBusMessage::createMethodCall(portal, pending, request, "Close"));
        pending.clear();
    }
    void stop() {
        timer.stop();
        // A late method reply must not resume a cancelled attempt or a subsequent retry.
        inFlight = nullptr;
        releaseRequest(true);
        if (!handle.isEmpty()) {
            bus.disconnect(portal, handle, session, "Closed", this, SLOT(ended(QDBusMessage)));
            bus.send(QDBusMessage::createMethodCall(portal, handle, session, "Close"));
            handle.clear();
        }
        preview.reset();
        if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
        if (sink) gst_object_unref(std::exchange(sink, nullptr));
        if (messages) gst_object_unref(std::exchange(messages, nullptr));
        if (pipeline) gst_object_unref(std::exchange(pipeline, nullptr));
        remote = {};
    }
    void fail(const QString &why) {
        stop();
        if (pin) {
            pin->onClosed = {};
            pin.reset();
        }
        status->setText(why);
        cancel->hide();
        choose->show();
        resize(440, 130);
        show();
        choose->setFocus();
    }
    void timedOut() {
        if (sink)
            return fail(pt::tr("Перший кадр не надійшов. Перевірте PipeWire або виберіть інше джерело.",
                               "No first frame arrived. Check PipeWire or choose another source."));
        fail(pt::tr("Портал не відповів вчасно. Перевірте системний діалог і повторіть спробу.",
                    "The portal timed out. Check the system dialog and try again."));
    }
    void portalError(const QDBusError &error) {
        if (error.type() == QDBusError::NoReply || error.type() == QDBusError::Timeout ||
            error.type() == QDBusError::TimedOut)
            return timedOut();
        if (error.name() == "org.freedesktop.portal.Error.Cancelled")
            return fail(pt::tr("Вибір скасовано.", "Selection cancelled."));
        fail(pt::tr("Помилка порталу: %1", "Portal error: %1")
                 .arg(error.message().isEmpty() ? error.name() : error.message()));
    }
    void ask(const QString &method, QVariantList args, QVariantMap options) {
        if (!bus.isConnected() || bus.baseService().isEmpty())
            return fail(pt::tr("Сеансова шина D-Bus недоступна.", "Session D-Bus is unavailable."));
        stage = method;
        const auto sender = bus.baseService().mid(1).replace('.', '_');
        const QString token = "live" + QUuid::createUuid().toString(QUuid::Id128);
        options.insert("handle_token", token);
        args << options;
        // Subscribe before calling: Response can race the method reply and older
        // portals may return a different path from the one derived from our token.
        if (!bus.connect(portal, {}, request, "Response", this, SLOT(response(uint,QVariantMap,QDBusMessage))))
            return fail(pt::tr("Не вдалося підключитися до порталу.", "Could not connect to portal."));
        pending = QString(desktop) + "/request/" + sender + '/' + token;
        if (stage == "CreateSession")
            handle = QString(desktop) + "/session/" + sender + '/' + options.value("session_handle_token").toString();
        auto msg = QDBusMessage::createMethodCall(portal, desktop, cast, method);
        msg.setArguments(args);
        inFlight = new QDBusPendingCallWatcher(bus.asyncCall(msg, 10000), this);
        connect(inFlight, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *done) {
            const QDBusPendingReply<QDBusObjectPath> result = *done;
            done->deleteLater();
            const QString path = result.isError() ? QString() : result.value().path();
            if (inFlight != done) {
                if (!path.isEmpty() && path != "/")
                    bus.send(QDBusMessage::createMethodCall(portal, path, request, "Close"));
                return;
            }
            inFlight = nullptr;
            if (result.isError()) return portalError(result.error());
            if (path.isEmpty() || path == "/")
                return fail(pt::tr("Портал повернув некоректний ідентифікатор запиту.",
                                   "The portal returned an invalid request handle."));
            pending = path;
            if (earlyResponses.contains(path)) {
                const auto response = earlyResponses.take(path);
                return applyResponse(response.first, response.second);
            }
            earlyResponses.clear();
            deadline.start(60000);
        });
    }
    void stream(uint node) {
        auto msg = QDBusMessage::createMethodCall(portal, desktop, cast, "OpenPipeWireRemote");
        msg << QVariant::fromValue(QDBusObjectPath(handle)) << QVariantMap{};
        status->setText(pt::tr("Підключення до PipeWire…", "Connecting to PipeWire…"));
        inFlight = new QDBusPendingCallWatcher(bus.asyncCall(msg, 10000), this);
        connect(inFlight, &QDBusPendingCallWatcher::finished, this, [this, node](QDBusPendingCallWatcher *done) {
            done->deleteLater();
            if (inFlight != done) return;
            inFlight = nullptr;
            const QDBusPendingReply<QDBusUnixFileDescriptor> reply = *done;
            if (reply.isError()) return portalError(reply.error());
            remote = reply.value();
            if (!remote.isValid())
                return fail(pt::tr("Портал не надав доступу до PipeWire. Перевірте службу PipeWire.",
                                   "The portal did not provide a PipeWire connection. Check the PipeWire service."));
            startPipeline(node);
        });
    }
    void startPipeline(uint node) {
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
        gst_app_sink_set_wait_on_eos(sink, FALSE);
        messages = gst_element_get_bus(pipeline);
        if (!messages) return fail(pt::tr("Не вдалося отримати шину GStreamer.", "Failed to get GStreamer bus."));
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            return fail(pt::tr("Не вдалося запустити трансляцію.", "Failed to start playback."));
        status->setText(pt::tr("Очікуємо на перший кадр…", "Waiting for first frame…"));
        deadline.start(15000);
        timer.start(33);
    }
    void refresh() {
        if (!sink || !messages) return;
        if (auto m = gst_bus_pop_filtered(messages, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
            QString reason = pt::tr("Трансляцію завершено. Виберіть джерело знову.",
                                    "Stream ended. Choose a source again.");
            if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
                GError *error = nullptr;
                gst_message_parse_error(m, &error, nullptr);
                reason = pt::tr("Помилка відеопотоку: %1", "Video stream error: %1").arg(QString::fromUtf8(error->message));
                g_error_free(error);
            }
            gst_message_unref(m);
            return fail(reason);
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
            gst_sample_unref(sample);
            delete mapped;
            return fail(pt::tr("Не вдалося прочитати кадр.", "Failed to map video frame."));
        }
        const bool first = preview.image.isNull();
        const auto stride = GST_VIDEO_FRAME_PLANE_STRIDE(&mapped->frame, 0);
        // QImage assumes tightly packed scanlines for non-positive strides.
        if (stride < qint64(info.width) * 4) {
            MappedFrame::release(mapped);
            return fail(pt::tr("Некоректний формат кадру.", "Invalid video frame layout."));
        }
        preview.image = QImage(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&mapped->frame, 0)),
            info.width, info.height, stride, QImage::Format_RGB32, MappedFrame::release, mapped);
        if (preview.image.isNull()) {
            MappedFrame::release(mapped);
            return fail(pt::tr("Некоректний формат кадру.", "Invalid video frame layout."));
        }
        if (first) {
            deadline.stop();
            cancel->setText(pt::tr("Зупинити трансляцію", "Stop stream"));
            status->setText(pt::tr("Обведіть ділянку мишею або скористайтеся стрілками. Shift + стрілки — розмір, Enter — закріпити. Подвійне клацання — вибрати знову.",
                                   "Drag to select or use the arrow keys. Shift + arrows resize, Enter pins. Double-click the pin to reselect."));
            if (QScreen *sc = screen() ? screen() : QGuiApplication::primaryScreen()) {
                resize(sc->availableGeometry().size() * 0.7);
            }
            preview.show();
            preview.setFocus();
        }
        if (pin) pin->update(); else preview.update();
    }
private slots:
    void ended(const QDBusMessage &message) {
        if (message.path() == handle)
            fail(pt::tr("Доступ до трансляції припинено. Виберіть джерело знову.",
                        "ScreenCast session closed. Choose a source again."));
    }
    void response(uint code, const QVariantMap &results, const QDBusMessage &message) {
        if (pending.isEmpty()) return;
        if (inFlight)
            earlyResponses.insert(message.path(), qMakePair(code, results));
        else if (message.path() == pending)
            applyResponse(code, results);
    }
private:
    void applyResponse(uint code, const QVariantMap &results) {
        releaseRequest(false);
        if (code) return fail(code == 1 ? pt::tr("Вибір скасовано.", "Selection cancelled.") : pt::tr("Портал відхилив запит.", "Portal rejected the request."));
        if (stage == "CreateSession") {
            const auto value = results.value("session_handle");
            const auto path = value.canConvert<QDBusObjectPath>() ? value.value<QDBusObjectPath>().path() : value.toString();
            if (path.isEmpty() || path == "/" || QDBusObjectPath(path).path().isEmpty())
                return fail(pt::tr("Портал не створив сеанс.", "Portal did not create a session."));
            handle = path;
            if (!bus.connect(portal, handle, session, "Closed", this, SLOT(ended(QDBusMessage))))
                return fail(pt::tr("Не вдалося відстежувати сеанс трансляції.", "Could not monitor the ScreenCast session."));
            ask("SelectSources", {QVariant::fromValue(QDBusObjectPath(handle))}, {{"types", 3u}, {"multiple", false}});
        } else if (stage == "SelectSources") {
            ask("Start", {QVariant::fromValue(QDBusObjectPath(handle)), QString()}, {});
        } else {
            const auto value = results.value("streams");
            if (!value.canConvert<QDBusArgument>())
                return fail(pt::tr("Портал не надав відеопотоку.", "Portal did not provide a stream."));
            const auto streams = value.value<QDBusArgument>();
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
        status->setText(pt::tr("Виберіть джерело в системному діалозі, потім закріпіть потрібну ділянку поверх вікон.",
                               "Choose a source in the system dialog, then pin a region above other windows."));
        layout->addWidget(status);
        layout->addWidget(choose);
        layout->addWidget(cancel);
        cancel->hide();
        auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), cancel);
        connect(escape, &QShortcut::activated, cancel, &QPushButton::click);
        connect(cancel, &QPushButton::clicked, this, [this] {
            fail(preview.image.isNull() ? pt::tr("Вибір скасовано.", "Selection cancelled.")
                                        : pt::tr("Трансляцію зупинено.", "Stream stopped."));
        });
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, this, &Live::timedOut);
        layout->addWidget(&preview, 1);
        preview.hide();
        resize(440, 130);
        connect(choose, &QPushButton::clicked, this, [this] {
            choose->hide();
            cancel->setText(pt::tr("Скасувати", "Cancel"));
            cancel->show();
            cancel->setFocus();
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
            pin->onReselect = [this] {
                show();
                pin->hide();
                pin.release()->deleteLater();
                preview.setFocus();
                preview.update();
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
