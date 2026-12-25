#include <QtWidgets>
#include <QtDBus>
#include <QUrl>
#include <QUrlQuery>
#include "../theme_i18n.h"

namespace {

const QHash<QChar, QChar> &enToUkMap() {
    static const QHash<QChar, QChar> map = {
        {u'q', u'й'}, {u'w', u'ц'}, {u'e', u'у'}, {u'r', u'к'}, {u't', u'е'},
        {u'y', u'н'}, {u'u', u'г'}, {u'i', u'ш'}, {u'o', u'щ'}, {u'p', u'з'},
        {u'[', u'х'}, {u']', u'ї'},
        {u'a', u'ф'}, {u's', u'і'}, {u'd', u'в'}, {u'f', u'а'}, {u'g', u'п'},
        {u'h', u'р'}, {u'j', u'о'}, {u'k', u'л'}, {u'l', u'д'}, {u';', u'ж'},
        {u'\'', u'є'},
        {u'z', u'я'}, {u'x', u'ч'}, {u'c', u'с'}, {u'v', u'м'}, {u'b', u'и'},
        {u'n', u'т'}, {u'm', u'ь'}, {u',', u'б'}, {u'.', u'ю'},
        {u'`', u'\''}, {u'~', u'₴'},
        {u'Q', u'Й'}, {u'W', u'Ц'}, {u'E', u'У'}, {u'R', u'К'}, {u'T', u'Е'},
        {u'Y', u'Н'}, {u'U', u'Г'}, {u'I', u'Ш'}, {u'O', u'Щ'}, {u'P', u'З'},
        {u'{', u'Х'}, {u'}', u'Ї'},
        {u'A', u'Ф'}, {u'S', u'І'}, {u'D', u'В'}, {u'F', u'А'}, {u'G', u'П'},
        {u'H', u'Р'}, {u'J', u'О'}, {u'K', u'Л'}, {u'L', u'Д'}, {u':', u'Ж'},
        {u'"', u'Є'},
        {u'Z', u'Я'}, {u'X', u'Ч'}, {u'C', u'С'}, {u'V', u'М'}, {u'B', u'И'},
        {u'N', u'Т'}, {u'M', u'Ь'}, {u'<', u'Б'}, {u'>', u'Ю'},
    };
    return map;
}

const QHash<QChar, QChar> &ukToEnMap() {
    static const QHash<QChar, QChar> map = [] {
        QHash<QChar, QChar> rev;
        const auto &fwd = enToUkMap();
        for (auto it = fwd.cbegin(); it != fwd.cend(); ++it) {
            rev.insert(it.value(), it.key());
        }
        // Also support Russian keyboard equivalents gracefully when flipping back to Latin
        rev.insert(u'ы', u's');
        rev.insert(u'Ы', u'S');
        rev.insert(u'э', u'\'');
        rev.insert(u'Э', u'"');
        rev.insert(u'ъ', u']');
        rev.insert(u'Ъ', u'}');
        rev.insert(u'ё', u'`');
        rev.insert(u'Ё', u'~');
        rev.insert(u'ґ', u'\\');
        rev.insert(u'Ґ', u'|');
        return rev;
    }();
    return map;
}

enum class Direction { Auto, EnToUk, UkToEn };

Direction detectDirection(const QString &text) {
    int latin = 0;
    int cyrillic = 0;
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) {
            ++latin;
        } else if (u >= 0x0400 && u <= 0x04FF) {
            ++cyrillic;
        }
    }
    return cyrillic > latin ? Direction::UkToEn : Direction::EnToUk;
}

QString convertLayout(const QString &text, Direction dir = Direction::Auto) {
    if (dir == Direction::Auto) dir = detectDirection(text);
    const auto &table = (dir == Direction::EnToUk) ? enToUkMap() : ukToEnMap();
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        auto it = table.constFind(c);
        out.append(it != table.cend() ? it.value() : c);
    }
    return out;
}

