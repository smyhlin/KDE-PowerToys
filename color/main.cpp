#include <QtWidgets>
#include <QtDBus>
#include <QUuid>
#include <cmath>
#include <numbers>
#include <optional>
#include "../ui_kit.h"

namespace {

double srgbToLinear(double c) {
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor &c) {
    const double r = srgbToLinear(c.redF());
    const double g = srgbToLinear(c.greenF());
    const double b = srgbToLinear(c.blueF());
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

double contrastRatio(const QColor &a, const QColor &b) {
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    const double hi = std::max(la, lb);
    const double lo = std::min(la, lb);
    return (hi + 0.05) / (lo + 0.05);
}

QString formatOklch(const QColor &c) {
    const double r = srgbToLinear(c.redF());
    const double g = srgbToLinear(c.greenF());
    const double b = srgbToLinear(c.blueF());

    const double l = 0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b;
    const double m = 0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b;
    const double s = 0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b;

    const double l_ = std::cbrt(l);
    const double m_ = std::cbrt(m);
    const double s_ = std::cbrt(s);

    const double L = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
    const double A = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
    const double B = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;

    const double C = std::hypot(A, B);
    double H = std::atan2(B, A) * (180.0 / std::numbers::pi);
    if (H < 0.0) H += 360.0;
    if (C < 1e-4) H = 0.0;

    return QString("oklch(%1% %2 %3)")
        .arg(L * 100.0, 0, 'f', 1)
        .arg(C, 0, 'f', 3)
        .arg(H, 0, 'f', 1);
}

QString formatHsl(const QColor &c) {
    int h = c.hslHue();
    if (h < 0) h = 0;
    const int s = qRound(c.hslSaturationF() * 100.0);
    const int l = qRound(c.lightnessF() * 100.0);
    return QString("hsl(%1, %2%, %3%)").arg(h).arg(s).arg(l);
}

QString wcagBadge(double ratio) {
    if (ratio >= 7.0) return QStringLiteral("AAA");
    if (ratio >= 4.5) return QStringLiteral("AA");
    if (ratio >= 3.0) return QStringLiteral("AA Large");
    return QStringLiteral("Fail");
}

class PortalColorWaiter : public QObject {
    Q_OBJECT
public:
    std::optional<QColor> color;
    QEventLoop loop;

public slots:
    void onResponse(uint code, const QVariantMap &results) {
        if (code == 0 && results.contains("color")) {
            const QVariant v = results.value("color");
            if (v.canConvert<QDBusArgument>()) {
                const auto arg = v.value<QDBusArgument>();
                if (arg.currentType() == QDBusArgument::StructureType) {
                    double r = 0.0, g = 0.0, b = 0.0;
                    arg.beginStructure();
                    arg >> r >> g >> b;
                    arg.endStructure();
                    color = QColor::fromRgbF(
                        float(qBound(0.0, r, 1.0)),
                        float(qBound(0.0, g, 1.0)),
                        float(qBound(0.0, b, 1.0)));
                }
            }
        }
        loop.quit();
    }
};

std::optional<QColor> pickViaPortal() {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || bus.baseService().isEmpty()) return std::nullopt;
    const QString token = "ptcol" + QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString expectedPath = QString("/org/freedesktop/portal/desktop/request/%1/%2")
                                     .arg(bus.baseService().mid(1).replace('.', '_'), token);
    PortalColorWaiter waiter;
    if (!bus.connect("org.freedesktop.portal.Desktop", expectedPath,
                     "org.freedesktop.portal.Request", "Response",
                     &waiter, SLOT(onResponse(uint,QVariantMap)))) {
        return std::nullopt;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Screenshot", "PickColor");
    call << QString() << QVariantMap{{"handle_token", token}};
    QDBusReply<QDBusObjectPath> reply = bus.call(call, QDBus::Block, 5000);
    if (!reply.isValid()) {
        bus.disconnect("org.freedesktop.portal.Desktop", expectedPath,
                       "org.freedesktop.portal.Request", "Response",
                       &waiter, SLOT(onResponse(uint,QVariantMap)));
        return std::nullopt;
    }
    QTimer::singleShot(60000, &waiter.loop, &QEventLoop::quit);
    waiter.loop.exec();
    bus.disconnect("org.freedesktop.portal.Desktop", expectedPath,
                   "org.freedesktop.portal.Request", "Response",
                   &waiter, SLOT(onResponse(uint,QVariantMap)));
    return waiter.color;
}

std::optional<QColor> pickViaKWin() {
    QDBusMessage call = QDBusMessage::createMethodCall(
        "org.kde.KWin", "/ColorPicker", "org.kde.kwin.ColorPicker", "pick");
    QDBusMessage reply = QDBusConnection::sessionBus().call(call, QDBus::Block, 60000);
    if (reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty()) {
        const QVariant arg = reply.arguments().first();
        if (arg.canConvert<QDBusArgument>()) {
            const auto dbusArg = arg.value<QDBusArgument>();
            if (dbusArg.currentType() == QDBusArgument::StructureType) {
                quint32 rgba = 0;
                dbusArg.beginStructure();
                dbusArg >> rgba;
                dbusArg.endStructure();
                return QColor::fromRgba(rgba);
            }
        }
        if (arg.canConvert<quint32>()) {
            return QColor::fromRgba(arg.toUInt());
        }
        return std::nullopt;
    }
    // Fall back to XDG Desktop Portal Screenshot.PickColor if KWin ColorPicker is unavailable
    if (reply.errorName() == "org.freedesktop.DBus.Error.ServiceUnknown" ||
        reply.errorName() == "org.freedesktop.DBus.Error.UnknownObject" ||
        reply.errorName() == "org.freedesktop.DBus.Error.UnknownInterface") {
        return pickViaPortal();
    }
    return std::nullopt;
}

void copyText(const QString &text) {
    if (auto *cb = QApplication::clipboard()) {
        cb->setText(text);
    }
    if (!QStandardPaths::findExecutable("wl-copy").isEmpty()) {
        QProcess p;
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start("wl-copy", {});
        if (p.waitForStarted(800)) {
            p.write(text.toUtf8());
            p.waitForBytesWritten(800);
            p.closeWriteChannel();
            p.waitForFinished(1000);
        }
    }
}

class ColorWindow final : public QWidget {
public:
    explicit ColorWindow(const QColor &initial = QColor("#3daee9")) {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Піпетка кольорів і контраст WCAG", "Color Picker & WCAG Contrast"));
        setWindowIcon(QIcon::fromTheme("color-picker"));
        resize(540, 560);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(12);

        // Top swatch + buttons
        auto *top = new QHBoxLayout();
        swatch_ = new QFrame();
        swatch_->setFixedSize(96, 96);
        swatch_->setFrameShape(QFrame::StyledPanel);

        auto *topRight = new QVBoxLayout();
        hexTitle_ = new QLabel();
        QFont f = hexTitle_->font();
        f.setPointSize(f.pointSize() > 0 ? f.pointSize() + 6 : 16);
        f.setBold(true);
        hexTitle_->setFont(f);

        auto *btnRow = new QHBoxLayout();
        auto *pickBtn = new QPushButton(QIcon::fromTheme("color-picker"),
                                        pt::tr("Вибрати з екрана (Wayland)", "Pick from Screen (Wayland)"));
        pickBtn->setProperty("ptPrimary", true);
        pickBtn->setDefault(true);
        auto *dlgBtn = new QPushButton(QIcon::fromTheme("color-management"),
                                       pt::tr("Палітра…", "Dialog…"));
        btnRow->addWidget(pickBtn);
        btnRow->addWidget(dlgBtn);

        topRight->addWidget(hexTitle_);
        topRight->addLayout(btnRow);
        topRight->addStretch();

        top->addWidget(swatch_);
        top->addLayout(topRight, 1);
        root->addLayout(top);

        // Formats grid
        auto *formatsGroup = new QGroupBox(pt::tr("Формати кольору (1 клік — копіювати)", "Color Formats (1-click copy)"));
        auto *grid = new QGridLayout(formatsGroup);
        grid->setSpacing(8);
        const QStringList labels = {"HEX", "RGB", "HSL", "OKLCH", "Qt QColor", "CSS Var"};
        for (int i = 0; i < labels.size(); ++i) {
            grid->addWidget(new QLabel(labels[i]), i, 0);
            auto *ed = new QLineEdit();
            ed->setReadOnly(true);
            auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати", "Copy"));
            grid->addWidget(ed, i, 1);
            grid->addWidget(copyBtn, i, 2);
            formatEdits_.append(ed);
            connect(copyBtn, &QPushButton::clicked, this, [this, ed] {
                copyText(ed->text());
                status_->setText(pt::tr("Скопійовано: %1", "Copied: %1").arg(ed->text()));
            });
        }
        root->addWidget(formatsGroup);

        // WCAG Contrast box
        auto *wcagGroup = new QGroupBox(pt::tr("Контрастність WCAG 2.1", "WCAG 2.1 Contrast"));
        auto *wcagLay = new QVBoxLayout(wcagGroup);
        wcagLight_ = new QLabel();
        wcagDark_ = new QLabel();
        wcagPrev_ = new QLabel();
        wcagLay->addWidget(wcagLight_);
        wcagLay->addWidget(wcagDark_);
        wcagLay->addWidget(wcagPrev_);
        root->addWidget(wcagGroup);

        // History palette
        auto *histGroup = new QGroupBox(pt::tr("Останні кольори", "Recent Palette"));
        histLay_ = new QHBoxLayout(histGroup);
        histLay_->setSpacing(6);
        root->addWidget(histGroup);

        status_ = new QLabel(pt::tr("Натисніть «Вибрати з екрана» або Meta+Shift+C.",
                                    "Click \"Pick from Screen\" or press Meta+Shift+C."));
        status_->setProperty("ptMuted", true);
        root->addWidget(status_);

        loadHistory();
        setColor(initial, false);

        connect(pickBtn, &QPushButton::clicked, this, &ColorWindow::pickNow);
        connect(dlgBtn, &QPushButton::clicked, this, [this] {
            const QColor c = QColorDialog::getColor(current_, this, pt::tr("Обрати колір", "Choose Color"));
            if (c.isValid()) {
                setColor(c, true);
                copyText(c.name(QColor::HexRgb));
                status_->setText(pt::tr("Обрано і скопійовано: %1", "Selected and copied: %1").arg(c.name()));
            }
        });
    }

    void pickNow() {
        hide();
        // Give the Wayland compositor a moment to unmap this window before invoking the screen eyedropper
        QEventLoop delay;
        QTimer::singleShot(140, &delay, &QEventLoop::quit);
        delay.exec();

        const auto picked = pickViaKWin();
        show();
        raise();
        activateWindow();
        if (picked.has_value() && picked->isValid()) {
            setColor(*picked, true);
            copyText(picked->name(QColor::HexRgb));
            status_->setText(pt::tr("Скопійовано HEX: %1", "Copied HEX: %1").arg(picked->name()));
        } else {
            status_->setText(pt::tr("Вибір кольору скасовано.", "Color pick cancelled."));
        }
    }

    void showPickedStatus(const QColor &c) {
        status_->setText(pt::tr("Скопійовано HEX: %1", "Copied HEX: %1").arg(c.name(QColor::HexRgb)));
    }

    void setColor(const QColor &c, bool recordHistory) {
        if (!c.isValid()) return;
        if (current_.isValid() && current_ != c) previous_ = current_;
        current_ = c;

        const QString hex = c.name(QColor::HexRgb);
        hexTitle_->setText(hex.toUpper());
        swatch_->setStyleSheet(QString("background-color: %1; border-radius: 10px; border: 1px solid rgba(128,128,128,0.45);").arg(hex));

        formatEdits_[0]->setText(hex);
        formatEdits_[1]->setText(QString("rgb(%1, %2, %3)").arg(c.red()).arg(c.green()).arg(c.blue()));
        formatEdits_[2]->setText(formatHsl(c));
        formatEdits_[3]->setText(formatOklch(c));
        formatEdits_[4]->setText(QString("QColor(%1, %2, %3)").arg(c.red()).arg(c.green()).arg(c.blue()));
        formatEdits_[5]->setText(QString("--color-accent: %1;").arg(hex));

        const double onWhite = contrastRatio(c, QColor("#ffffff"));
        const double onDark = contrastRatio(c, QColor("#232629"));
        const double onPrev = contrastRatio(c, previous_);

        wcagLight_->setText(pt::tr("Проти білого (#ffffff): %1:1  [%2]", "Against white (#ffffff): %1:1  [%2]")
                                .arg(onWhite, 0, 'f', 2).arg(wcagBadge(onWhite)));
        wcagDark_->setText(pt::tr("Проти Breeze Dark (#232629): %1:1  [%2]", "Against Breeze Dark (#232629): %1:1  [%2]")
                               .arg(onDark, 0, 'f', 2).arg(wcagBadge(onDark)));
        wcagPrev_->setText(pt::tr("Проти попереднього (%1): %2:1  [%3]", "Against previous (%1): %2:1  [%3]")
                               .arg(previous_.name()).arg(onPrev, 0, 'f', 2).arg(wcagBadge(onPrev)));

        if (recordHistory) {
            history_.removeAll(hex);
            history_.prepend(hex);
            while (history_.size() > 12) history_.removeLast();
            saveHistory();
            rebuildHistoryBar();
        }
    }

private:
    void loadHistory() {
        QSettings s("KDEPowerToys", "pt-color");
        history_ = s.value("history").toStringList();
        if (history_.isEmpty()) {
            history_ = {"#3daee9", "#9b59b6", "#2ecc71", "#f39c12", "#e74c3c", "#232629"};
        }
        rebuildHistoryBar();
    }

    void saveHistory() {
        QSettings s("KDEPowerToys", "pt-color");
        s.setValue("history", history_);
    }

    void rebuildHistoryBar() {
        while (auto *item = histLay_->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        for (const QString &hex : history_) {
            auto *btn = new QPushButton();
            btn->setFixedSize(30, 30);
            btn->setToolTip(hex);
            btn->setCursor(Qt::PointingHandCursor);
            btn->setStyleSheet(QString("background-color: %1; border-radius: 6px; border: 1px solid rgba(128,128,128,0.45);").arg(hex));
            connect(btn, &QPushButton::clicked, this, [this, hex] {
                setColor(QColor(hex), false);
                copyText(hex);
                status_->setText(pt::tr("Скопійовано з історії: %1", "Copied from history: %1").arg(hex));
            });
            histLay_->addWidget(btn);
        }
        histLay_->addStretch();
    }

    QColor current_;
    QColor previous_{"#232629"};
    QStringList history_;
    QFrame *swatch_ = nullptr;
    QLabel *hexTitle_ = nullptr;
    QList<QLineEdit *> formatEdits_;
    QLabel *wcagLight_ = nullptr;
    QLabel *wcagDark_ = nullptr;
    QLabel *wcagPrev_ = nullptr;
    QHBoxLayout *histLay_ = nullptr;
    QLabel *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-color");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    const QStringList args = app.arguments();
    if (args.contains("--test-format")) {
        const int idx = args.indexOf("--test-format");
        const QColor c(args.value(idx + 1, "#3daee9"));
        if (!c.isValid()) {
            QTextStream(stderr) << "Invalid color\n";
            return 2;
        }
        QTextStream out(stdout);
        out << c.name() << " | " << formatHsl(c) << " | " << formatOklch(c)
            << " | contrast=" << QString::number(contrastRatio(c, QColor("#232629")), 'f', 2) << '\n';
        return 0;
    }

    QColor initial("#3daee9");
    bool pickedNow = false;
    if (args.contains("--pick")) {
        if (const auto c = pickViaKWin(); c.has_value() && c->isValid()) {
            initial = *c;
            copyText(initial.name(QColor::HexRgb));
            pickedNow = true;
        } else {
            return 0;
        }
    }

    ColorWindow w(initial);
    if (pickedNow) {
        w.setColor(initial, true);
        w.showPickedStatus(initial);
    }
    w.show();
    return app.exec();
}

#include "main.moc"
