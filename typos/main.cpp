#include <QtWidgets>
#include <QtDBus>
#include <QUrl>
#include <QStringDecoder>
#include <QRegularExpression>
#include <algorithm>
#include "../ui_kit.h"
#include "../clipboard.h"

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
    // Do not guess based on prefixes or generic names like feature, si or ref_url.
    static const QSet<QString> exact = {
        "utm_source", "utm_medium", "utm_campaign", "utm_term", "utm_content", "utm_id",
        "utm_source_platform", "utm_creative_format", "utm_marketing_tactic",
        "fbclid", "gclid", "gbraid", "wbraid", "yclid", "dclid", "msclkid",
        "igshid", "_hsenc", "_hsmi", "mkt_tok", "mc_cid", "mc_eid",
        "vero_id", "oly_anon_id", "oly_enc_id"
    };
    return exact.contains(key);
}

struct CleanReport {
    QString text;
    QStringList removedTrackers;
    int invisibleCount = 0;
    int nbspCount = 0;
    bool changed = false;
};

QString cleanUrl(const QString &raw, QStringList *removedParams = nullptr) {
    const qsizetype query = raw.indexOf('?');
    const qsizetype fragment = raw.indexOf('#');
    if (query < 0 || (fragment >= 0 && fragment < query)) return raw;

    // Leave surrounding prose, balanced parentheses and the fragment alone.
    qsizetype end = fragment >= 0 ? fragment : raw.size();
    if (fragment < 0) {
        auto parens = raw.count(')') - raw.count('(');
        auto brackets = raw.count(']') - raw.count('[');
        while (end > query + 1) {
            const QChar c = raw.at(end - 1);
            if (c == ')') {
                if (parens-- <= 0) break;
            } else if (c == ']') {
                if (brackets-- <= 0) break;
            } else if (!QStringLiteral(".,;:!?").contains(c)) {
                break;
            }
            --end;
        }
    }
    const QUrl url(raw.left(end), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) return raw;

    // Decode keys for matching only. QUrl reserialization can change even the
    // untouched parts of a URL (escape case, Unicode, host and bare flags).
    const auto parts = QStringView(raw).mid(query + 1, end - query - 1).split('&');
    QStringList removed;
    QString kept;
    bool hasKept = false;
    for (const auto part : parts) {
        const auto eq = part.indexOf('=');
        const auto key = QUrl::fromPercentEncoding((eq < 0 ? part : part.left(eq)).toUtf8());
        const auto lower = key.toLower();
        if (lower == "sig" || lower == "signature" || lower.endsWith("-signature") ||
            lower == "oauth_signature") return raw;
        if (isTrackingParam(lower)) {
            removed.append(key);
        } else {
            if (hasKept) kept += '&';
            kept += part;
            hasKept = true;
        }
    }
    if (removed.isEmpty()) return raw;
    if (removedParams) {
        for (const auto &key : removed)
            if (!removedParams->contains(key)) removedParams->append(key);
    }
    QString result = raw.left(query);
    if (hasKept) result += '?' + kept;
    result += QStringView(raw).mid(end);
    return result;
}