bool isTrackingParam(const QString &key) {
    const QString k = key.toLower();
    if (k.startsWith("utm_") || k.startsWith("hsa_") || k.startsWith("mc_")) return true;
    static const QSet<QString> exact = {
        "fbclid", "gclid", "gbraid", "wbraid", "yclid", "dclid", "msclkid",
        "si", "igshid", "igsh", "ref_src", "ref_url", "spm", "feature",
        "_hsenc", "_hsmi", "mkt_tok", "vero_id", "oly_anon_id", "oly_enc_id",
        "s_cid", "trk", "scid", "share_id", "context_referrer"
    };
    return exact.contains(k);
}

QString cleanUrl(const QString &raw) {
    // Separate trailing punctuation so sentences stay intact
    QString urlStr = raw;
    QString suffix;
    while (!urlStr.isEmpty() && QStringLiteral(".,;:!?)>]\"'").contains(urlStr.back())) {
        suffix.prepend(urlStr.back());
        urlStr.chop(1);
    }
    QUrl url(urlStr);
    if (!url.isValid() || !url.hasQuery()) return raw;

    QUrlQuery q(url);
    const auto items = q.queryItems(QUrl::FullyDecoded);
    QUrlQuery cleaned;
    bool removedAny = false;
    for (const auto &pair : items) {
        if (isTrackingParam(pair.first)) {
            removedAny = true;
        } else {
            cleaned.addQueryItem(pair.first, pair.second);
        }
    }
    if (!removedAny) return raw;
    url.setQuery(cleaned);
    return url.toString(QUrl::FullyEncoded) + suffix;
}

QString cleanText(QString text) {
    // Strip zero-width & soft-hyphen invisible garbage
    static const QRegularExpression invisibleRe(
        QStringLiteral("[\\x{200B}\\x{200C}\\x{200D}\\x{2060}\\x{FEFF}\\x{00AD}]"));
    text.remove(invisibleRe);
    // Normalize NBSP to regular space
    text.replace(QChar(0x00A0), QChar(' '));
    // Clean tracking parameters inside URLs
    static const QRegularExpression urlRe(QStringLiteral(R"(https?://[^\s<>"']+)"));
    QString result;
    int lastPos = 0;
    auto it = urlRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        result.append(text.mid(lastPos, m.capturedStart() - lastPos));
        result.append(cleanUrl(m.captured(0)));
        lastPos = m.capturedEnd();
    }
    result.append(text.mid(lastPos));
    // Trim trailing spaces per line
    QStringList lines = result.split('\n');
    for (auto &line : lines) {
        while (!line.isEmpty() && (line.endsWith(' ') || line.endsWith('\r'))) {
            line.chop(1);
        }
    }
    return lines.join('\n').trimmed();
}

QString readClipboardText() {
    QProcess p;
    p.start("wl-paste", {"-n", "-t", "text/plain"});
    if (p.waitForFinished(1500) && p.exitCode() == 0) {
        return QString::fromUtf8(p.readAllStandardOutput());
    }
    if (auto *cb = QApplication::clipboard()) {
        return cb->text();
    }
    return {};
}

void writeClipboardText(const QString &text, bool keepAliveInWayland) {
    if (auto *cb = QApplication::clipboard()) {
        cb->setText(text);
    }
    if (keepAliveInWayland) {
        // Fork wl-copy so clipboard persists after short-lived CLI process exits on Wayland
        QProcess p;
        p.start("wl-copy", {"--type", "text/plain;charset=utf-8"});
        if (p.waitForStarted(1000)) {
            p.write(text.toUtf8());
            p.closeWriteChannel();
            p.waitForFinished(1500);
        }
    }
}

bool switchKeyboardLayout() {
    QDBusInterface kb("org.kde.keyboard", "/Layouts", "org.kde.KeyboardLayouts",
                      QDBusConnection::sessionBus());
    if (kb.isValid()) {
        QDBusMessage reply = kb.call("switchToNextLayout");
        if (reply.type() != QDBusMessage::ErrorMessage) return true;
    }
    return QProcess::execute("qdbus6", {"org.kde.keyboard", "/Layouts", "switchToNextLayout"}) == 0;
}

void notify(const QString &title, const QString &body) {
    QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "preferences-desktop-keyboard", title, body});
}

