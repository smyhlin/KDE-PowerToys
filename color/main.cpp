#include <QtWidgets>
#include <QtDBus>
#include <QUuid>
#include <cmath>
#include <numbers>
#include "../ui_kit.h"
#include "../clipboard.h"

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
    if (ratio >= 3.0) return pt::tr("AA для великого тексту", "AA Large");
    return pt::tr("Недостатньо", "Fail");
}

class ScreenPicker final : public QObject {
    Q_OBJECT
    static constexpr auto portal = "org.freedesktop.portal.Desktop";
    static constexpr auto request = "org.freedesktop.portal.Request";
    QDBusConnection bus = QDBusConnection::sessionBus();
    QTimer deadline;
    QString pending;
    bool waitingForHandle = false;
    QHash<QString, QPair<uint, QVariantMap>> earlyResponses;

    void closeRequest() {
        if (pending.isEmpty()) return;
        bus.send(QDBusMessage::createMethodCall(portal, pending, request, "Close"));
        pending.clear();
    }

    void finish(const QColor &color = {}, const QString &error = {}) {
        deadline.stop();
        closeRequest();
        deleteLater();
        emit finished(color, error);
    }

    void timedOut() {
        finish({}, pt::tr("Час очікування вибору кольору минув. Спробуйте ще раз.",
                          "Color selection timed out. Try again."));
    }

    void dbusError(const QDBusError &error) {
        if (error.name() == "org.kde.kwin.ColorPicker.Error.Cancelled" ||
            error.name() == "org.freedesktop.portal.Error.Cancelled")
            return finish();
        if (error.type() == QDBusError::NoReply || error.type() == QDBusError::Timeout ||
            error.type() == QDBusError::TimedOut)
            return timedOut();
        finish({}, pt::tr("Не вдалося вибрати колір з екрана: %1", "Screen color picker failed: %1")
                       .arg(error.message().isEmpty() ? error.name() : error.message()));
    }

    void pickViaPortal() {
        // Older portals can choose a different path and emit Response before the
        // method reply is dispatched. Subscribe first, then match the returned path.
        if (!bus.connect(portal, {}, request, "Response", this, SLOT(response(uint,QVariantMap,QDBusMessage))))
            return finish({}, pt::tr("Не вдалося підключитися до порталу вибору кольору.",
                                     "Could not connect to the color picker portal."));
        const QString token = "ptcol" + QUuid::createUuid().toString(QUuid::Id128);
        pending = QString("/org/freedesktop/portal/desktop/request/%1/%2")
                      .arg(bus.baseService().mid(1).replace('.', '_'), token);
        waitingForHandle = true;
        auto call = QDBusMessage::createMethodCall(portal, "/org/freedesktop/portal/desktop",
                                                   "org.freedesktop.portal.Screenshot", "PickColor");
        call << QString() << QVariantMap{{"handle_token", token}};
        auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 5000), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *done) {
            const QDBusPendingReply<QDBusObjectPath> reply = *done;
            done->deleteLater();
            waitingForHandle = false;
            if (reply.isError()) return dbusError(reply.error());
            const QString path = reply.value().path();
            if (path.isEmpty() || path == "/")
                return finish({}, pt::tr("Портал повернув некоректний ідентифікатор запиту.",
                                         "The portal returned an invalid request handle."));
            pending = path;
            if (earlyResponses.contains(path)) {
                const auto result = earlyResponses.take(path);
                return applyResponse(result.first, result.second);
            }
            earlyResponses.clear();
            deadline.start(60000);
        });
    }

    void applyResponse(uint code, const QVariantMap &results) {
        pending.clear(); // Response closes the portal request.
        if (code == 1) return finish();
        if (code != 0)
            return finish({}, pt::tr("Портал відхилив запит. Перевірте дозвіл на знімки екрана.",
                                     "The portal rejected the request. Check screenshot permissions."));
        const auto value = results.value("color");
        if (value.canConvert<QDBusArgument>()) {
            const auto arg = value.value<QDBusArgument>();
            if (arg.currentSignature() == "(ddd)") {
                double r = 0, g = 0, b = 0;
                arg.beginStructure();
                arg >> r >> g >> b;
                arg.endStructure();
                if (r >= 0 && r <= 1 && g >= 0 && g <= 1 && b >= 0 && b <= 1)
                    return finish(QColor::fromRgbF(float(r), float(g), float(b)));
            }
        }
        finish({}, pt::tr("Портал не повернув коректного кольору.", "The portal did not return a valid color."));
    }