CleanReport cleanTextDetailed(const QString &orig,
                              bool stripTrackers = true,
                              bool stripInvisible = false,
                              bool collapseBlank = false,
                              bool trimLines = false) {
    CleanReport rep;
    QString text = orig;

    if (stripInvisible) {
        static const QRegularExpression invisibleRe(
            QStringLiteral("[\\x{200B}\\x{2060}\\x{FEFF}\\x{00AD}]"));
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
        static const QRegularExpression urlRe(QStringLiteral("\\bhttps?://[^\\s<>\"']+"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        QString rebuilt;
        qsizetype lastPos = 0;
        auto it = urlRe.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            const auto cleaned = cleanUrl(m.captured(), &rep.removedTrackers);
            if (cleaned == m.capturedView()) continue;
            rebuilt.append(QStringView(text).mid(lastPos, m.capturedStart() - lastPos));
            rebuilt.append(cleaned);
            lastPos = m.capturedEnd();
        }
        if (lastPos) {
            rebuilt.append(QStringView(text).mid(lastPos));
            result = std::move(rebuilt);
        }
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
        static const QRegularExpression multiBlank(QStringLiteral("((?:\\r?\\n){2})(?:\\r?\\n)+"));
        result.replace(multiBlank, QStringLiteral("\\1"));
    }

    rep.text = result;
    rep.changed = (result != orig);
    return rep;
}

QString cleanText(const QString &text) {
    return cleanTextDetailed(text).text;
}

bool cleanExamplesPass() {
    const QString spaces = QStringLiteral("  \tA\u00a0B \r\n\u200cX\u200dY\u200b  \n\n\n");
    const QString url = QStringLiteral("HTTPS://Example.org/%7eA?feature=1&si=x&flag&k=%26%3d%2b&k=+#frag");
    const QString signedUrl = QStringLiteral("https://example.org/?utm_source=x&X-Amz-Signature=a");
    return cleanText(spaces) == spaces &&
           cleanText(spaces + url + spaces) == spaces + url + spaces &&
           cleanText(QString(url).replace("&flag", "&%75tm_source=x&flag")) == url &&
           cleanText(signedUrl) == signedUrl &&
           cleanTextDetailed("a\r\n\r\n\r\nb", false, false, true).text == "a\r\n\r\nb" &&
           cleanText("(https://example.org/Foo_(bar)?fbclid=x).") == "(https://example.org/Foo_(bar))." &&
           cleanTextDetailed(spaces, false, true).text == QStringLiteral("  \tA B \r\n\u200cX\u200dY  \n\n\n");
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
        {u'ь', ""}, {u'ю', "iu"}, {u'я', "ia"},
    };
    QString out;
    out.reserve(input.size() * 2);
    for (int i = 0; i < input.size(); ++i) {
        const QChar c = input[i];
        const bool isUpper = c.isUpper();
        const QChar low = c.toLower();
        const auto apostrophe = [](QChar ch) { return ch == u'\'' || ch == u'’' || ch == u'ʼ'; };
        if (apostrophe(c) && i && i + 1 < input.size() &&
            lowerMap.contains(input[i - 1].toLower()) && lowerMap.contains(input[i + 1].toLower())) continue;
        const bool wordStart = !i || (!input[i - 1].isLetter() &&
            !(i >= 2 && apostrophe(input[i - 1]) && lowerMap.contains(input[i - 2].toLower())));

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
        if (low == u'г' && i && input[i - 1].toLower() == u'з') rep = "gh";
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

QString decodeText(const QByteArray &bytes) {
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom |
                                               QStringConverter::Flag::Stateless);
    const QString text = decoder(bytes);
    return decoder.hasError() || text.contains(QChar::Null) ? QString() : text;
}

void readClipboardText(QObject *owner, std::function<void(QString)> done) {
    if (pt::useX11()) return done(QApplication::clipboard()->text());
    pt::clipboardCommand(owner, "wl-paste", {"-n", "--type", "text"}, {},
                     [done = std::move(done)](bool ok, const QByteArray &bytes) {
        done(ok ? decodeText(bytes) : QString());
    });
}

void switchKeyboardLayout(QObject *owner, std::function<void(bool)> done) {
    const auto message = QDBusMessage::createMethodCall("org.kde.keyboard", "/Layouts",
                                                       "org.kde.KeyboardLayouts", "switchToNextLayout");
    auto *call = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 2000), owner);
    QObject::connect(call, &QDBusPendingCallWatcher::finished, owner,
                     [done = std::move(done)](QDBusPendingCallWatcher *reply) {
        const auto args = reply->reply().arguments();
        const bool ok = !reply->isError() && (args.isEmpty() || args.first().toBool());
        reply->deleteLater();
        done(ok);
    });
}

QString readError() {
    return pt::tr("Немає тексту або не вдалося прочитати буфер обміну.",
                  "No text available or the clipboard could not be read.");
}

QString switchError() {
    return pt::tr("Текст скопійовано, але KWin не змінив розкладку.",
                  "Text copied, but KWin could not switch the keyboard layout.");
}

void notify(const QString &title, const QString &body) {
    QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "preferences-desktop-keyboard", title, body});
}

// QTextDocument::toPlainText folds NBSP; preserve imported line endings too
// until the user actually changes the document.
class SourceEdit : public QPlainTextEdit {
    QString original_;
    bool loading_ = false;
public:
    SourceEdit() {
        connect(this, &QPlainTextEdit::textChanged, this, [this] {
            if (!loading_) original_.clear();
        });
    }
    void load(const QString &text) {
        original_ = text;
        loading_ = true;
        setPlainText(text);
        loading_ = false;
    }
    QString source() const {
        if (!original_.isNull()) return original_;
        return document()->toRawText().replace(QChar::ParagraphSeparator, '\n');
    }
protected:
    void insertFromMimeData(const QMimeData *source) override {
        const auto cursor = textCursor();
        if (!source->hasText() || cursor.selectionStart() != 0 ||
            cursor.selectionEnd() != document()->characterCount() - 1) {
            QPlainTextEdit::insertFromMimeData(source);
            return;
        }
        original_ = source->text();
        loading_ = true;
        insertPlainText(original_);
        loading_ = false;
    }
};

