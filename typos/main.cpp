#include <QtWidgets>
#include <QtDBus>
#include <QUrl>
#include <QUrlQuery>
#include <QRegularExpression>
#include <algorithm>
#include "../ui_kit.h"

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
        {u'n', u'т'}, {u'm', u'ь'}, {u',', u'б'}, {u'.', u'ю'}, {u'/', u'.'},
        {u'\\', u'ґ'}, {u'`', u'\''}, {u'~', u'₴'},
        {u'Q', u'Й'}, {u'W', u'Ц'}, {u'E', u'У'}, {u'R', u'К'}, {u'T', u'Е'},
        {u'Y', u'Н'}, {u'U', u'Г'}, {u'I', u'Ш'}, {u'O', u'Щ'}, {u'P', u'З'},
        {u'{', u'Х'}, {u'}', u'Ї'},
        {u'A', u'Ф'}, {u'S', u'І'}, {u'D', u'В'}, {u'F', u'А'}, {u'G', u'П'},
        {u'H', u'Р'}, {u'J', u'О'}, {u'K', u'Л'}, {u'L', u'Д'}, {u':', u'Ж'},
        {u'"', u'Є'},
        {u'Z', u'Я'}, {u'X', u'Ч'}, {u'C', u'С'}, {u'V', u'М'}, {u'B', u'И'},
        {u'N', u'Т'}, {u'M', u'Ь'}, {u'<', u'Б'}, {u'>', u'Ю'}, {u'?', u','},
        {u'|', u'Ґ'},
    };
    return map;
}

const QHash<QChar, QChar> &enToRuMap() {
    static const QHash<QChar, QChar> map = [] {
        QHash<QChar, QChar> m = enToUkMap();
        m.insert(u's', u'ы'); m.insert(u'S', u'Ы');
        m.insert(u'\'', u'э'); m.insert(u'"', u'Э');
        m.insert(u']', u'ъ'); m.insert(u'}', u'Ъ');
        m.insert(u'`', u'ё'); m.insert(u'~', u'Ё');
        m.remove(u'\\'); m.remove(u'|');
        return m;
    }();
    return map;
}

const QHash<QChar, QChar> &ukToEnMap() {
    static const QHash<QChar, QChar> map = [] {
        QHash<QChar, QChar> rev;
        const auto &fwd = enToUkMap();
        for (auto it = fwd.cbegin(); it != fwd.cend(); ++it) {
            rev.insert(it.value(), it.key());
        }
        rev.insert(u'ы', u's'); rev.insert(u'Ы', u'S');
        rev.insert(u'э', u'\''); rev.insert(u'Э', u'"');
        rev.insert(u'ъ', u']'); rev.insert(u'Ъ', u'}');
        rev.insert(u'ё', u'`'); rev.insert(u'Ё', u'~');
        rev.insert(u'ґ', u'\\'); rev.insert(u'Ґ', u'|');
        return rev;
    }();
    return map;
}

enum class Direction { Auto, EnToUk, UkToEn, EnToRu };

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
    const auto &table = (dir == Direction::EnToUk)
                            ? enToUkMap()
                            : (dir == Direction::EnToRu ? enToRuMap() : ukToEnMap());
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

struct CleanReport {
    QString text;
    QStringList removedTrackers;
    int invisibleCount = 0;
    int nbspCount = 0;
    bool changed = false;
};

QString cleanUrl(const QString &raw, QStringList *removedParams = nullptr) {
    QString urlStr = raw;
    QString suffix;
    while (!urlStr.isEmpty()) {
        const QChar back = urlStr.back();
        if (back == ')' && urlStr.count(')') <= urlStr.count('(')) break;
        if (back == ']' && urlStr.count(']') <= urlStr.count('[')) break;
        if (!QStringLiteral(".,;:!?)>]\"'").contains(back)) break;
        suffix.prepend(back);
        urlStr.chop(1);
    }
    QUrl url(urlStr, QUrl::StrictMode);
    if (!url.isValid()) url = QUrl(urlStr);
    if (!url.isValid() || !url.hasQuery()) return raw;

    // Operate on raw percent-encoded query pairs to preserve %26, %3D, %2B, and bare flags losslessly
    const QString rawQuery = url.query(QUrl::FullyEncoded);
    const QStringList parts = rawQuery.split('&', Qt::KeepEmptyParts);
    QStringList kept;
    bool removedAny = false;
    for (const QString &part : parts) {
        const int eq = part.indexOf('=');
        const QString rawKey = (eq >= 0) ? part.left(eq) : part;
        const QString decodedKey = QUrl::fromPercentEncoding(rawKey.toUtf8());
        if (isTrackingParam(decodedKey)) {
            removedAny = true;
            if (removedParams && !removedParams->contains(decodedKey)) {
                removedParams->append(decodedKey);
            }
        } else {
            kept.append(part);
        }
    }
    if (!removedAny) return raw;
    if (kept.isEmpty()) {
        url.setQuery(QString());
    } else {
        url.setQuery(kept.join('&'), QUrl::StrictMode);
    }
    return url.toString(QUrl::FullyEncoded) + suffix;
}

