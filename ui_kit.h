#pragma once

#include <QtWidgets>
#include "theme_i18n.h"

namespace pt {

// Keep the platform's font family, units and DPI scaling. Body text inherits
// directly from the application; only headings need an explicit size.
inline QString scaledFontSize(qreal factor) {
    const QFont font = QApplication::font();
    if (font.pixelSize() > 0)
        return QString::number(qMax(1, qRound(font.pixelSize() * factor))) + QStringLiteral("px");
    return QString::number(qMax(1, qRound(font.pointSizeF() * factor))) + QStringLiteral("pt");
}

struct StyleColors {
    QColor window, card, subtle, border, input, accent, accentText, muted, hover, tint, focus, accentInk;

    explicit StyleColors(const QPalette &pal)
        : window(pal.color(QPalette::Window)),
          card(detail::blend(window, pal.color(QPalette::Base), 0.55)),
          subtle(detail::blend(window, pal.color(QPalette::WindowText), 0.05)),
          border(detail::blend(window, pal.color(QPalette::WindowText), 0.24)),
          input(pal.color(QPalette::Base)),
          accent(pal.color(QPalette::Highlight)),
          accentText(detail::legible(pal.color(QPalette::HighlightedText), accent)),
          hover(detail::blend(window, pal.color(QPalette::WindowText), 0.09)),
          tint(detail::blend(window, accent, 0.12)),
          accentInk(detail::legible(accent, tint)) {
        const QColor text = pal.color(QPalette::WindowText);
        // A muted label or focus ring can sit on any of these surfaces.
        const double ink = detail::luminance(text);
        QColor surface = window;
        double least = detail::contrast(ink, detail::luminance(surface));
        for (const QColor &bg : {card, subtle, hover, tint}) {
            const double ratio = detail::contrast(ink, detail::luminance(bg));
            if (ratio < least) {
                surface = bg;
                least = ratio;
            }
        }
        muted = detail::legible(detail::blend(text, window, 0.28), surface);
        focus = detail::legible(accent, surface, 3.0);
    }
};

inline QString modernStyleSheet(const QPalette &pal) {
    const StyleColors c(pal);
    const QColor positive(46, 204, 113);
    const QColor negative(231, 76, 60);
    const QColor okBg = detail::blend(c.window, positive, 0.14);
    const QColor errBg = detail::blend(c.window, negative, 0.14);
    const QColor errHover = detail::blend(c.window, negative, 0.23);
    const QColor fieldBorder = detail::legible(pal.color(QPalette::Mid), c.input, 3.0);
    const QColor fieldFocus = detail::legible(c.accent, c.input, 3.0);

    return QStringLiteral(R"(
        QMainWindow, QWidget[ptRoot="true"] {
            background: %1;
        }
        QFrame[ptCard="true"] {
            background: %2;
            border: 1px solid %3;
            border-radius: 7px;
        }
        QFrame[ptSubtleCard="true"] {
            background: %4;
            border: 1px solid %3;
            border-radius: 9px;
        }
        QFrame[ptBanner="true"] {
            background: %10;
            border: 1px solid %11;
            border-radius: 10px;
        }
        QFrame[ptDropZone="true"] {
            background: %4;
            border: 2px dashed %11;
            border-radius: 12px;
        }
        QFrame[ptDropZone="true"][ptDragOver="true"] {
            background: %10;
        }
        QFrame[ptDropZone="true"]:focus {
            border: 2px solid %11;
        }
        QLabel[ptMuted="true"] {
            color: %8;
        }
        QLabel[ptTitle="true"] {
            font-size: %12;
            font-weight: 700;
        }
        QLabel[ptSection="true"] {
            font-weight: 700;
        }
        QLabel[ptDropTitle="true"] {
            font-size: %13;
            font-weight: 700;
        }
        QLabel[ptBadge="true"], QLabel[ptBadgeAccent="true"],
        QLabel[ptBadgeOk="true"], QLabel[ptBadgeErr="true"] {
            background: %9;
            border: 1px solid %3;
            border-radius: 6px;
            padding: 2px 8px;
            font-weight: 600;
        }
        QLabel[ptBadgeAccent="true"] {
            background: %10;
            border-color: %11;
            color: %14;
        }
        QLabel[ptBadgeOk="true"] {
            background: %15;
            border-color: %16;
            color: %16;
        }
        QLabel[ptBadgeErr="true"] {
            background: %17;
            border-color: %18;
            color: %18;
        }
        QLabel[ptIconHolder="true"] {
            background: transparent;
            border: none;
        }
        QPushButton {
            padding: 6px 13px;
            border-radius: 7px;
            border: 1px solid %19;
            background: %2;
            color: palette(window-text);
        }
        QPushButton:hover {
            background: %9;
            border-color: %11;
        }
        QPushButton:pressed {
            background: %10;
        }
        QPushButton[ptChip="true"] {
            padding: 4px 10px;
            border-radius: 13px;
            background: %4;
        }
        QPushButton[ptPrimary="true"], QPushButton[ptChip="true"]:checked {
            background: %6;
            color: %7;
            border-color: %6;
            font-weight: 600;
        }
        QPushButton[ptPrimary="true"]:hover {
            border-color: %7;
        }
        QPushButton[ptDanger="true"] {
            background: %17;
            color: %18;
            border-color: %18;
            font-weight: 600;
        }
        QPushButton[ptDanger="true"]:hover {
            background: %20;
            color: %21;
        }
        QPushButton:disabled, QPushButton[ptDanger="true"]:disabled,
        QPushButton[ptPrimary="true"]:disabled, QPushButton[ptChip="true"]:disabled {
            color: %8;
            background: %4;
            border-color: %3;
        }
        QPushButton:focus, QPushButton[ptDanger="true"]:focus,
        QPushButton[ptPrimary="true"]:focus, QPushButton[ptChip="true"]:focus {
            padding: 5px 12px;
            border: 2px solid %11;
        }
        QPushButton[ptChip="true"]:focus {
            padding: 3px 9px;
        }
        QPushButton[ptPrimary="true"]:focus, QPushButton[ptChip="true"]:checked:focus {
            border-color: %7;
        }
        QToolButton:focus {
            border: 2px solid %11;
        }
        QLineEdit, QPlainTextEdit, QTextEdit, QComboBox, QSpinBox, QDoubleSpinBox {
            background: %5;
            color: palette(text);
            selection-background-color: %6;
            selection-color: %7;
            border: 1px solid %22;
            border-radius: 7px;
            padding: 5px 9px;
        }
        QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus, QComboBox:focus,
        QSpinBox:focus, QDoubleSpinBox:focus {
            padding: 4px 8px;
            border: 2px solid %23;
        }
        QTabWidget::pane {
            border: 1px solid %3;
            border-radius: 10px;
            background: %2;
            top: -1px;
        }
        QTabBar::tab {
            background: %4;
            border: 1px solid %3;
            border-bottom: none;
            border-top-left-radius: 8px;
            border-top-right-radius: 8px;
            padding: 7px 14px;
            margin-right: 4px;
            color: %8;
        }
        QTabBar::tab:selected {
            background: %2;
            color: palette(window-text);
            font-weight: 600;
            border-bottom: 2px solid %11;
        }
        QTabBar::tab:selected:focus {
            border: 2px solid %11;
        }
        QTabBar::tab:hover:!selected {
            background: %9;
        }
        QTableWidget, QTreeWidget, QListWidget {
            background: %5;
            alternate-background-color: palette(alternate-base);
            border: 1px solid %22;
            border-radius: 8px;
            gridline-color: %3;
        }
        QTableWidget:focus, QTreeWidget:focus, QListWidget:focus {
            border: 2px solid %23;
        }
        QTableWidget::item, QTreeWidget::item, QListWidget::item {
            padding: 5px 8px;
            border-radius: 5px;
        }
        QTableWidget::item:selected, QTreeWidget::item:selected, QListWidget::item:selected {
            background: %6;
            color: %7;
        }
        QHeaderView::section {
            background: %4;
            border: none;
            border-bottom: 1px solid %3;
            border-right: 1px solid %3;
            padding: 6px 8px;
            font-weight: 600;
        }
        QProgressBar {
            border: 1px solid %3;
            border-radius: 6px;
            background: %5;
            text-align: center;
            min-height: 1.2em;
        }
        QProgressBar::chunk {
            background: %6;
            border-radius: 5px;
        }
        QGroupBox {
            border: 1px solid %3;
            border-radius: 9px;
            margin-top: 0.8em;
            padding: 1em 10px 10px 10px;
            background: %2;
            font-weight: 600;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 12px;
            padding: 0 6px;
        }
        QScrollArea {
            border: none;
            background: transparent;
        }
        QSplitter::handle {
            background: %3;
            width: 2px;
            height: 2px;
        }
    )")
        .arg(c.window.name(), c.card.name(), c.border.name(), c.subtle.name(), c.input.name(),
             c.accent.name(), c.accentText.name(), c.muted.name(), c.hover.name(), c.tint.name(),
             c.focus.name(), scaledFontSize(1.35), scaledFontSize(1.15), c.accentInk.name(),
             okBg.name(), detail::legible(positive, okBg).name(),
             errBg.name(), detail::legible(negative, errBg).name(),
             detail::legible(pal.color(QPalette::Mid), c.card, 3.0).name(),
             errHover.name(), detail::legible(negative, errHover).name(),
             fieldBorder.name(), fieldFocus.name());
}

namespace detail {
// QSS resolves derived colors and heading sizes to literals. Refresh them
// after Qt has dispatched a desktop palette or font change.
class StyleRefresh final : public QObject {
public:
    explicit StyleRefresh(QApplication &app) : QObject(&app) {
        app.installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == parent() && !pending &&
            (event->type() == QEvent::ApplicationPaletteChange ||
             event->type() == QEvent::ApplicationFontChange)) {
            pending = true;
            QTimer::singleShot(0, this, [this] {
                const QString sheet = modernStyleSheet(qApp->palette());
                if (qApp->styleSheet() != sheet) qApp->setStyleSheet(sheet);
                pending = false;
            });
        }
        return false;
    }

private:
    bool pending = false;
};
} // namespace detail

