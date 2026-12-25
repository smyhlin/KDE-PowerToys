#pragma once

#include <QtWidgets>
#include "theme_i18n.h"

namespace pt {

inline QString modernStyleSheet(const QPalette &pal) {
    const bool dark = isDark(pal);
    const QColor winBg = pal.color(QPalette::Window);
    const QColor cardBg = dark ? pal.color(QPalette::Base).lighter(118) : QColor("#ffffff");
    const QColor subtleBg = dark ? pal.color(QPalette::Base).lighter(108) : QColor("#f5f7f9");
    const QColor cardBorder = dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 26);
    const QColor inputBg = dark ? QColor("#181b1d") : QColor("#ffffff");
    const QColor accent = pal.color(QPalette::Highlight);
    const QColor accentText = pal.color(QPalette::HighlightedText);
    const QColor muted = dark ? QColor("#9ca5ae") : QColor("#5d6770");
    const QColor hoverBg = dark ? QColor(255, 255, 255, 16) : QColor(0, 0, 0, 10);
    const QString accentTint = QString("rgba(%1,%2,%3,%4)")
                                   .arg(accent.red()).arg(accent.green()).arg(accent.blue())
                                   .arg(dark ? "0.18" : "0.11");
    const QString accentBorder = QString("rgba(%1,%2,%3,%4)")
                                     .arg(accent.red()).arg(accent.green()).arg(accent.blue())
                                     .arg(dark ? "0.55" : "0.45");