CleanReport cleanTextDetailed(const QString &orig,
                              bool stripTrackers = true,
                              bool stripInvisible = true,
                              bool collapseBlank = false,
                              bool trimLines = true) {
    CleanReport rep;
    QString text = orig;

    if (stripInvisible) {
        static const QRegularExpression invisibleRe(
            QStringLiteral("[\\x{200B}\\x{200C}\\x{200D}\\x{2060}\\x{FEFF}\\x{00AD}]"));
        auto m = invisibleRe.globalMatch(text);
        while (m.hasNext()) {
            m.next();
            ++rep.invisibleCount;
        }
        text.remove(invisibleRe);
        rep.nbspCount = text.count(QChar(0x00A0));
        text.replace(QChar(0x00A0), QChar(' '));
    }

    QString result = text;
    if (stripTrackers) {
        static const QRegularExpression urlRe(QStringLiteral("https?://[^\\s<>\"']+"));
        QString rebuilt;
        int lastPos = 0;
        auto it = urlRe.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            rebuilt.append(text.mid(lastPos, m.capturedStart() - lastPos));
            rebuilt.append(cleanUrl(m.captured(0), &rep.removedTrackers));
            lastPos = m.capturedEnd();
        }
        rebuilt.append(text.mid(lastPos));
        result = rebuilt;
    }

    if (trimLines) {
        QStringList lines = result.split('\n');
        for (auto &line : lines) {
            while (!line.isEmpty() && (line.endsWith(' ') || line.endsWith('\r'))) {
                line.chop(1);
            }
        }
        result = lines.join('\n').trimmed();
    }

    if (collapseBlank) {
        static const QRegularExpression multiBlank(QStringLiteral("\n{3,}"));
        result.replace(multiBlank, QStringLiteral("\n\n"));
    }

    rep.text = result;
    rep.changed = (result != orig);
    return rep;
}

QString cleanText(QString text) {
    return cleanTextDetailed(text).text;
}

// Ukrainian transliteration (KMU 2010 standard)
QString transliterateUaToLatin(const QString &input) {
    static const QHash<QChar, QString> lowerMap = {
        {u'а', "a"}, {u'б', "b"}, {u'в', "v"}, {u'г', "h"}, {u'ґ', "g"},
        {u'д', "d"}, {u'е', "e"}, {u'є', "ie"}, {u'ж', "zh"}, {u'з', "z"},
        {u'и', "y"}, {u'і', "i"}, {u'ї', "i"}, {u'й', "i"}, {u'к', "k"},
        {u'л', "l"}, {u'м', "m"}, {u'н', "n"}, {u'о', "o"}, {u'п', "p"},
        {u'р', "r"}, {u'с', "s"}, {u'т', "t"}, {u'у', "u"}, {u'ф', "f"},
        {u'х', "kh"}, {u'ц', "ts"}, {u'ч', "ch"}, {u'ш', "sh"}, {u'щ', "shch"},
        {u'ь', ""}, {u'ю', "iu"}, {u'я', "ia"}, {u'\'', ""},
    };
    QString out;
    out.reserve(input.size() * 2);
    for (int i = 0; i < input.size(); ++i) {
        const QChar c = input[i];
        const bool isUpper = c.isUpper();
        const QChar low = c.toLower();
        const bool wordStart = (i == 0 || !input[i - 1].isLetter());

        QString rep;
        bool matched = false;
        if (wordStart) {
            if (low == u'є') { rep = "ye"; matched = true; }
            else if (low == u'ї') { rep = "yi"; matched = true; }
            else if (low == u'й') { rep = "y"; matched = true; }
            else if (low == u'ю') { rep = "yu"; matched = true; }
            else if (low == u'я') { rep = "ya"; matched = true; }
        }
        if (!matched) {
            auto it = lowerMap.constFind(low);
            if (it != lowerMap.cend()) {
                rep = it.value();
                matched = true;
            }
        }
        if (!matched) {
            out += c;
            continue;
        }
        if (isUpper && !rep.isEmpty()) {
            const bool nextUpper = (i + 1 < input.size() && input[i + 1].isUpper());
            const bool prevUpper = (i > 0 && input[i - 1].isUpper());
            const bool nextLower = (i + 1 < input.size() && input[i + 1].isLower());
            if (nextUpper || (prevUpper && !nextLower)) rep = rep.toUpper();
            else rep[0] = rep[0].toUpper();
        }
        out += rep;
    }
    return out;
}

QString toSlug(const QString &input) {
    QString s = transliterateUaToLatin(input).toLower();
    static const QRegularExpression nonAlnum(QStringLiteral("[^a-z0-9]+"));
    s.replace(nonAlnum, QStringLiteral("-"));
    while (s.startsWith('-')) s.remove(0, 1);
    while (s.endsWith('-')) s.chop(1);
    return s;
}

QString toTitleCase(const QString &input) {
    QString out = input.toLower();
    bool cap = true;
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].isLetter()) {
            if (cap) {
                out[i] = out[i].toUpper();
                cap = false;
            }
        } else {
            cap = true;
        }
    }
    return out;
}

