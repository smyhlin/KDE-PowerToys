#pragma once

#include <LayerShellQt/Window>
#include <QGuiApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QScreen>
#include <QStyle>
#include <QToolButton>
#include <QWindow>

namespace pt {

// A normal xdg_toplevel cannot request keep-above on Wayland. Give only the
// pinned view a layer surface, leaving the panel and source picker as windows.
class PinnedSurface : public QLabel {
    using Layer = LayerShellQt::Window;
    Layer *layer = nullptr;
    QPoint grabPoint;
    QPoint offset{32, 60};
    QToolButton *closeButton;

    void place() {
        if (!layer) return;
        const QSize area = safeScreenSize();
        offset.setX(qBound(0, offset.x(), qMax(0, area.width() - width())));
        offset.setY(qBound(0, offset.y(), qMax(0, area.height() - height())));
        layer->setMargins({offset.x(), offset.y(), 0, 0});
        update();
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return QLabel::mousePressEvent(event);
        grabPoint = event->pos();
        if (!layer && windowHandle()) windowHandle()->startSystemMove();
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (layer && event->buttons().testFlag(Qt::LeftButton)) {
            offset += event->pos() - grabPoint;
            place();
        }
    }
    void enterEvent(QEnterEvent *event) override {
        QLabel::enterEvent(event);
        closeButton->show();
    }
    void leaveEvent(QEvent *event) override {
        QLabel::leaveEvent(event);
        closeButton->hide();
    }

protected:
    QSize safeScreenSize() const {
        const auto *sc = screen() ? screen() : QGuiApplication::primaryScreen();
        return sc ? sc->size() : QSize(1920, 1080);
    }

public:
    PinnedSurface(const QString &scope, const QString &closeText)
        : QLabel(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), closeButton(new QToolButton(this)) {
        setCursor(Qt::SizeAllCursor);
        closeButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
        closeButton->setToolTip(closeText);
        closeButton->setAccessibleName(closeText);
        closeButton->setCursor(Qt::ArrowCursor);
        closeButton->hide();
        connect(closeButton, &QToolButton::clicked, this, &QWidget::close);
        addAction(closeText, QKeySequence(Qt::Key_Escape), this, &QWidget::close);
        if (!QGuiApplication::platformName().startsWith("wayland")) return;
        winId();
        if (!windowHandle()) return;
        layer = Layer::get(windowHandle());
        if (!layer) return;
        layer->setScope(scope);
        layer->setLayer(Layer::LayerOverlay);
        layer->setAnchors({Layer::AnchorTop, Layer::AnchorLeft});
        layer->setExclusiveZone(-1);
        layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
        layer->setCloseOnDismissed(true);
    }

    void resizePin(const QSize &size) {
        setFixedSize(size.expandedTo(closeButton->sizeHint() + QSize(8, 8)));
        closeButton->resize(closeButton->sizeHint());
        closeButton->move(width() - closeButton->width() - 4, 4);
        if (layer) layer->setDesiredSize(this->size());
        place();
    }
};

} // namespace pt