class TyposWindow final : public QWidget {
    Q_OBJECT
public:
    explicit TyposWindow(const QString &input) {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Розумний текст і розкладка · KDE PowerToys", "Smart Text & Layout · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("preferences-desktop-keyboard"));
        resize(880, 620);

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
            {},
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
        banRefresh->setAccessibleName(banRefresh->toolTip());
        banLay->addWidget(banIcon);
        banLay->addWidget(smartBannerText_, 1);
        banLay->addWidget(smartBannerBtn_);
        banLay->addWidget(banRefresh);
        smartBanner_->setVisible(false);
        root->addWidget(smartBanner_);

        tabs_ = new QTabWidget();
        tabs_->addTab(buildLayoutTab(), QIcon::fromTheme("input-keyboard"),
                      pt::tr("Розкладка", "Layout Fixer"));
        tabs_->addTab(buildCleanTab(), QIcon::fromTheme("edit-clear"),
                      pt::tr("Очищення", "Clean Paste"));
        tabs_->addTab(buildTransformTab(), QIcon::fromTheme("format-text-uppercase"),
                      pt::tr("Перетворення", "Text Transforms"));
        root->addWidget(tabs_, 1);

        status_ = new QLabel(pt::tr("Ctrl+Enter — копіювати результат", "Ctrl+Enter to copy the result"));
        status_->setProperty("ptMuted", true);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        root->addWidget(status_);

        for (auto *edit : {layoutIn_, cleanIn_, transEdit_}) {
            connect(edit, &QPlainTextEdit::textChanged, smartBanner_, &QWidget::hide);
        }
        for (auto *option : {cbTrackers_, cbInvisible_, cbCollapse_, cbTrim_})
            connect(option, &QCheckBox::toggled, smartBanner_, &QWidget::hide);
        connect(dirGroup_, &QButtonGroup::idClicked, smartBanner_, &QWidget::hide);

        connect(pullBtn, &QPushButton::clicked, this, &TyposWindow::pullFromClipboardToActiveTab);
        connect(switchBtn, &QPushButton::clicked, this, [this] {
            switchKeyboardLayout(this, [this](bool ok) {
                status_->setText(ok ? pt::tr("Розкладку клавіатури KWin перемкнуто.", "KWin keyboard layout switched.")
                                    : pt::tr("Не вдалося перемкнути розкладку через KWin D-Bus.", "Could not switch layout via KWin D-Bus."));
            });
        });
        connect(banRefresh, &QToolButton::clicked, this, [this] { requestClipboard(nullptr); });
        connect(smartBannerBtn_, &QPushButton::clicked, this, &TyposWindow::applySmartBannerAction);

        if (input.isNull()) requestClipboard(nullptr, true);
        else loadEditors(input);
        layoutIn_->setFocus();
    }

protected:
    void closeEvent(QCloseEvent *event) override {
        if (!copyBusy_) return QWidget::closeEvent(event);
        closePending_ = true;
        event->ignore();
    }