class TyposWindow final : public QWidget {
public:
    TyposWindow() {
        setWindowTitle(pt::tr("Виправлення розкладки та чисте вставлення", "Layout Typo Switcher & Clean Paste"));
        setWindowIcon(QIcon::fromTheme("preferences-desktop-keyboard"));
        resize(760, 480);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(12);

        auto *title = new QLabel(pt::tr("Розкладка QWERTY ↔ ЙЦУКЕН і чистий текст",
                                        "QWERTY ↔ Ukrainian Layout Fixer & Clean Paste"));
        QFont tf = title->font();
        tf.setPointSize(tf.pointSize() + 3);
        tf.setBold(true);
        title->setFont(tf);
        root->addWidget(title);

        auto *sub = new QLabel(pt::tr(
            "Виправляє текст, набраний не тією розкладкою (напр. «ghbdsn» → «привіт»), або очищує URL від utm_*/fbclid/si та невидимих символів.",
            "Fixes text typed in the wrong keyboard layout (e.g. \"ghbdsn\" → \"привіт\") or strips HTML, tracking URL params, and zero-width Unicode."));
        sub->setWordWrap(true);
        root->addWidget(sub);

        auto *controls = new QHBoxLayout();
        modeBox_ = new QComboBox();
        modeBox_->addItem(pt::tr("Автовизначення (EN ↔ UK)", "Auto-detect (EN ↔ UK)"), 0);
        modeBox_->addItem(pt::tr("Латиниця → Українська", "QWERTY → Ukrainian"), 1);
        modeBox_->addItem(pt::tr("Українська → Латиниця", "Ukrainian → QWERTY"), 2);
        modeBox_->addItem(pt::tr("Очистити текст і посилання", "Clean Text & Tracking URLs"), 3);

        auto *pullBtn = new QPushButton(QIcon::fromTheme("edit-paste"),
                                        pt::tr("З буфера обміну", "From Clipboard"));
        auto *switchBtn = new QPushButton(QIcon::fromTheme("input-keyboard"),
                                          pt::tr("Перемкнути розкладку", "Switch Layout"));

        controls->addWidget(modeBox_, 1);
        controls->addWidget(pullBtn);
        controls->addWidget(switchBtn);
        root->addLayout(controls);

        auto *splitter = new QSplitter(Qt::Horizontal);
        auto *leftBox = new QWidget();
        auto *leftLay = new QVBoxLayout(leftBox);
        leftLay->setContentsMargins(0, 0, 0, 0);
        leftLay->addWidget(new QLabel(pt::tr("Вхідний текст", "Input")));
        input_ = new QPlainTextEdit();
        input_->setPlaceholderText(pt::tr("Вставте текст (наприклад: ghbdsn cdіn або посилання з ?utm_source=...)",
                                          "Paste text (e.g. ghbdsn or a URL with ?utm_source=...)"));
        leftLay->addWidget(input_, 1);

        auto *rightBox = new QWidget();
        auto *rightLay = new QVBoxLayout(rightBox);
        rightLay->setContentsMargins(0, 0, 0, 0);
        outLabel_ = new QLabel(pt::tr("Результат", "Output"));
        rightLay->addWidget(outLabel_);
        output_ = new QPlainTextEdit();
        output_->setReadOnly(true);
        rightLay->addWidget(output_, 1);

        splitter->addWidget(leftBox);
        splitter->addWidget(rightBox);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 1);
        root->addWidget(splitter, 1);