inline QPalette applyModernStyle(QApplication &app, const QString &mode = {}) {
    const QPalette pal = applyTheme(app, mode);
    app.setStyleSheet(modernStyleSheet(pal));
    static QPointer<detail::StyleRefresh> refresh;
    if (!refresh) refresh = new detail::StyleRefresh(app);
    return pal;
}

inline QFrame *makeCard(QWidget *parent = nullptr, bool subtle = false) {
    auto *f = new QFrame(parent);
    f->setProperty(subtle ? "ptSubtleCard" : "ptCard", true);
    return f;
}

inline QLabel *makeBadge(const QString &text, const char *prop = "ptBadge") {
    auto *l = new QLabel(text);
    l->setProperty(prop, true);
    l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return l;
}

inline QWidget *makeHeader(const QString &iconName, const QString &titleText,
                           const QString &subtitleText, const QList<QWidget *> &rightWidgets = {}) {
    auto *wrap = new QWidget;
    auto *row = new QHBoxLayout(wrap);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(12);

    const QPixmap icon = QIcon::fromTheme(iconName, QIcon::fromTheme("powertoys")).pixmap(26, 26);
    if (!icon.isNull()) {
        auto *ic = new QLabel;
        ic->setProperty("ptIconHolder", true);
        ic->setFixedSize(44, 44);
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(icon);
        row->addWidget(ic, 0, Qt::AlignVCenter);
    }

    auto *col = new QVBoxLayout;
    col->setSpacing(2);
    auto *t = new QLabel(titleText);
    t->setProperty("ptTitle", true);
    t->setWordWrap(true);
    col->addWidget(t);
    if (!subtitleText.isEmpty()) {
        auto *s = new QLabel(subtitleText);
        s->setProperty("ptMuted", true);
        s->setWordWrap(true);
        col->addWidget(s);
    }
    row->addLayout(col, 1);

    for (auto *w : rightWidgets) {
        if (w) row->addWidget(w, 0, Qt::AlignVCenter);
    }
    return wrap;
}