    return QString(R"(
        QWidget {
            font-size: 13px;
        }
        QMainWindow, QWidget[ptRoot="true"] {
            background: %1;
        }
        QFrame[ptCard="true"] {
            background: %2;
            border: 1px solid %3;
            border-radius: 10px;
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
            border: 2px dashed %3;
            border-radius: 12px;
        }
        QFrame[ptDropZone="true"][ptDragOver="true"] {
            background: %10;
            border: 2px dashed %6;
        }
        QLabel[ptMuted="true"] {
            color: %8;
        }
        QLabel[ptTitle="true"] {
            font-size: 18px;
            font-weight: 700;
        }
        QLabel[ptSection="true"] {
            font-size: 13px;
            font-weight: 700;
        }
        QLabel[ptDropTitle="true"] {
            font-size: 15px;
            font-weight: 700;
        }
        QLabel[ptBadge="true"] {
            background: %9;
            border: 1px solid %3;
            border-radius: 6px;
            padding: 2px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel[ptBadgeAccent="true"] {
            background: %10;
            border: 1px solid %11;
            color: %6;
            border-radius: 6px;
            padding: 2px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel[ptBadgeOk="true"] {
            background: rgba(46, 204, 113, 0.16);
            border: 1px solid rgba(46, 204, 113, 0.45);
            color: #2ecc71;
            border-radius: 6px;
            padding: 2px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel[ptBadgeErr="true"] {
            background: rgba(231, 76, 60, 0.16);
            border: 1px solid rgba(231, 76, 60, 0.45);
            color: #e74c3c;
            border-radius: 6px;
            padding: 2px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel[ptIconHolder="true"] {
            background: %9;
            border: 1px solid %3;
            border-radius: 9px;
        }
        QPushButton {
            padding: 6px 13px;
            border-radius: 7px;
            border: 1px solid %3;
            background: %2;
        }
        QPushButton:hover {
            background: %9;
            border-color: %11;
        }
        QPushButton:pressed {
            background: %10;
        }
        QPushButton:disabled {
            color: %8;
            background: %4;
            border-color: %3;
        }
        QPushButton[ptPrimary="true"]:disabled {
            color: %8;
            background: %4;
            border-color: %3;
        }
        QPushButton[ptPrimary="true"] {
            background: %6;
            color: %7;
            border: 1px solid %6;
            font-weight: 600;
        }
        QPushButton[ptPrimary="true"]:hover {
            background: %6;
            border-color: %7;
        }
        QPushButton[ptDanger="true"] {
            background: rgba(231, 76, 60, 0.16);
            color: #e74c3c;
            border: 1px solid rgba(231, 76, 60, 0.45);
            font-weight: 600;
        }
        QPushButton[ptDanger="true"]:hover {
            background: rgba(231, 76, 60, 0.28);
        }
        QPushButton[ptChip="true"] {
            padding: 4px 10px;
            border-radius: 13px;
            font-size: 12px;
            background: %4;
            border: 1px solid %3;
        }
        QPushButton[ptChip="true"]:checked {
            background: %6;
            color: %7;
            border-color: %6;
            font-weight: 600;
        }
        QLineEdit, QPlainTextEdit, QTextEdit, QComboBox, QSpinBox, QDoubleSpinBox {
            background: %5;
            border: 1px solid %3;
            border-radius: 7px;
            padding: 5px 9px;
        }
        QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {
            border-color: %6;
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
            border-bottom: 2px solid %6;
        }
        QTabBar::tab:hover:!selected {
            background: %9;
        }
        QTableWidget, QTreeWidget, QListWidget {
            background: %5;
            alternate-background-color: %4;
            border: 1px solid %3;
            border-radius: 8px;
            outline: none;
            gridline-color: %3;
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
            font-size: 12px;
        }
        QProgressBar {
            border: 1px solid %3;
            border-radius: 6px;
            background: %5;
            text-align: center;
            min-height: 16px;
        }
        QProgressBar::chunk {
            background: %6;
            border-radius: 5px;
        }
        QGroupBox {
            border: 1px solid %3;
            border-radius: 9px;
            margin-top: 10px;
            padding: 12px 10px 10px 10px;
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
        .arg(winBg.name(), cardBg.name(), cardBorder.name(QColor::HexArgb),
             subtleBg.name(), inputBg.name(), accent.name(), accentText.name(),
             muted.name(), hoverBg.name(QColor::HexArgb), accentTint, accentBorder);
}

inline QPalette applyModernStyle(QApplication &app, const QString &mode = {}) {
    const QPalette pal = applyTheme(app, mode);
    app.setStyleSheet(modernStyleSheet(pal));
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

    auto *ic = new QLabel;
    ic->setProperty("ptIconHolder", true);
    ic->setFixedSize(44, 44);
    ic->setAlignment(Qt::AlignCenter);
    ic->setPixmap(QIcon::fromTheme(iconName, QIcon::fromTheme("powertoys")).pixmap(26, 26));
    row->addWidget(ic, 0, Qt::AlignVCenter);

    auto *col = new QVBoxLayout;
    col->setSpacing(2);
    auto *t = new QLabel(titleText);
    t->setProperty("ptTitle", true);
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
        setAcceptDrops(true);
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(140);

        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(24, 24, 24, 24);
        lay->setSpacing(8);
        lay->setAlignment(Qt::AlignCenter);

        auto *ic = new QLabel;
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(QIcon::fromTheme(iconName, QIcon::fromTheme("document-open")).pixmap(42, 42));
        lay->addWidget(ic);

        auto *t = new QLabel(title);
        t->setAlignment(Qt::AlignCenter);
        t->setProperty("ptDropTitle", true);
        lay->addWidget(t);

        auto *s = new QLabel(subtitle);
        s->setAlignment(Qt::AlignCenter);
        s->setWordWrap(true);
        s->setProperty("ptMuted", true);
        lay->addWidget(s);
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) {
            setProperty("ptDragOver", true);
            style()->unpolish(this);
            style()->polish(this);
            e->acceptProposedAction();
        }
    }
    void dragLeaveEvent(QDragLeaveEvent *) override {
        setProperty("ptDragOver", false);
        style()->unpolish(this);
        style()->polish(this);
    }
    void dropEvent(QDropEvent *e) override {
        setProperty("ptDragOver", false);
        style()->unpolish(this);
        style()->polish(this);
        QStringList paths;
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile()) paths << u.toLocalFile();
        }
        if (!paths.isEmpty() && onDropped) onDropped(paths);
        e->acceptProposedAction();
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && onClicked) onClicked();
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