private:
    void loadEditors(const QString &text) {
        layoutIn_->load(text);
        cleanIn_->load(text);
        transEdit_->load(text);
    }

    void finishCopy(const QString &message) {
        copyBusy_ = false;
        status_->setText(message);
        if (closePending_) close();
    }
    void requestClipboard(SourceEdit *target, bool initial = false) {
        const auto request = ++readRequest_;
        const int revision = target ? target->document()->revision() : 0;
        readClipboardText(this, [this, request, target, revision, initial](const QString &clip) {
            if (request != readRequest_) return;
            if (clip.isEmpty()) {
                smartBanner_->hide();
                if (!initial) status_->setText(readError());
                return;
            }
            if (initial) {
                if (!layoutIn_->document()->isEmpty() || !cleanIn_->document()->isEmpty() ||
                    !transEdit_->document()->isEmpty()) return;
                if (clip.size() > 8192) {
                    status_->setText(pt::tr("Великий текст. Натисніть «З буфера», щоб завантажити його.",
                                            "Large clipboard. Choose From Clipboard to load it."));
                    return;
                }
                loadEditors(clip);
            } else if (target) {
                if (target->document()->revision() != revision) return;
                target->load(clip);
                target->setFocus();
                status_->setText(pt::tr("Текст завантажено з буфера обміну.", "Loaded text from clipboard."));
            }
            scanClipboardBanner(clip);
            if (initial && !bannerFixedResult_.isEmpty() && !bannerSwitchLayout_) {
                tabs_->setCurrentIndex(1);
                cleanIn_->setFocus();
            }
        });
    }

    void copyText(const QString &text, const QString &message, bool changeLayout = false, bool banner = false) {
        if (copyBusy_) {
            status_->setText(pt::tr("Зачекайте завершення копіювання.", "Wait for the current copy to finish."));
            return;
        }
        if (text.isEmpty()) {
            status_->setText(pt::tr("Немає тексту для копіювання.", "No text to copy."));
            return;
        }
        ++readRequest_;
        copyBusy_ = true;
        status_->setText(pt::tr("Копіювання…", "Copying…"));
        pt::writeClipboardText(this, text, [this, message, changeLayout, banner](bool ok) {
            if (!ok) return finishCopy(pt::copyError());
            if (banner) smartBanner_->hide();
            if (!changeLayout) return finishCopy(message);
            switchKeyboardLayout(this, [this, message](bool switched) {
                finishCopy(switched ? message : switchError());
            });
        });
    }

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
            {"EN → UK", static_cast<int>(Direction::EnToUk)},
            {"UK/RU → EN", static_cast<int>(Direction::UkToEn)},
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

        auto *examples = new QPushButton(pt::tr("Приклади", "Examples"));
        auto *menu = new QMenu(examples);
        for (const QString &sample : QStringList{"ghbdsn cdsn!", "Руддщ цщкдв!"}) {
            menu->addAction(sample, [this, sample] {
                dirGroup_->button(static_cast<int>(Direction::Auto))->setChecked(true);
                layoutIn_->load(sample);
            });
        }
        examples->setMenu(menu);
        bar->addWidget(examples);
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
        layoutIn_ = new SourceEdit();
        layoutIn_->setAccessibleName(pt::tr("Вхідний текст", "Input text"));
        layoutIn_->setPlaceholderText(pt::tr("Вставте текст, набраний не тією розкладкою (напр. ghbdsn)...",
                                             "Type or paste mistyped text (e.g. ghbdsn)..."));
        leftLay->addWidget(layoutIn_, 1);

        auto *swapCol = new QVBoxLayout();
        swapCol->addStretch();
        auto *swapBtn = new QToolButton();
        swapBtn->setText("⇄");
        swapBtn->setToolTip(pt::tr("Поміняти місцями вхід і результат", "Swap input and output"));
        swapBtn->setAccessibleName(swapBtn->toolTip());
        swapBtn->setMinimumSize(36, 36);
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
        layoutOut_->setAccessibleName(pt::tr("Виправлений текст", "Fixed text"));
        layoutOut_->setReadOnly(true);
        rightLay->addWidget(layoutOut_, 1);

        panes->addWidget(leftCard, 1);
        panes->addLayout(swapCol);
        panes->addWidget(rightCard, 1);
        lay->addLayout(panes, 1);

        auto *actions = new QHBoxLayout();
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        auto *copySwitchBtn = new QPushButton(QIcon::fromTheme("object-flip-horizontal"),
                                              pt::tr("Копіювати й перемкнути", "Copy + Switch Layout"));
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"),
                                        pt::tr("Копіювати результат", "Copy Result"));
        copyBtn->setProperty("ptPrimary", true);
        copyBtn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        actions->addWidget(clearBtn);
        actions->addStretch();
        actions->addWidget(copySwitchBtn);
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(layoutIn_, &QPlainTextEdit::textChanged, this, &TyposWindow::recomputeLayout);
        connect(dirGroup_, &QButtonGroup::idClicked, this, [this](int) { recomputeLayout(); });
        connect(swapBtn, &QToolButton::clicked, this, [this] {
            const QString out = layoutResult_;
            if (out.isEmpty()) return;
            const auto curDir = static_cast<Direction>(dirGroup_->checkedId());
            if (curDir == Direction::EnToUk || curDir == Direction::EnToRu) {
                if (auto *b = dirGroup_->button(static_cast<int>(Direction::UkToEn))) b->setChecked(true);
            } else if (curDir == Direction::UkToEn) {
                if (auto *b = dirGroup_->button(static_cast<int>(Direction::EnToUk))) b->setChecked(true);
            }
            layoutIn_->load(out);
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] { layoutIn_->clear(); });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            copyText(layoutResult_, pt::tr("Виправлений текст скопійовано в буфер обміну.", "Fixed text copied to clipboard."));
        });
        connect(copySwitchBtn, &QPushButton::clicked, this, [this] {
            copyText(layoutResult_, pt::tr("Скопійовано і перемкнуто розкладку KWin.", "Copied and switched KWin layout."), true);
        });

        return w;
    }

    QWidget *buildCleanTab() {
        auto *w = new QWidget();
        auto *lay = new QVBoxLayout(w);
        lay->setContentsMargins(12, 12, 12, 12);
        lay->setSpacing(10);

        auto *opts = new QGridLayout();
        cbTrackers_ = new QCheckBox(pt::tr("Видаляти URL-трекери", "Strip URL trackers"));
        cbTrackers_->setChecked(true);
        cbInvisible_ = new QCheckBox(pt::tr("Невидимі символи та NBSP", "Invisible Unicode && NBSP"));
        cbInvisible_->setToolTip(pt::tr("Видаляє м’які переноси, пробіли нульової ширини, WORD JOINER і BOM. Замінює NBSP пробілом.",
                                         "Remove soft hyphens, zero-width spaces, word joiners and BOMs. Replace NBSP with a space."));
        cbCollapse_ = new QCheckBox(pt::tr("Згортати порожні рядки", "Collapse blank lines"));
        cbTrim_ = new QCheckBox(pt::tr("Обрізати пробіли", "Trim whitespace"));
        auto *exUrlBtn = new QPushButton(pt::tr("Приклад URL", "Sample URL"));
        exUrlBtn->setProperty("ptChip", true);

        opts->addWidget(cbTrackers_, 0, 0);
        opts->addWidget(cbInvisible_, 0, 1);
        opts->addWidget(cbCollapse_, 1, 0);
        opts->addWidget(cbTrim_, 1, 1);
        opts->addWidget(exUrlBtn, 0, 2, 2, 1);
        lay->addLayout(opts);

        cleanSummary_ = new QLabel;
        cleanSummary_->setTextFormat(Qt::PlainText);
        cleanSummary_->setWordWrap(true);
        cleanSummary_->setProperty("ptMuted", true);
        lay->addWidget(cleanSummary_);

        auto *split = new QSplitter(Qt::Horizontal);
        split->setChildrenCollapsible(false);
        auto *inCard = pt::makeCard();
        auto *inLay = new QVBoxLayout(inCard);
        inLay->setContentsMargins(10, 10, 10, 10);
        inLay->addWidget(new QLabel(QString("<b>%1</b>").arg(pt::tr("Сирий текст або URL", "Raw Text or URL"))));
        cleanIn_ = new SourceEdit();
        cleanIn_->setAccessibleName(pt::tr("Сирий текст або URL", "Raw text or URL"));
        cleanIn_->setPlaceholderText(pt::tr("Вставте посилання з ?utm_source=...&fbclid=... або текст із невидимими символами",
                                            "Paste a URL with ?utm_source=...&fbclid=... or text with invisible characters"));
        inLay->addWidget(cleanIn_, 1);

        auto *outCard = pt::makeCard();
        auto *outLay = new QVBoxLayout(outCard);
        outLay->setContentsMargins(10, 10, 10, 10);
        outLay->addWidget(new QLabel(QString("<b>%1</b>").arg(pt::tr("Чистий результат", "Cleaned Output"))));
        cleanOut_ = new QPlainTextEdit();
        cleanOut_->setAccessibleName(pt::tr("Чистий результат", "Cleaned output"));
        cleanOut_->setReadOnly(true);
        outLay->addWidget(cleanOut_, 1);

        split->addWidget(inCard);
        split->addWidget(outCard);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 1);
        lay->addWidget(split, 1);

        auto *actions = new QHBoxLayout();
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати чистий текст", "Copy Clean Text"));
        copyBtn->setProperty("ptPrimary", true);
        copyBtn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        actions->addStretch();
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(cleanIn_, &QPlainTextEdit::textChanged, this, &TyposWindow::recomputeClean);
        connect(cbTrackers_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(cbInvisible_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(cbCollapse_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(cbTrim_, &QCheckBox::toggled, this, &TyposWindow::recomputeClean);
        connect(exUrlBtn, &QPushButton::clicked, this, [this] {
            cleanIn_->load("https://example.org/article?id=42&utm_source=share&fbclid=abc#intro");
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            copyText(cleanResult_, pt::tr("Очищений текст скопійовано в буфер обміну.", "Cleaned text copied to clipboard."));
        });

        recomputeClean();
        return w;
    }

    QWidget *buildTransformTab() {
        auto *w = new QWidget();
        auto *lay = new QVBoxLayout(w);
        lay->setContentsMargins(12, 12, 12, 12);
        lay->setSpacing(10);

        auto *grid = new QGridLayout;
        grid->setSpacing(6);
        int index = 0;
        auto addTx = [&](const QString &label, std::function<QString(const QString &)> fn) {
            auto *btn = new QPushButton(label);
            btn->setProperty("ptChip", true);
            connect(btn, &QPushButton::clicked, this, [this, fn, label] {
                const QString cur = transEdit_->source();
                if (cur.isEmpty()) {
                    status_->setText(pt::tr("Спершу введіть текст.", "Enter text first."));
                    transEdit_->setFocus();
                    return;
                }
                const QString result = fn(cur);
                if (cur == result) {
                    status_->setText(pt::tr("Текст не змінився.", "Text unchanged."));
                    return;
                }
                transUndoStack_.append(cur);
                transUndoBtn_->setEnabled(true);
                loadingTransform_ = true;
                transEdit_->load(result);
                loadingTransform_ = false;
                status_->setText(pt::tr("Застосовано: %1", "Applied: %1").arg(label));
            });
            grid->addWidget(btn, index / 3, index % 3);
            ++index;
        };

        addTx(pt::tr("малі літери", "lowercase"), [](const QString &s) { return s.toLower(); });
        addTx(pt::tr("ВЕЛИКІ ЛІТЕРИ", "UPPERCASE"), [](const QString &s) { return s.toUpper(); });
        addTx(pt::tr("Змінити регістр", "Invert Case"), invertCase);
        addTx(pt::tr("Кожне Слово", "Title Case"), toTitleCase);
        addTx(pt::tr("Як у реченні", "Sentence case"), toSentenceCase);
        addTx(pt::tr("З'єднати рядки", "Join Lines"), [](const QString &s) {
            QStringList parts;
            for (const QString &line : s.split('\n')) {
                const QString t = line.trimmed();
                if (!t.isEmpty()) parts.append(t);
            }
            return parts.join(' ');
        });
        auto transformLines = [&](const QString &label, auto change) {
            addTx(label, [change](const QString &text) {
                const QString separator = text.contains("\r\n") ? "\r\n" : "\n";
                auto lines = text.split(separator);
                const bool terminated = lines.last().isEmpty();
                if (terminated) lines.removeLast();
                change(lines);
                if (terminated && !lines.isEmpty()) lines.append(QString());
                return lines.join(separator);
            });
        };
        transformLines(pt::tr("Прибрати порожні", "Remove Blank Lines"), [](QStringList &lines) {
            lines.removeIf([](const QString &line) { return line.trimmed().isEmpty(); });
        });
        transformLines(pt::tr("Сортувати A→Z", "Sort A→Z"), [](QStringList &lines) {
            std::stable_sort(lines.begin(), lines.end(), [](const QString &a, const QString &b) {
                return a.compare(b, Qt::CaseInsensitive) < 0;
            });
        });
        transformLines(pt::tr("Без дублікатів", "Deduplicate"), [](QStringList &lines) { lines.removeDuplicates(); });
        addTx(pt::tr("Латиницею", "UA → Latin"), transliterateUaToLatin);
        addTx(pt::tr("Для URL", "URL Slug"), toSlug);
        lay->addLayout(grid);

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

        transEdit_ = new SourceEdit();
        transEdit_->setAccessibleName(pt::tr("Текст для перетворення", "Text to transform"));
        transEdit_->setPlaceholderText(pt::tr("Вставте текст для перетворення регістру, сортування, транслітерації або підрахунку слів...",
                                              "Paste text here for case transforms, sorting, deduplication, UA→Latin transliteration, or live word count..."));
        edLay->addWidget(transEdit_, 1);
        lay->addWidget(edCard, 1);

        auto *actions = new QHBoxLayout();
        transUndoBtn_ = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скасувати крок", "Undo Step"));
        transUndoBtn_->setEnabled(false);
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"));
        copyBtn->setProperty("ptPrimary", true);
        copyBtn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        actions->addWidget(transUndoBtn_);
        actions->addStretch();
        actions->addWidget(copyBtn);
        lay->addLayout(actions);

        connect(transEdit_, &QPlainTextEdit::textChanged, this, &TyposWindow::updateTransformStats);
        connect(transEdit_, &QPlainTextEdit::textChanged, this, [this] {
            if (loadingTransform_) return;
            transUndoStack_.clear();
            transUndoBtn_->setEnabled(false);
        });
        connect(transUndoBtn_, &QPushButton::clicked, this, [this] {
            if (transUndoStack_.isEmpty()) return;
            loadingTransform_ = true;
            transEdit_->load(transUndoStack_.takeLast());
            loadingTransform_ = false;
            status_->setText(pt::tr("Перетворення скасовано.", "Transformation undone."));
            transUndoBtn_->setEnabled(!transUndoStack_.isEmpty());
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            copyText(transEdit_->source(), pt::tr("Текст скопійовано в буфер обміну.", "Text copied to clipboard."));
        });

        updateTransformStats();
        return w;
    }

    void recomputeLayout() {
        const QString src = layoutIn_->source();
        layoutInCount_->setText(pt::tr("%1 симв.", "%1 chars").arg(src.size()));
        const auto dir = static_cast<Direction>(dirGroup_->checkedId());
        const Direction eff = (dir == Direction::Auto) ? detectDirection(src) : dir;
        layoutResult_ = convertLayout(src, eff);
        layoutOut_->setPlainText(layoutResult_);
        if (eff == Direction::EnToUk) layoutDirBadge_->setText("EN → UK");
        else if (eff == Direction::EnToRu) layoutDirBadge_->setText("EN → RU");
        else layoutDirBadge_->setText("UK/RU → EN");
    }

    void recomputeClean() {
        const QString src = cleanIn_->source();
        const auto rep = cleanTextDetailed(
            src, cbTrackers_->isChecked(), cbInvisible_->isChecked(), cbCollapse_->isChecked(), cbTrim_->isChecked());
        cleanResult_ = rep.text;
        cleanOut_->setPlainText(cleanResult_);

        QStringList changes;
        if (!rep.removedTrackers.isEmpty())
            changes << pt::tr("Видалено трекери: %1", "Removed trackers: %1")
                           .arg(rep.removedTrackers.size() <= 2 ? rep.removedTrackers.join(", ")
                                                               : QString::number(rep.removedTrackers.size()));
        if (rep.invisibleCount) changes << pt::tr("Невидимі: %1", "Invisible: %1").arg(rep.invisibleCount);
        if (rep.nbspCount) changes << QString("NBSP: %1").arg(rep.nbspCount);
        cleanSummary_->setToolTip(rep.removedTrackers.join(", "));
        cleanSummary_->setText(!changes.isEmpty() ? changes.join(" · ")
            : src.isEmpty() ? pt::tr("Вставте текст або URL.", "Paste text or a URL.")
            : rep.changed ? pt::tr("Пробіли змінено.", "Whitespace adjusted.")
                          : pt::tr("Вибрані параметри не змінили текст.", "No changes with the selected options."));
    }

    void updateTransformStats() {
        const QString t = transEdit_->source();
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
        if (!rep.removedTrackers.isEmpty()) {
            smartBannerText_->setText(pt::tr("У буфері є посилання з трекерами.", "Clipboard contains tracking links."));
            smartBannerBtn_->setText(pt::tr("Очистити й скопіювати", "Clean && Copy Now"));
            smartBannerBtn_->setToolTip(pt::tr("Видалити трекери з посилань і скопіювати текст.",
                                               "Remove tracking parameters and copy the text."));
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
            smartBannerBtn_->setToolTip(pt::tr("Скопіювати виправлений текст і змінити розкладку клавіатури.",
                                               "Copy the corrected text and switch the keyboard layout."));
            bannerFixedResult_ = fixed;
            bannerSwitchLayout_ = true;
            smartBanner_->setVisible(true);
            return;
        }
        smartBanner_->setVisible(false);
    }

    void applySmartBannerAction() {
        if (bannerFixedResult_.isEmpty()) return;
        copyText(bannerFixedResult_, pt::tr("Буфер обміну оновлено (можна тиснути Ctrl+V).", "Clipboard updated (ready to Ctrl+V)."),
                 bannerSwitchLayout_, true);
    }

    void pullFromClipboardToActiveTab() {
        const int idx = tabs_->currentIndex();
        requestClipboard(idx == 0 ? layoutIn_ : idx == 1 ? cleanIn_ : transEdit_);
    }

    quint64 readRequest_ = 0;
    bool copyBusy_ = false, closePending_ = false, loadingTransform_ = false;
    QString layoutResult_, cleanResult_;
    QTabWidget *tabs_ = nullptr;
    QFrame *smartBanner_ = nullptr;
    QLabel *smartBannerText_ = nullptr;
    QPushButton *smartBannerBtn_ = nullptr;
    QString bannerFixedResult_;
    bool bannerSwitchLayout_ = false;

    QButtonGroup *dirGroup_ = nullptr;
    SourceEdit *layoutIn_ = nullptr;
    QPlainTextEdit *layoutOut_ = nullptr;
    QLabel *layoutInCount_ = nullptr;
    QLabel *layoutOutLabel_ = nullptr;
    QLabel *layoutDirBadge_ = nullptr;

    QCheckBox *cbTrackers_ = nullptr;
    QCheckBox *cbInvisible_ = nullptr;
    QCheckBox *cbCollapse_ = nullptr;
    QLabel *cleanSummary_ = nullptr;
    QCheckBox *cbTrim_ = nullptr;
    SourceEdit *cleanIn_ = nullptr;
    QPlainTextEdit *cleanOut_ = nullptr;

    SourceEdit *transEdit_ = nullptr;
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
    // Paste supplies the exact selected UTF-8 bytes through a pipe, never argv
    // or the global clipboard. This mode has no GUI or clipboard side effects.
    if (argc == 2) {
        const QByteArrayView mode(argv[1]);
        if (mode == "--test-clean") return cleanExamplesPass() ? 0 : 1;
        if (mode == "--filter-clean" || mode == "--filter-fix") {
            QFile input, output;
            if (!input.open(stdin, QIODevice::ReadOnly) || !output.open(stdout, QIODevice::WriteOnly)) return 1;
            const auto text = decodeText(input.readAll());
            if (input.error() != QFile::NoError || text.isEmpty()) return 1;
            const auto bytes = (mode == "--filter-clean" ? cleanText(text) : convertLayout(text)).toUtf8();
            return !bytes.isEmpty() && output.write(bytes) == bytes.size() && output.flush() ? 0 : 1;
        }
        if (mode == "--switch-layout") {
            QCoreApplication app(argc, argv);
            QTimer::singleShot(0, &app, [&app] {
                switchKeyboardLayout(&app, [](bool ok) { QCoreApplication::exit(ok ? 0 : 1); });
            });
            return app.exec();
        }
    }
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
    if (args.contains("--fix") || args.contains("--clean")) {
        const bool fix = args.contains("--fix");
        const auto finish = [](const QString &message, int code) {
            if (code) QTextStream(stderr) << message << '\n';
            notify(pt::tr("Розумний текст і розкладка", "Smart Text & Layout"), message);
            QCoreApplication::exit(code);
        };
        QTimer::singleShot(0, &app, [&app, fix, finish] {
            readClipboardText(&app, [&app, fix, finish](const QString &clip) {
                if (clip.isEmpty()) return finish(readError(), 1);
                pt::writeClipboardText(&app, fix ? convertLayout(clip) : cleanText(clip), [&app, fix, finish](bool ok) {
                    if (!ok) return finish(pt::copyError(), 1);
                    if (!fix) return finish(pt::tr("Текст очищено (Ctrl+V)", "Clipboard cleaned (Ctrl+V)"), 0);
                    switchKeyboardLayout(&app, [finish](bool switched) {
                        if (!switched) return finish(switchError(), 2);
                        finish(pt::tr("Розкладку виправлено (Ctrl+V)", "Layout fixed (Ctrl+V)"), 0);
                    });
                });
            });
        });
        return app.exec();
    }

    QString input;
    if (args.contains("--stdin")) {
        QFile file;
        if (!file.open(stdin, QIODevice::ReadOnly)) return 1;
        input = decodeText(file.readAll());
        if (file.error() != QFile::NoError || input.isEmpty()) return 1;
    }
    TyposWindow w(input);
    w.show();
    return app.exec();
}

#include "main.moc"