inline QString formatBytes(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("0 B");
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double val = double(bytes);
    int u = 0;
    while (val >= 1024.0 && u < 4) {
        val /= 1024.0;
        ++u;
    }
    return u == 0 ? QString("%1 B").arg(bytes)
                  : QString("%1 %2").arg(val, 0, 'f', val < 10.0 ? 2 : 1).arg(units[u]);
}

inline void revealInDolphin(const QString &path) {
    if (path.isEmpty()) return;
    QFileInfo fi(path);
    if (fi.isDir()) {
        QProcess::startDetached("dolphin", {fi.absoluteFilePath()});
    } else {
        QProcess::startDetached("dolphin", {"--select", fi.absoluteFilePath()});
    }
}

class DropArea : public QFrame {
public:
    std::function<void(const QStringList &)> onDropped;
    std::function<void()> onClicked;

    DropArea(const QString &iconName, const QString &title, const QString &subtitle, QWidget *parent = nullptr)
        : QFrame(parent) {
        setProperty("ptDropZone", true);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(title);
        setAccessibleDescription(subtitle);
        setAcceptDrops(true);
        setCursor(Qt::PointingHandCursor);
        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(16, 16, 16, 16);
        lay->setSpacing(6);
        lay->setAlignment(Qt::AlignCenter);

        auto *ic = new QLabel;
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(QIcon::fromTheme(iconName, QIcon::fromTheme("document-open")).pixmap(32, 32));
        lay->addWidget(ic);

        auto *t = new QLabel(title);
        t->setAlignment(Qt::AlignCenter);
        t->setProperty("ptDropTitle", true);
        t->setWordWrap(true);
        lay->addWidget(t);

        auto *s = new QLabel(subtitle);
        s->setAlignment(Qt::AlignCenter);
        s->setWordWrap(true);
        s->setProperty("ptMuted", true);
        lay->addWidget(s);
    }

protected:
    void highlightDrop(bool active) {
        setProperty("ptDragOver", active);
        style()->unpolish(this);
        style()->polish(this);
        update();
    }
    bool acceptFiles(QDropEvent *event, const QList<QUrl> &urls) const {
        // Opening paths must never ask the source to delete originals.
        if (!onDropped || !(event->possibleActions() & Qt::CopyAction) || urls.isEmpty()) return false;
        for (const auto &url : urls)
            if (!url.isLocalFile() || url.path().isEmpty()) return false;
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return true;
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (acceptFiles(e, e->mimeData()->urls())) highlightDrop(true);
    }
    void dragLeaveEvent(QDragLeaveEvent *) override {
        highlightDrop(false);
    }
    void dropEvent(QDropEvent *e) override {
        highlightDrop(false);
        const auto urls = e->mimeData()->urls();
        if (!acceptFiles(e, urls)) return;
        QStringList paths;
        paths.reserve(urls.size());
        for (const auto &url : urls) paths << url.toLocalFile();
        onDropped(paths);
    }
    void keyPressEvent(QKeyEvent *e) override {
        if (onClicked && e->modifiers() == Qt::NoModifier &&
            (e->key() == Qt::Key_Space || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
            e->accept();
            if (!e->isAutoRepeat()) onClicked();
            return;
        }
        QFrame::keyPressEvent(e);
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && onClicked) {
            e->accept();
            onClicked();
            return;
        }
        QFrame::mousePressEvent(e);
    }
};