QString toSentenceCase(const QString &input) {
    QString out = input.toLower();
    bool cap = true;
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].isLetter() && cap) {
            out[i] = out[i].toUpper();
            cap = false;
        } else if (out[i] == '.' || out[i] == '!' || out[i] == '?' || out[i] == '\n') {
            cap = true;
        }
    }
    return out;
}

QString invertCase(const QString &input) {
    QString out = input;
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].isUpper()) out[i] = out[i].toLower();
        else if (out[i].isLower()) out[i] = out[i].toUpper();
    }
    return out;
}

// Heuristic: check if short clipboard snippet looks like mistyped QWERTY-for-Cyrillic
bool looksLikeMistypedLayout(const QString &s) {
    const QString t = s.trimmed();
    if (t.isEmpty() || t.size() > 300 || t.contains("://") || t.contains('\n') ||
        t.contains('/') || t.contains('\\') || t.contains('_')) {
        return false;
    }
    int latin = 0, cyr = 0, punctInWord = 0;
    for (int i = 0; i < t.size(); ++i) {
        const QChar c = t[i];
        const ushort u = c.unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) ++latin;
        else if (u >= 0x0400 && u <= 0x04FF) ++cyr;
        else if ((c == ';' || c == '[' || c == ']') &&
                 i > 0 && i + 1 < t.size() && t[i - 1].isLetter() && t[i + 1].isLetter()) {
            ++punctInWord;
        }
    }
    if (latin > 4 && cyr == 0) {
        if (punctInWord > 0) return true;
        int vowels = 0;
        for (const QChar c : t.toLower()) {
            if (QStringLiteral("aeiouy").contains(c)) ++vowels;
        }
        if (vowels == 0 || (latin >= 6 && vowels * 5 < latin)) return true;
    }
    if (cyr > 4 && latin == 0) {
        int cyrVowels = 0;
        for (const QChar c : t.toLower()) {
            if (QStringLiteral("аеєиіїоуюяыэё").contains(c)) ++cyrVowels;
        }
        if (cyr >= 5 && cyrVowels * 5 < cyr) return true;
    }
    return false;
}