        auto *footer = new QHBoxLayout();
        status_ = new QLabel(pt::tr("Готово · CLI: pt-typos --fix | pt-typos --clean",
                                    "Ready · CLI: pt-typos --fix | pt-typos --clean"));
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"),
                                        pt::tr("Копіювати результат", "Copy Result"));
        copyBtn->setDefault(true);
        auto *copySwitchBtn = new QPushButton(QIcon::fromTheme("object-flip-horizontal"),
                                              pt::tr("Копіювати + змінити розкладку", "Copy + Switch Layout"));
        footer->addWidget(status_, 1);
        footer->addWidget(copyBtn);
        footer->addWidget(copySwitchBtn);
        root->addLayout(footer);

        connect(input_, &QPlainTextEdit::textChanged, this, &TyposWindow::recompute);
        connect(modeBox_, qOverload<int>(&QComboBox::currentIndexChanged), this, &TyposWindow::recompute);
        connect(pullBtn, &QPushButton::clicked, this, [this] {
            input_->setPlainText(readClipboardText());
        });
        connect(switchBtn, &QPushButton::clicked, this, [this] {
            if (switchKeyboardLayout()) {
                status_->setText(pt::tr("Розкладку клавіатури перемкнуто.", "Keyboard layout switched."));
            } else {
                status_->setText(pt::tr("Не вдалося перемкнути розкладку через KWin D-Bus.", "Could not switch layout via KWin D-Bus."));
            }
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const QString res = output_->toPlainText();
            if (res.isEmpty()) return;
            writeClipboardText(res, true);
            status_->setText(pt::tr("Скопійовано в буфер обміну.", "Copied to clipboard."));
        });
        connect(copySwitchBtn, &QPushButton::clicked, this, [this] {
            const QString res = output_->toPlainText();
            if (!res.isEmpty()) writeClipboardText(res, true);
            switchKeyboardLayout();
            status_->setText(pt::tr("Скопійовано і перемкнуто розкладку.", "Copied and switched keyboard layout."));
        });

        // Pre-populate with current clipboard if non-empty and reasonably sized
        const QString clip = readClipboardText();
        if (!clip.isEmpty() && clip.size() < 4096) {
            input_->setPlainText(clip);
        }
    }

private:
    void recompute() {
        const QString src = input_->toPlainText();
        const int mode = modeBox_->currentData().toInt();
        QString dst;
        if (mode == 0) {
            const auto d = detectDirection(src);
            dst = convertLayout(src, d);
            outLabel_->setText(d == Direction::EnToUk
                                   ? pt::tr("Результат (EN → UK)", "Output (EN → UK)")
                                   : pt::tr("Результат (UK → EN)", "Output (UK → EN)"));
        } else if (mode == 1) {
            dst = convertLayout(src, Direction::EnToUk);
            outLabel_->setText(pt::tr("Результат (EN → UK)", "Output (EN → UK)"));
        } else if (mode == 2) {
            dst = convertLayout(src, Direction::UkToEn);
            outLabel_->setText(pt::tr("Результат (UK → EN)", "Output (UK → EN)"));
        } else {
            dst = cleanText(src);
            outLabel_->setText(pt::tr("Очищений результат", "Cleaned Output"));
        }
        output_->setPlainText(dst);
    }

    QComboBox *modeBox_ = nullptr;
    QPlainTextEdit *input_ = nullptr;
    QPlainTextEdit *output_ = nullptr;
    QLabel *outLabel_ = nullptr;
    QLabel *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-typos");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyTheme(app);

    const QStringList args = app.arguments();
    if (args.contains("--test-convert") && args.size() >= 3) {
        const int idx = args.indexOf("--test-convert");
        const QString input = args.value(idx + 1);
        QTextStream(stdout) << convertLayout(input) << '\n';
        return 0;
    }
    if (args.contains("--test-clean") && args.size() >= 3) {
        const int idx = args.indexOf("--test-clean");
        const QString input = args.value(idx + 1);
        QTextStream(stdout) << cleanText(input) << '\n';
        return 0;
    }
    if (args.contains("--fix")) {
        const QString clip = readClipboardText();
        if (clip.isEmpty()) {
            TyposWindow w;
            w.show();
            return app.exec();
        }
        const QString fixed = convertLayout(clip);
        writeClipboardText(fixed, true);
        switchKeyboardLayout();
        const QString preview = fixed.size() > 80 ? fixed.left(80) + QStringLiteral("…") : fixed;
        notify(pt::tr("Розкладку виправлено (Ctrl+V)", "Layout Fixed (Ctrl+V)"), preview);
        return 0;
    }
    if (args.contains("--clean")) {
        const QString clip = readClipboardText();
        if (clip.isEmpty()) {
            TyposWindow w;
            w.show();
            return app.exec();
        }
        const QString cleaned = cleanText(clip);
        writeClipboardText(cleaned, true);
        const QString preview = cleaned.size() > 80 ? cleaned.left(80) + QStringLiteral("…") : cleaned;
        notify(pt::tr("Текст очищено (Ctrl+V)", "Clipboard Cleaned (Ctrl+V)"), preview);
        return 0;
    }

    TyposWindow w;
    w.show();
    return app.exec();
}