private slots:
    void response(uint code, const QVariantMap &results, const QDBusMessage &message) {
        if (pending.isEmpty()) return;
        if (waitingForHandle)
            earlyResponses.insert(message.path(), qMakePair(code, results));
        else if (message.path() == pending)
            applyResponse(code, results);
    }

signals:
    void finished(const QColor &color, const QString &error);

public:
    explicit ScreenPicker(QObject *parent) : QObject(parent) {
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, this, &ScreenPicker::timedOut);
    }
    ~ScreenPicker() override { closeRequest(); }

    void start() {
        if (!bus.isConnected() || bus.baseService().isEmpty())
            return finish({}, pt::tr("Сеансова шина D-Bus недоступна.", "Session D-Bus is unavailable."));
        const auto call = QDBusMessage::createMethodCall(
            "org.kde.KWin", "/ColorPicker", "org.kde.kwin.ColorPicker", "pick");
        auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 60000), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *done) {
            const auto reply = done->reply();
            done->deleteLater();
            if (reply.type() == QDBusMessage::ErrorMessage) {
                const auto name = reply.errorName();
                if (name == "org.freedesktop.DBus.Error.ServiceUnknown" ||
                    name == "org.freedesktop.DBus.Error.UnknownObject" ||
                    name == "org.freedesktop.DBus.Error.UnknownInterface" ||
                    name == "org.freedesktop.DBus.Error.UnknownMethod" ||
                    name == "org.freedesktop.DBus.Error.NotSupported")
                    return pickViaPortal();
                return dbusError(QDBusError(reply));
            }
            if (reply.signature() == "u")
                return finish(QColor::fromRgba(reply.arguments().first().toUInt()));
            if (reply.signature() == "(u)") {
                const auto arg = reply.arguments().first().value<QDBusArgument>();
                quint32 rgba = 0;
                arg.beginStructure();
                arg >> rgba;
                arg.endStructure();
                return finish(QColor::fromRgba(rgba));
            }
            finish({}, pt::tr("KWin не повернув коректного кольору.", "KWin did not return a valid color."));
        });
    }
};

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
        swatch_->setFixedSize(76, 76);
        swatch_->setFrameShape(QFrame::StyledPanel);

        auto *topRight = new QVBoxLayout();
        hexTitle_ = new QLabel();
        QFont f = hexTitle_->font();
        f.setPointSize(f.pointSize() > 0 ? f.pointSize() + 6 : 16);
        f.setBold(true);
        hexTitle_->setFont(f);

        auto *btnRow = new QHBoxLayout();
        auto *pickBtn = new QPushButton(QIcon::fromTheme("color-picker"),
                                        pt::tr("З екрана", "Pick from Screen"));
        pickBtn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_P));
        pickBtn->setToolTip(pt::tr("Вибрати колір з екрана (Ctrl+P)", "Pick a screen color (Ctrl+P)"));
        pickBtn->setProperty("ptPrimary", true);
        pickBtn->setDefault(true);
        auto *dlgBtn = new QPushButton(QIcon::fromTheme("color-management"),
                                       pt::tr("Палітра…", "Choose…"));
        btnRow->addWidget(pickBtn);
        btnRow->addWidget(dlgBtn);

        topRight->addWidget(hexTitle_);
        topRight->addLayout(btnRow);
        topRight->addStretch();

        top->addWidget(swatch_);
        top->addLayout(topRight, 1);
        root->addLayout(top);

        // Formats grid
        auto *formatsGroup = new QGroupBox(pt::tr("Формати кольору", "Color Formats"));
        auto *grid = new QGridLayout(formatsGroup);
        grid->setSpacing(8);
        const QStringList labels = {"HEX", "RGB", "HSL", "OKLCH", "QColor", "CSS"};
        grid->setColumnStretch(1, 1);
        for (int i = 0; i < labels.size(); ++i) {
            grid->addWidget(new QLabel(labels[i]), i, 0);
            auto *ed = new QLineEdit();
            ed->setReadOnly(true);
            ed->setAccessibleName(labels[i]);
            auto *copyBtn = new QToolButton;
            const auto name = pt::tr("Копіювати %1", "Copy %1").arg(labels[i]);
            copyBtn->setIcon(QIcon::fromTheme("edit-copy"));
            copyBtn->setText(pt::tr("Копіювати", "Copy"));
            copyBtn->setAccessibleName(name);
            copyBtn->setToolTip(name);
            copyBtn->setFocusPolicy(Qt::StrongFocus);
            grid->addWidget(ed, i, 1);
            grid->addWidget(copyBtn, i, 2);
            formatEdits_.append(ed);
            connect(copyBtn, &QToolButton::clicked, this, [this, ed] { copyText(ed->text()); });
        }
        root->addWidget(formatsGroup);

        // WCAG Contrast box
        auto *wcagGroup = new QGroupBox(pt::tr("Контрастність WCAG 2.1", "WCAG 2.1 Contrast"));
        auto *wcagLay = new QVBoxLayout(wcagGroup);
        wcagLight_ = new QLabel();
        wcagDark_ = new QLabel();
        wcagPrev_ = new QLabel();
        for (auto *label : {wcagLight_, wcagDark_, wcagPrev_}) label->setWordWrap(true);
        wcagLay->addWidget(wcagLight_);
        wcagLay->addWidget(wcagDark_);
        wcagLay->addWidget(wcagPrev_);
        root->addWidget(wcagGroup);

        // History palette
        histGroup_ = new QGroupBox(pt::tr("Останні кольори", "Recent Colors"));
        histLay_ = new QGridLayout(histGroup_);
        histLay_->setHorizontalSpacing(6);
        root->addWidget(histGroup_);

        status_ = new QLabel(pt::tr("Виберіть колір, щоб скопіювати HEX.", "Choose a color to copy its HEX value."));
        status_->setProperty("ptMuted", true);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        root->addWidget(status_);

        loadHistory();
        if (history_.size() > 1) previous_ = QColor(history_.at(1));
        setColor(history_.isEmpty() ? initial : QColor(history_.first()), false);
        hasSelection_ = !history_.isEmpty();

        connect(pickBtn, &QPushButton::clicked, this, [this] { pickNow(); });
        connect(dlgBtn, &QPushButton::clicked, this, [this] {
            const QColor c = QColorDialog::getColor(current_, this, pt::tr("Обрати колір", "Choose Color"));
            if (c.isValid()) {
                setColor(c, true);
                copyText(c.name());
            }
        });
    }

    void pickNow(bool startup = false) {
        hide();
        auto *picker = new ScreenPicker(this);
        connect(picker, &ScreenPicker::finished, this, [this, startup](const QColor &color, const QString &error) {
            if (startup && !color.isValid()) {
                if (!error.isEmpty()) {
                    QTextStream(stderr) << error << '\n';
                    QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "color-picker",
                                                           pt::tr("Піпетка кольорів", "Color Picker"), error});
                }
                QCoreApplication::exit(error.isEmpty() ? 0 : 1);
                return;
            }
            show();
            raise();
            activateWindow();
            if (!color.isValid()) {
                status_->setText(error.isEmpty() ? pt::tr("Вибір кольору скасовано.", "Color pick cancelled.") : error);
                return;
            }
            setColor(color, true);
            copyText(color.name());
        });
        // Let Wayland unmap the window without spinning a nested event loop.
        QTimer::singleShot(startup ? 0 : 140, picker, &ScreenPicker::start);
    }

    void setColor(const QColor &color, bool recordHistory) {
        if (!color.isValid()) return;
        // Present the same opaque, 8-bit sRGB sample in every format and contrast result.
        const QColor c = QColor::fromRgb(color.rgb());
        if (hasSelection_ && current_ != c) previous_ = current_;
        hasSelection_ = true;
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

        for (auto *edit : std::as_const(formatEdits_)) {
            edit->setCursorPosition(0);
            edit->setToolTip(edit->text());
        }
        const double onWhite = contrastRatio(c, QColor("#ffffff"));
        const double onDark = contrastRatio(c, QColor("#232629"));

        wcagLight_->setText(pt::tr("Проти білого (#ffffff): %1:1  [%2]", "Against white (#ffffff): %1:1  [%2]")
                                .arg(onWhite, 0, 'f', 2).arg(wcagBadge(onWhite)));
        wcagDark_->setText(pt::tr("Проти Breeze Dark (#232629): %1:1  [%2]", "Against Breeze Dark (#232629): %1:1  [%2]")
                               .arg(onDark, 0, 'f', 2).arg(wcagBadge(onDark)));
        wcagPrev_->setVisible(previous_.isValid());
        if (previous_.isValid()) {
            const double onPrev = contrastRatio(c, previous_);
            wcagPrev_->setText(pt::tr("Проти попереднього (%1): %2:1  [%3]", "Against previous (%1): %2:1  [%3]")
                                  .arg(previous_.name()).arg(onPrev, 0, 'f', 2).arg(wcagBadge(onPrev)));
        }

        if (recordHistory) {
            history_.removeAll(hex);
            history_.prepend(hex);
            while (history_.size() > 12) history_.removeLast();
            saveHistory();
            rebuildHistoryBar();
        }
    }