inline QFrame *makeCheckerboardPreview(QLabel *&imgLabelOut, int minH = 240) {
    auto *frame = new QFrame;
    frame->setProperty("ptSubtleCard", true);
    frame->setMinimumHeight(minH);
    auto *l = new QVBoxLayout(frame);
    l->setContentsMargins(10, 10, 10, 10);
    imgLabelOut = new QLabel;
    imgLabelOut->setAlignment(Qt::AlignCenter);
    imgLabelOut->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    l->addWidget(imgLabelOut, 1);
    return frame;
}

inline QPixmap compositeOnCheckerboard(const QImage &src, const QSize &maxSize) {
    if (src.isNull() || maxSize.isEmpty()) return {};
    const QImage scaled = src.scaled(maxSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (scaled.isNull() || scaled.size().isEmpty()) return {};
    QPixmap out(scaled.size());
    QPainter p(&out);
    const int tile = 10;
    const QColor c1(170, 170, 170), c2(125, 125, 125);
    for (int y = 0; y < out.height(); y += tile) {
        for (int x = 0; x < out.width(); x += tile) {
            p.fillRect(x, y, tile, tile, ((x / tile + y / tile) & 1) ? c1 : c2);
        }
    }
    p.drawImage(0, 0, scaled);
    return out;
}

} // namespace pt