QString readClipboardText() {
    if (!QStandardPaths::findExecutable("wl-paste").isEmpty()) {
        QProcess p;
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start("wl-paste", {"-n"});
        if (p.waitForFinished(1200) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
            return QString::fromUtf8(p.readAllStandardOutput());
        }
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
    if (keepAliveInWayland && !QStandardPaths::findExecutable("wl-copy").isEmpty()) {
        // Omit --type so wl-copy advertises standard text/plain;charset=utf-8 AND text/plain & UTF8_STRING
        QProcess p;
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start("wl-copy", {});
        if (p.waitForStarted(1000)) {
            p.write(text.toUtf8());
            p.waitForBytesWritten(1000);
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
    Q_OBJECT
public:
    TyposWindow() {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Розумний текст і розкладка · KDE PowerToys", "Smart Text & Layout · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("preferences-desktop-keyboard"));
        resize(880, 620);
        setMinimumSize(720, 520);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(12);

        auto *pullBtn = new QPushButton(QIcon::fromTheme("edit-paste"),
                                        pt::tr("З буфера", "From Clipboard"));
        auto *switchBtn = new QPushButton(QIcon::fromTheme("input-keyboard"),
                                          pt::tr("Змінити розкладку", "Switch Layout"));
        root->addWidget(pt::makeHeader(
            "preferences-desktop-keyboard",
            pt::tr("Розумний текст і розкладка", "Smart Text & Layout"),
            pt::tr("Виправлення розкладки QWERTY ↔ ЙЦУКЕН, очищення URL від трекерів і швидкі текстові трансформації.",
                   "Fix mistyped QWERTY ↔ Ukrainian/Russian text, strip URL trackers & invisible Unicode, and transform text."),
            {pullBtn, switchBtn}));

        smartBanner_ = new QFrame();
        smartBanner_->setProperty("ptBanner", true);
        auto *banLay = new QHBoxLayout(smartBanner_);
        banLay->setContentsMargins(12, 8, 12, 8);
        banLay->setSpacing(10);
        auto *banIcon = new QLabel();
        banIcon->setPixmap(QIcon::fromTheme("dialog-information").pixmap(20, 20));
        smartBannerText_ = new QLabel();
        smartBannerText_->setWordWrap(true);
        smartBannerBtn_ = new QPushButton(QIcon::fromTheme("edit-copy"),
                                          pt::tr("Виправити й скопіювати", "Fix && Copy Now"));
        smartBannerBtn_->setProperty("ptPrimary", true);
        auto *banRefresh = new QToolButton();
        banRefresh->setIcon(QIcon::fromTheme("view-refresh"));
        banRefresh->setToolTip(pt::tr("Перевірити буфер обміну", "Re-scan clipboard"));
        banLay->addWidget(banIcon);
        banLay->addWidget(smartBannerText_, 1);
        banLay->addWidget(smartBannerBtn_);
        banLay->addWidget(banRefresh);
        smartBanner_->setVisible(false);
        root->addWidget(smartBanner_);

        tabs_ = new QTabWidget();
        tabs_->addTab(buildLayoutTab(), QIcon::fromTheme("input-keyboard"),
                      pt::tr("Виправлення розкладки", "Layout Fixer"));
        tabs_->addTab(buildCleanTab(), QIcon::fromTheme("edit-clear"),
                      pt::tr("Чисте вставлення й URL", "Clean Paste && URLs"));
        tabs_->addTab(buildTransformTab(), QIcon::fromTheme("format-text-uppercase"),
                      pt::tr("Текстові трансформації", "Text Transforms"));
        root->addWidget(tabs_, 1);

        auto *footer = new QHBoxLayout();
        status_ = new QLabel(pt::tr("Гарячі клавіші: Ctrl+C → Meta+Shift+K (виправити) або Meta+Shift+U (очистити) → Ctrl+V",
                                    "Instant flow: Ctrl+C → Meta+Shift+K (fix layout) or Meta+Shift+U (clean paste) → Ctrl+V"));
        status_->setProperty("ptMuted", true);
        footer->addWidget(status_, 1);
        root->addLayout(footer);

        connect(pullBtn, &QPushButton::clicked, this, &TyposWindow::pullFromClipboardToActiveTab);
        connect(switchBtn, &QPushButton::clicked, this, [this] {
            if (switchKeyboardLayout()) {
                status_->setText(pt::tr("Розкладку клавіатури KWin перемкнуто.", "KWin keyboard layout switched."));
            } else {
                status_->setText(pt::tr("Не вдалося перемкнути розкладку через KWin D-Bus.", "Could not switch layout via KWin D-Bus."));
            }
        });
        connect(banRefresh, &QToolButton::clicked, this, [this] { scanClipboardBanner(readClipboardText()); });
        connect(smartBannerBtn_, &QPushButton::clicked, this, &TyposWindow::applySmartBannerAction);

        const QString clip = readClipboardText();
        if (!clip.isEmpty() && clip.size() < 8192) {
            layoutIn_->setPlainText(clip);
            cleanIn_->setPlainText(clip);
            transEdit_->setPlainText(clip);
            const auto rep = cleanTextDetailed(clip);
            if (!rep.removedTrackers.isEmpty() || rep.invisibleCount > 0) {
                tabs_->setCurrentIndex(1);
            }
        }
        scanClipboardBanner(clip);
    }

private:
    QWidget *buildLayoutTab() {
        auto *w = new QWidget();
        auto *lay = new QVBoxLayout(w);
        lay->setContentsMargins(12, 12, 12, 12);
        lay->setSpacing(10);

        auto *bar = new QHBoxLayout();
        bar->setSpacing(6);
        dirGroup_ = new QButtonGroup(this);
        dirGroup_->setExclusive(true);

        const QList<QPair<QString, int>> dirs = {
            {pt::tr("Авто (EN ↔ UK)", "Auto (EN ↔ UK)"), static_cast<int>(Direction::Auto)},
            {pt::tr("EN → UK (ЙЦУКЕН)", "EN → UK"), static_cast<int>(Direction::EnToUk)},
            {pt::tr("UK/RU → EN (QWERTY)", "UK/RU → EN"), static_cast<int>(Direction::UkToEn)},
            {pt::tr("EN → RU", "EN → RU"), static_cast<int>(Direction::EnToRu)},
        };
        for (int i = 0; i < dirs.size(); ++i) {
            auto *btn = new QPushButton(dirs[i].first);
            btn->setCheckable(true);
            btn->setProperty("ptChip", true);
            if (i == 0) btn->setChecked(true);
            dirGroup_->addButton(btn, dirs[i].second);
            bar->addWidget(btn);
        }
        bar->addStretch();

        auto *exLbl = new QLabel(pt::tr("Приклади:", "Try:"));
        exLbl->setProperty("ptMuted", true);
        bar->addWidget(exLbl);

        auto addExample = [&](const QString &label, const QString &sample) {
            auto *b = new QPushButton(label);
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, sample] {
                if (auto *autoBtn = dirGroup_->button(static_cast<int>(Direction::Auto))) {
                    autoBtn->setChecked(true);
                }
                layoutIn_->setPlainText(sample);
            });
            bar->addWidget(b);
        };
        addExample("ghbdsn cdsn", "ghbdsn cdsn!");
        addExample("Руддщ цщкдв", "Руддщ цщкдв!");
        lay->addLayout(bar);

        auto *panes = new QHBoxLayout();
        panes->setSpacing(8);

        auto *leftCard = pt::makeCard();
        auto *leftLay = new QVBoxLayout(leftCard);
        leftLay->setContentsMargins(10, 10, 10, 10);
        leftLay->setSpacing(6);
        auto *inHeader = new QHBoxLayout();
        inHeader->addWidget(new QLabel(QString("<b>%1</b>").arg(pt::tr("Вхідний текст", "Input Text"))));
        layoutInCount_ = new QLabel("0");
        layoutInCount_->setProperty("ptMuted", true);
        inHeader->addStretch();
        inHeader->addWidget(layoutInCount_);
        leftLay->addLayout(inHeader);
        layoutIn_ = new QPlainTextEdit();
        layoutIn_->setPlaceholderText(pt::tr("Вставте текст, набраний не тією розкладкою (напр. ghbdsn)...",
                                             "Type or paste mistyped text (e.g. ghbdsn)..."));
        leftLay->addWidget(layoutIn_, 1);

        auto *swapCol = new QVBoxLayout();
        swapCol->addStretch();
        auto *swapBtn = new QToolButton();
        swapBtn->setText("⇄");
        swapBtn->setToolTip(pt::tr("Поміняти місцями вхід і результат", "Swap input and output"));
        swapBtn->setFixedSize(36, 36);
        swapCol->addWidget(swapBtn);
        swapCol->addStretch();

        auto *rightCard = pt::makeCard();
        auto *rightLay = new QVBoxLayout(rightCard);
        rightLay->setContentsMargins(10, 10, 10, 10);
        rightLay->setSpacing(6);
        auto *outHeader = new QHBoxLayout();
        layoutOutLabel_ = new QLabel(QString("<b>%1</b>").arg(pt::tr("Результат", "Output")));
        layoutDirBadge_ = pt::makeBadge("EN → UK", "ptBadgeAccent");
        outHeader->addWidget(layoutOutLabel_);
        outHeader->addStretch();
        outHeader->addWidget(layoutDirBadge_);
        rightLay->addLayout(outHeader);
        layoutOut_ = new QPlainTextEdit();
        layoutOut_->setReadOnly(true);
        rightLay->addWidget(layoutOut_, 1);

        panes->addWidget(leftCard, 1);
        panes->addLayout(swapCol);
        panes->addWidget(rightCard, 1);
        lay->addLayout(panes, 1);

        auto *actions = new QHBoxLayout();
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        auto *copySwitchBtn = new QPushButton(QIcon::fromTheme("object-flip-horizontal"),
                                              pt::tr("Копіювати + змінити розкладку", "Copy + Switch Layout"));
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"),
                                        pt::tr("Копіювати результат", "Copy Result"));
        copyBtn->setProperty("ptPrimary", true);
        actions->addWidget(clearBtn);
        actions->addStretch();
        actions->addWidget(copySwitchBtn);
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(layoutIn_, &QPlainTextEdit::textChanged, this, &TyposWindow::recomputeLayout);
        connect(dirGroup_, &QButtonGroup::idClicked, this, [this](int) { recomputeLayout(); });
        connect(swapBtn, &QToolButton::clicked, this, [this] {
            const QString out = layoutOut_->toPlainText();
            if (out.isEmpty()) return;
            const auto curDir = static_cast<Direction>(dirGroup_->checkedId());
            if (curDir == Direction::EnToUk || curDir == Direction::EnToRu) {
                if (auto *b = dirGroup_->button(static_cast<int>(Direction::UkToEn))) b->setChecked(true);
            } else if (curDir == Direction::UkToEn) {
                if (auto *b = dirGroup_->button(static_cast<int>(Direction::EnToUk))) b->setChecked(true);
            }
            layoutIn_->setPlainText(out);
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] { layoutIn_->clear(); });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const QString res = layoutOut_->toPlainText();
            if (res.isEmpty()) return;
            writeClipboardText(res, true);
            status_->setText(pt::tr("Виправлений текст скопійовано в буфер обміну.", "Fixed text copied to clipboard."));
        });
        connect(copySwitchBtn, &QPushButton::clicked, this, [this] {
            const QString res = layoutOut_->toPlainText();
            if (!res.isEmpty()) writeClipboardText(res, true);
            switchKeyboardLayout();
            status_->setText(pt::tr("Скопійовано і перемкнуто розкладку KWin.", "Copied and switched KWin layout."));
        });

        return w;
    }

    QWidget *buildCleanTab() {
        auto *w = new QWidget();
        auto *lay = new QVBoxLayout(w);
        lay->setContentsMargins(12, 12, 12, 12);
        lay->setSpacing(10);

        auto *opts = new QHBoxLayout();
        cbTrackers_ = new QCheckBox(pt::tr("Видаляти URL-трекери (utm_*, fbclid, si, gclid…)", "Strip URL trackers (utm_*, fbclid, si, gclid…)"));
        cbTrackers_->setChecked(true);
        cbInvisible_ = new QCheckBox(pt::tr("Невидимі символи та NBSP", "Invisible Unicode && NBSP"));
        cbInvisible_->setChecked(true);
        cbCollapse_ = new QCheckBox(pt::tr("Згортати порожні рядки", "Collapse blank lines"));
        auto *exUrlBtn = new QPushButton(pt::tr("Приклад URL", "Sample URL"));
        exUrlBtn->setProperty("ptChip", true);

        opts->addWidget(cbTrackers_);
        opts->addWidget(cbInvisible_);
        opts->addWidget(cbCollapse_);
        opts->addStretch();
        opts->addWidget(exUrlBtn);
        lay->addLayout(opts);

        auto *chipCard = pt::makeCard();
        removedChipsLay_ = new QHBoxLayout(chipCard);
        removedChipsLay_->setContentsMargins(10, 6, 10, 6);
        removedChipsLay_->setSpacing(6);
        lay->addWidget(chipCard);

        auto *split = new QSplitter(Qt::Horizontal);
        auto *inCard = pt::makeCard();
        auto *inLay = new QVBoxLayout(inCard);
        inLay->setContentsMargins(10, 10, 10, 10);
        inLay->addWidget(new QLabel(QString("<b>%1</b>").arg(pt::tr("Сирий текст або URL", "Raw Text or URL"))));
        cleanIn_ = new QPlainTextEdit();
        cleanIn_->setPlaceholderText(pt::tr("Вставте посилання з ?utm_source=...&fbclid=... або текст із невидимими символами",
                                            "Paste a URL with ?utm_source=...&fbclid=... or text with invisible characters"));
        inLay->addWidget(cleanIn_, 1);

        auto *outCard = pt::makeCard();
        auto *outLay = new QVBoxLayout(outCard);
        outLay->setContentsMargins(10, 10, 10, 10);
        outLay->addWidget(new QLabel(QString("<b>%1</b>").arg(pt::tr("Чистий результат", "Cleaned Output"))));
        cleanOut_ = new QPlainTextEdit();
        cleanOut_->setReadOnly(true);
        outLay->addWidget(cleanOut_, 1);

        split->addWidget(inCard);
        split->addWidget(outCard);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 1);
        lay->addWidget(split, 1);

        auto *actions = new QHBoxLayout();
        auto *pasteBtn = new QPushButton(QIcon::fromTheme("edit-paste"), pt::tr("Вставити з буфера", "Paste Clipboard"));
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати чистий текст", "Copy Clean Text"));
        copyBtn->setProperty("ptPrimary", true);
        actions->addWidget(pasteBtn);
        actions->addStretch();
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(cleanIn_, &QPlainTextEdit::textChanged, this, &TyposWindow::recomputeClean);
        connect(cbTrackers_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(cbInvisible_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(cbCollapse_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(exUrlBtn, &QPushButton::clicked, this, [this] {
            cleanIn_->setPlainText("https://youtu.be/dQw4w9WgXcQ?si=abc123&utm_source=share&fbclid=IwAR0xyz");
        });
        connect(pasteBtn, &QPushButton::clicked, this, [this] {
            cleanIn_->setPlainText(readClipboardText());
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const QString res = cleanOut_->toPlainText();
            if (res.isEmpty()) return;
            writeClipboardText(res, true);
            status_->setText(pt::tr("Очищений текст скопійовано в буфер обміну.", "Cleaned text copied to clipboard."));
        });

        recomputeClean();
        return w;
    }

    QWidget *buildTransformTab() {
        auto *w = new QWidget();
        auto *lay = new QVBoxLayout(w);
        lay->setContentsMargins(12, 12, 12, 12);
        lay->setSpacing(10);

        auto *row1 = new QHBoxLayout();
        row1->setSpacing(6);
        auto addTx = [&](QHBoxLayout *row, const QString &label, std::function<QString(const QString &)> fn) {
            auto *btn = new QPushButton(label);
            btn->setProperty("ptChip", true);
            connect(btn, &QPushButton::clicked, this, [this, fn, label] {
                const QString cur = transEdit_->toPlainText();
                if (cur.isEmpty()) return;
                transUndoStack_.append(cur);
                transUndoBtn_->setEnabled(true);
                transEdit_->setPlainText(fn(cur));
                status_->setText(pt::tr("Застосовано: %1", "Applied: %1").arg(label));
            });
            row->addWidget(btn);
        };

        addTx(row1, "lowercase", [](const QString &s) { return s.toLower(); });
        addTx(row1, "UPPERCASE", [](const QString &s) { return s.toUpper(); });
        addTx(row1, "Title Case", toTitleCase);
        addTx(row1, "Sentence case", toSentenceCase);
        addTx(row1, "iNVERT cASE", invertCase);
        row1->addStretch();
        lay->addLayout(row1);

        auto *row2 = new QHBoxLayout();
        row2->setSpacing(6);
        addTx(row2, pt::tr("З'єднати рядки", "Join Lines"), [](const QString &s) {
            QStringList parts;
            for (const QString &line : s.split('\n')) {
                const QString t = line.trimmed();
                if (!t.isEmpty()) parts.append(t);
            }
            return parts.join(' ');
        });
        addTx(row2, pt::tr("Прибрати порожні", "Remove Blank Lines"), [](const QString &s) {
            QStringList out;
            for (const QString &line : s.split('\n')) {
                if (!line.trimmed().isEmpty()) out.append(line);
            }
            return out.join('\n');
        });
        addTx(row2, pt::tr("Сортувати A→Z", "Sort A→Z"), [](const QString &s) {
            QStringList lines = s.split('\n');
            std::sort(lines.begin(), lines.end(), [](const QString &a, const QString &b) {
                return a.compare(b, Qt::CaseInsensitive) < 0;
            });
            return lines.join('\n');
        });
        addTx(row2, pt::tr("Без дублікатів", "Deduplicate"), [](const QString &s) {
            QStringList out;
            QSet<QString> seen;
            for (const QString &line : s.split('\n')) {
                if (!seen.contains(line)) {
                    seen.insert(line);
                    out.append(line);
                }
            }
            return out.join('\n');
        });
        addTx(row2, pt::tr("UA → Latin", "UA → Latin"), transliterateUaToLatin);
        addTx(row2, pt::tr("URL Slug", "URL Slug"), toSlug);
        row2->addStretch();
        lay->addLayout(row2);

        auto *edCard = pt::makeCard();
        auto *edLay = new QVBoxLayout(edCard);
        edLay->setContentsMargins(10, 10, 10, 10);
        edLay->setSpacing(6);

        auto *statsRow = new QHBoxLayout();
        statsWords_ = pt::makeBadge("0 words");
        statsChars_ = pt::makeBadge("0 chars");
        statsLines_ = pt::makeBadge("0 lines");
        statsBytes_ = pt::makeBadge("0 B");
        statsRow->addWidget(statsWords_);
        statsRow->addWidget(statsChars_);
        statsRow->addWidget(statsLines_);
        statsRow->addWidget(statsBytes_);
        statsRow->addStretch();
        edLay->addLayout(statsRow);

        transEdit_ = new QPlainTextEdit();
        transEdit_->setPlaceholderText(pt::tr("Вставте текст для перетворення регістру, сортування, транслітерації або підрахунку слів...",
                                              "Paste text here for case transforms, sorting, deduplication, UA→Latin transliteration, or live word count..."));
        edLay->addWidget(transEdit_, 1);
        lay->addWidget(edCard, 1);

        auto *actions = new QHBoxLayout();
        auto *pasteBtn = new QPushButton(QIcon::fromTheme("edit-paste"), pt::tr("Вставити з буфера", "Paste Clipboard"));
        transUndoBtn_ = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скасувати крок", "Undo Step"));
        transUndoBtn_->setEnabled(false);
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"));
        copyBtn->setProperty("ptPrimary", true);
        actions->addWidget(pasteBtn);
        actions->addWidget(transUndoBtn_);
        actions->addStretch();
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(transEdit_, &QPlainTextEdit::textChanged, this, &TyposWindow::updateTransformStats);
        connect(pasteBtn, &QPushButton::clicked, this, [this] {
            transEdit_->setPlainText(readClipboardText());
        });
        connect(transUndoBtn_, &QPushButton::clicked, this, [this] {
            if (transUndoStack_.isEmpty()) return;
            transEdit_->setPlainText(transUndoStack_.takeLast());
            transUndoBtn_->setEnabled(!transUndoStack_.isEmpty());
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const QString res = transEdit_->toPlainText();
            if (res.isEmpty()) return;
            writeClipboardText(res, true);
            status_->setText(pt::tr("Текст скопійовано в буфер обміну.", "Text copied to clipboard."));
        });

        updateTransformStats();
        return w;
    }

    void recomputeLayout() {
        const QString src = layoutIn_->toPlainText();
        layoutInCount_->setText(pt::tr("%1 симв.", "%1 chars").arg(src.size()));
        const auto dir = static_cast<Direction>(dirGroup_->checkedId());
        const Direction eff = (dir == Direction::Auto) ? detectDirection(src) : dir;
        layoutOut_->setPlainText(convertLayout(src, eff));
        if (eff == Direction::EnToUk) layoutDirBadge_->setText("EN → UK");
        else if (eff == Direction::EnToRu) layoutDirBadge_->setText("EN → RU");
        else layoutDirBadge_->setText("UK/RU → EN");
    }

    void recomputeClean() {
        const QString src = cleanIn_->toPlainText();
        const auto rep = cleanTextDetailed(
            src, cbTrackers_->isChecked(), cbInvisible_->isChecked(), cbCollapse_->isChecked(), true);
        cleanOut_->setPlainText(rep.text);

        while (auto *item = removedChipsLay_->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        bool any = false;
        for (const QString &trKey : rep.removedTrackers) {
            removedChipsLay_->addWidget(pt::makeBadge(QString("✓ %1").arg(trKey), "ptBadgeOk"));
            any = true;
        }
        if (rep.invisibleCount > 0) {
            removedChipsLay_->addWidget(pt::makeBadge(
                pt::tr("✓ %1 невидимих", "✓ %1 invisible").arg(rep.invisibleCount), "ptBadgeOk"));
            any = true;
        }
        if (rep.nbspCount > 0) {
            removedChipsLay_->addWidget(pt::makeBadge(
                pt::tr("✓ %1 NBSP", "✓ %1 NBSP").arg(rep.nbspCount), "ptBadgeOk"));
            any = true;
        }
        if (!any) {
            auto *lbl = new QLabel(src.isEmpty()
                                       ? pt::tr("Вставте текст або посилання для аналізу трекерів.", "Paste text or a URL to inspect removed trackers.")
                                       : pt::tr("✓ Текст вже чистий — трекерів і сміттєвих символів не знайдено.", "✓ Already clean — no trackers or invisible garbage found."));
            lbl->setProperty("ptMuted", true);
            removedChipsLay_->addWidget(lbl);
        }
        removedChipsLay_->addStretch();
    }

    void updateTransformStats() {
        const QString t = transEdit_->toPlainText();
        static const QRegularExpression wordRe(QStringLiteral("\\S+"));
        int words = 0;
        auto it = wordRe.globalMatch(t);
        while (it.hasNext()) { it.next(); ++words; }
        const int lines = t.isEmpty() ? 0 : t.count('\n') + 1;
        statsWords_->setText(pt::tr("%1 слів", "%1 words").arg(words));
        statsChars_->setText(pt::tr("%1 симв.", "%1 chars").arg(t.size()));
        statsLines_->setText(pt::tr("%1 рядк.", "%1 lines").arg(lines));
        statsBytes_->setText(pt::formatBytes(t.toUtf8().size()));
    }

    void scanClipboardBanner(const QString &clip) {
        bannerFixedResult_.clear();
        if (clip.isEmpty() || clip.size() > 8192) {
            smartBanner_->setVisible(false);
            return;
        }
        const auto rep = cleanTextDetailed(clip);
        if (!rep.removedTrackers.isEmpty() || rep.invisibleCount > 0) {
            QStringList items;
            for (const QString &k : rep.removedTrackers) items.append(k.toHtmlEscaped());
            if (rep.invisibleCount > 0) {
                items.append(pt::tr("%1 невидимих", "%1 invisible chars").arg(rep.invisibleCount).toHtmlEscaped());
            }
            smartBannerText_->setText(
                pt::tr("<b>У буфері обміну виявлено трекери:</b> %1",
                       "<b>Clipboard contains trackers:</b> %1").arg(items.join(", ")));
            smartBannerBtn_->setText(pt::tr("Очистити й скопіювати", "Clean && Copy Now"));
            bannerFixedResult_ = rep.text;
            bannerSwitchLayout_ = false;
            smartBanner_->setVisible(true);
            return;
        }
        if (looksLikeMistypedLayout(clip)) {
            const QString fixed = convertLayout(clip);
            const QString srcPreview = clip.size() > 40 ? clip.left(40) + "…" : clip;
            const QString dstPreview = fixed.size() > 40 ? fixed.left(40) + "…" : fixed;
            smartBannerText_->setText(
                pt::tr("<b>Схоже на помилкову розкладку в буфері:</b> «%1» → «%2»",
                       "<b>Clipboard looks mistyped:</b> \"%1\" → \"%2\"")
                    .arg(srcPreview.toHtmlEscaped(), dstPreview.toHtmlEscaped()));
            smartBannerBtn_->setText(pt::tr("Виправити й скопіювати", "Fix && Copy Now"));
            bannerFixedResult_ = fixed;
            bannerSwitchLayout_ = true;
            smartBanner_->setVisible(true);
            return;
        }
        smartBanner_->setVisible(false);
    }

    void applySmartBannerAction() {
        if (bannerFixedResult_.isEmpty()) return;
        writeClipboardText(bannerFixedResult_, true);
        if (bannerSwitchLayout_) switchKeyboardLayout();
        status_->setText(pt::tr("Буфер обміну оновлено (можна тиснути Ctrl+V).", "Clipboard updated (ready to Ctrl+V)."));
        smartBanner_->setVisible(false);
    }

    void pullFromClipboardToActiveTab() {
        const QString clip = readClipboardText();
        const int idx = tabs_->currentIndex();
        if (idx == 0) layoutIn_->setPlainText(clip);
        else if (idx == 1) cleanIn_->setPlainText(clip);
        else transEdit_->setPlainText(clip);
        scanClipboardBanner(clip);
    }

    QTabWidget *tabs_ = nullptr;
    QFrame *smartBanner_ = nullptr;
    QLabel *smartBannerText_ = nullptr;
    QPushButton *smartBannerBtn_ = nullptr;
    QString bannerFixedResult_;
    bool bannerSwitchLayout_ = false;

    QButtonGroup *dirGroup_ = nullptr;
    QPlainTextEdit *layoutIn_ = nullptr;
    QPlainTextEdit *layoutOut_ = nullptr;
    QLabel *layoutInCount_ = nullptr;
    QLabel *layoutOutLabel_ = nullptr;
    QLabel *layoutDirBadge_ = nullptr;

    QCheckBox *cbTrackers_ = nullptr;
    QCheckBox *cbInvisible_ = nullptr;
    QCheckBox *cbCollapse_ = nullptr;
    QHBoxLayout *removedChipsLay_ = nullptr;
    QPlainTextEdit *cleanIn_ = nullptr;
    QPlainTextEdit *cleanOut_ = nullptr;

    QPlainTextEdit *transEdit_ = nullptr;
    QStringList transUndoStack_;
    QPushButton *transUndoBtn_ = nullptr;
    QLabel *statsWords_ = nullptr;
    QLabel *statsChars_ = nullptr;
    QLabel *statsLines_ = nullptr;
    QLabel *statsBytes_ = nullptr;

    QLabel *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-typos");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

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

#include "main.moc"