private:
    void closeEvent(QCloseEvent *event) override {
        if (!copyBusy_) return QWidget::closeEvent(event);
        closePending_ = true;
        event->ignore();
    }

    void copyText(const QString &text) {
        if (copyBusy_) {
            queuedCopy_ = text;
            return;
        }
        copyBusy_ = true;
        status_->setText(pt::tr("Копіювання…", "Copying…"));
        pt::writeClipboardText(this, text, [this, text](bool copied) {
            copyBusy_ = false;
            if (!queuedCopy_.isEmpty()) return copyText(std::exchange(queuedCopy_, QString()));
            status_->setText(copied ? pt::tr("Скопійовано: %1", "Copied: %1").arg(text) : pt::copyError());
            if (closePending_) close();
        });
    }

    void loadHistory() {
        QSettings s("KDEPowerToys", "pt-color");
        const auto saved = s.value("history").toStringList();
        for (const auto &entry : saved) {
            const QColor c(entry);
            if (c.isValid() && !history_.contains(c.name())) history_.append(c.name());
            if (history_.size() == 12) break;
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
        histGroup_->setVisible(!history_.isEmpty());
        int i = 0;
        for (const QString &hex : std::as_const(history_)) {
            auto *btn = new QPushButton();
            btn->setMinimumSize(24, 30);
            btn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            btn->setToolTip(pt::tr("Вибрати й скопіювати %1", "Select and copy %1").arg(hex));
            btn->setAccessibleName(btn->toolTip());
            btn->setCursor(Qt::PointingHandCursor);
            btn->setStyleSheet(QString("QPushButton { background-color: %1; padding: 0; border-radius: 5px; border: 1px solid palette(mid); }"
                                       "QPushButton:hover, QPushButton:focus { border: 3px solid %2; }")
                               .arg(hex, relativeLuminance(QColor(hex)) > 0.18 ? "#000000" : "#ffffff"));
            connect(btn, &QPushButton::clicked, this, [this, hex] {
                setColor(QColor(hex), false);
                copyText(hex);
            });
            histLay_->addWidget(btn, i / 6, i % 6);
            ++i;
        }
        for (int column = 0; column < 6; ++column) histLay_->setColumnStretch(column, 1);
    }

    QColor current_;
    QColor previous_;
    QString queuedCopy_;
    bool hasSelection_ = false, copyBusy_ = false, closePending_ = false;
    QStringList history_;
    QFrame *swatch_ = nullptr;
    QLabel *hexTitle_ = nullptr;
    QList<QLineEdit *> formatEdits_;
    QLabel *wcagLight_ = nullptr;
    QLabel *wcagDark_ = nullptr;
    QLabel *wcagPrev_ = nullptr;
    QGroupBox *histGroup_ = nullptr;
    QGridLayout *histLay_ = nullptr;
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

    ColorWindow w;
    if (args.contains("--pick")) w.pickNow(true);
    else w.show();
    return app.exec();
}

#include "main.moc"
