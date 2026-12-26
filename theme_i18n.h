#pragma once

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMutex>
#include <QMutexLocker>
#include <QPalette>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <algorithm>
#include <cmath>

namespace pt {

struct LangEntry {
    const char *code;
    const char *flag;
    const char *nativeName;
};

inline const QList<LangEntry> &supportedLanguages() {
    static const QList<LangEntry> langs = {
        {"en",    "🇺🇸", "English"},
        {"uk",    "🇺🇦", "Українська"},
        {"be",    "🇧🇾", "Беларуская"},
        {"pl",    "🇵🇱", "Polski"},
        {"cs",    "🇨🇿", "Čeština"},
        {"de",    "🇩🇪", "Deutsch"},
        {"nl",    "🇳🇱", "Nederlands"},
        {"fr",    "🇫🇷", "Français"},
        {"es",    "🇪🇸", "Español"},
        {"pt",    "🇵🇹", "Português"},
        {"it",    "🇮🇹", "Italiano"},
        {"ro",    "🇷🇴", "Română"},
        {"lt",    "🇱🇹", "Lietuvių"},
        {"lv",    "🇱🇻", "Latviešu"},
        {"et",    "🇪🇪", "Eesti"},
        {"fi",    "🇫🇮", "Suomi"},
        {"nb",    "🇳🇴", "Norsk (bokmål)"},
        {"sv",    "🇸🇪", "Svenska"},
        {"da",    "🇩🇰", "Dansk"},
        {"tr",    "🇹🇷", "Türkçe"},
        {"az",    "🇦🇿", "Azərbaycanca"},
        {"ka",    "🇬🇪", "ქართული"},
        {"hy",    "🇦🇲", "Հայերեն"},
        {"kk",    "🇰🇿", "Қазақша"},
        {"zh_CN", "🇨🇳", "简体中文"},
        {"zh_TW", "🇹🇼", "繁體中文"},
        {"ja",    "🇯🇵", "日本語"},
        {"ko",    "🇰🇷", "한국어"},
        {"vi",    "🇻🇳", "Tiếng Việt"},
        {"id",    "🇮🇩", "Bahasa Indonesia"},
    };
    return langs;
}

// A flag is neither a language identifier nor reliably available in desktop fonts.
inline QString languageDisplayName(const LangEntry &entry, const QFontMetrics &font) {
    const auto name = QString::fromUtf8(entry.nativeName);
    for (const QChar ch : name) {
        if (font.inFont(ch)) continue;
        const auto code = QString::fromLatin1(entry.code);
        return QLocale::languageToString(QLocale(code).language()) + " (" + code + ')';
    }
    return name;
}

inline bool isSupportedLang(const QString &code) {
    for (const auto &l : supportedLanguages()) {
        if (code == QLatin1String(l.code)) return true;
    }
    return false;
}

inline QString normalizeLangCode(QString raw) {
    raw = raw.trimmed();
    raw.replace('-', '_');
    if (isSupportedLang(raw)) return raw;
    const QString low = raw.toLower();
    const QString base = low.section('_', 0, 0);
    if (base == "zh") {
        const QString variant = low.section('_', 1, 1);
        if (variant == "tw" || variant == "hk" || variant == "mo" || variant == "hant") return QStringLiteral("zh_TW");
        if (variant == "cn" || variant == "sg" || variant == "hans" || low == "zh") return QStringLiteral("zh_CN");
    }
    if (base == "no" || base == "nn") return QStringLiteral("nb");
    if (isSupportedLang(base)) return base;
    return {};
}

inline QString detectSystemLang() {
    const QLocale sys = QLocale::system();
    switch (sys.language()) {
        case QLocale::Ukrainian: return QStringLiteral("uk");
        case QLocale::Belarusian: return QStringLiteral("be");
        case QLocale::Polish: return QStringLiteral("pl");
        case QLocale::Czech: return QStringLiteral("cs");
        case QLocale::German: return QStringLiteral("de");
        case QLocale::Dutch: return QStringLiteral("nl");
        case QLocale::French: return QStringLiteral("fr");
        case QLocale::Spanish: return QStringLiteral("es");
        case QLocale::Portuguese: return QStringLiteral("pt");
        case QLocale::Italian: return QStringLiteral("it");
        case QLocale::Romanian: return QStringLiteral("ro");
        case QLocale::Lithuanian: return QStringLiteral("lt");
        case QLocale::Latvian: return QStringLiteral("lv");
        case QLocale::Estonian: return QStringLiteral("et");
        case QLocale::Finnish: return QStringLiteral("fi");
        case QLocale::NorwegianBokmal:
        case QLocale::NorwegianNynorsk: return QStringLiteral("nb");
        case QLocale::Swedish: return QStringLiteral("sv");
        case QLocale::Danish: return QStringLiteral("da");
        case QLocale::Turkish: return QStringLiteral("tr");
        case QLocale::Azerbaijani: return QStringLiteral("az");
        case QLocale::Georgian: return QStringLiteral("ka");
        case QLocale::Armenian: return QStringLiteral("hy");
        case QLocale::Kazakh: return QStringLiteral("kk");
        case QLocale::Chinese:
            if (sys.script() == QLocale::TraditionalChineseScript ||
                sys.territory() == QLocale::Taiwan ||
                sys.territory() == QLocale::HongKong ||
                sys.territory() == QLocale::Macau) {
                return QStringLiteral("zh_TW");
            }
            return QStringLiteral("zh_CN");
        case QLocale::Japanese: return QStringLiteral("ja");
        case QLocale::Korean: return QStringLiteral("ko");
        case QLocale::Vietnamese: return QStringLiteral("vi");
        case QLocale::Indonesian: return QStringLiteral("id");
        default: return QStringLiteral("en");
    }
}

namespace detail {
inline QMutex &localeMutex() {
    static QMutex m;
    return m;
}
inline QString &langOverrideStorage() {
    static QString ov;
    return ov;
}
inline QString &cachedSettingLang() {
    static QString s;
    return s;
}
inline QHash<QString, QJsonObject> &catalogs() {
    static QHash<QString, QJsonObject> cache;
    return cache;
}

inline QString findLocaleFile(const QString &lang) {
    const QString rel = QStringLiteral("kde-powertoys/locales/%1.json").arg(lang);
    QStringList candidates;
    if (QCoreApplication::instance()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        candidates << (appDir + QStringLiteral("/../share/") + rel)
                   << (appDir + QStringLiteral("/../locales/%1.json").arg(lang))
                   << (appDir + QStringLiteral("/../../locales/%1.json").arg(lang))
                   << (appDir + QStringLiteral("/locales/%1.json").arg(lang));
    }
    const QString stdPath = QStandardPaths::locate(QStandardPaths::GenericDataLocation, rel);
    if (!stdPath.isEmpty()) candidates << stdPath;
    candidates << (QDir::homePath() + QStringLiteral("/.local/share/") + rel)
               << (QStringLiteral("/usr/share/") + rel)
               << (QStringLiteral("/usr/local/share/") + rel)
               << (QDir::currentPath() + QStringLiteral("/locales/%1.json").arg(lang));
    for (const QString &c : candidates) {
        if (QFileInfo(c).isFile()) return c;
    }
    return {};
}

// Translators may reorder QString::arg placeholders but must keep their arguments.
inline QStringList placeholders(const QString &text) {
    static const QRegularExpression pattern(QStringLiteral("%L?[0-9]{1,2}"));
    QStringList args;
    auto it = pattern.globalMatch(text);
    while (it.hasNext()) args.append(it.next().captured());
    args.sort();
    return args;
}

inline QJsonObject loadCatalog(const QString &lang) {
    const QString path = findLocaleFile(lang);
    if (path.isEmpty()) return {};
    QFile f(path);
    constexpr qint64 maxBytes = 2 * 1024 * 1024;
    if (!f.open(QIODevice::ReadOnly) || f.size() > maxBytes) return {};
    const QByteArray bytes = f.read(maxBytes + 1);
    if (bytes.size() > maxBytes || f.error() != QFileDevice::NoError) return {};
    const auto obj = QJsonDocument::fromJson(bytes).object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString key = it.key();
        const QString value = it.value().toString();
        if (key.trimmed().isEmpty() || value.trimmed().isEmpty()) return {};
        if ((key.contains('%') || value.contains('%')) && placeholders(key) != placeholders(value)) return {};
    }
    return obj;
}

// Called under localeMutex. Cache failures too, so fallback never reopens a file per string.
inline const QJsonObject &catalogFor(const QString &lang) {
    auto &cache = catalogs();
    auto it = cache.constFind(lang);
    if (it != cache.cend()) return it.value();
    return cache.insert(lang, loadCatalog(lang)).value();
}
} // namespace detail

inline void setLangOverride(const QString &code) {
    QMutexLocker lk(&detail::localeMutex());
    detail::langOverrideStorage() = normalizeLangCode(code);
    detail::catalogs().clear();
    detail::cachedSettingLang().clear();
}

inline void reloadLocale() {
    QMutexLocker lk(&detail::localeMutex());
    detail::catalogs().clear();
    detail::cachedSettingLang().clear();
}

inline QString langSetting() {
    QSettings s("KDEPowerToys", "kde-powertoys");
    const QString raw = s.value("ui/lang", "auto").toString();
    const QString norm = normalizeLangCode(raw);
    return norm.isEmpty() ? QStringLiteral("auto") : norm;
}

namespace detail {
inline QString resolvedLangLocked() {
    if (!langOverrideStorage().isEmpty()) return langOverrideStorage();
    if (cachedSettingLang().isEmpty()) cachedSettingLang() = langSetting();
    return cachedSettingLang() == QLatin1String("auto") ? detectSystemLang() : cachedSettingLang();
}
} // namespace detail

inline QString resolvedLang() {
    QMutexLocker lk(&detail::localeMutex());
    return detail::resolvedLangLocked();
}

inline bool localeAvailable(const QString &code) {
    const QString lang = code.trimmed().compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0
                             ? detectSystemLang() : normalizeLangCode(code);
    if (lang.isEmpty()) return false;
    if (lang == QLatin1String("en") || lang == QLatin1String("uk")) return true;
    QMutexLocker lk(&detail::localeMutex());
    return !detail::catalogFor(lang).isEmpty();
}

inline bool isUkrainian() {
    return resolvedLang() == QLatin1String("uk");
}

inline QString tr(const QString &uk, const QString &en) {
    QMutexLocker lk(&detail::localeMutex());
    const QString lang = detail::resolvedLangLocked();
    if (lang == QLatin1String("uk")) return uk.isEmpty() ? en : uk;
    if (lang == QLatin1String("en")) return en;
    return detail::catalogFor(lang).value(en).toString(en);
}

inline QString tr(const char *uk, const char *en) {
    return tr(QString::fromUtf8(uk), QString::fromUtf8(en));
}

inline QString themeSetting() {
    QSettings s("KDEPowerToys", "kde-powertoys");
    const auto v = s.value("ui/theme", "auto").toString().toLower();
    return (v == "dark" || v == "light") ? v : QStringLiteral("auto");
}

inline QPalette &baseSystemPalette() {
    static QPalette pal;
    static bool initialized = false;
    if (!initialized && qApp) {
        pal = qApp->palette();
        initialized = true;
    }
    return pal;
}

namespace detail {
inline double luminance(const QColor &color) {
    const auto linear = [](double c) {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

inline double contrast(double a, double b) {
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

inline QColor blend(const QColor &from, const QColor &to, double amount) {
    const auto mix = [amount](int a, int b) { return qRound(a + (b - a) * amount); };
    return QColor(mix(from.red(), to.red()), mix(from.green(), to.green()), mix(from.blue(), to.blue()));
}

// Keep the user's color when readable; otherwise shift it just far enough towards black or white.
inline QColor legible(const QColor &color, const QColor &background, double minimum = 4.5) {
    const double bg = luminance(background);
    if (contrast(luminance(color), bg) >= minimum) return color;
    QColor result = contrast(0, bg) > contrast(1, bg) ? Qt::black : Qt::white;
    const QColor target = result;
    double low = 0, high = 1;
    for (int i = 0; i < 8; ++i) {
        const double amount = (low + high) / 2;
        const QColor candidate = blend(color, target, amount);
        if (contrast(luminance(candidate), bg) >= minimum) {
            result = candidate;
            high = amount;
        } else {
            low = amount;
        }
    }
    return result;
}

inline void setSecondaryColors(QPalette &pal) {
    const auto subdued = [&pal](QPalette::ColorRole foreground, QPalette::ColorRole background,
                                double minimum) {
        const QColor bg = pal.color(background);
        return legible(blend(pal.color(foreground), bg, 0.5), bg, minimum);
    };
    pal.setColor(QPalette::PlaceholderText, subdued(QPalette::Text, QPalette::Base, 4.5));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, subdued(QPalette::WindowText, QPalette::Window, 3.0));
    pal.setColor(QPalette::Disabled, QPalette::Text, subdued(QPalette::Text, QPalette::Base, 3.0));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, subdued(QPalette::ButtonText, QPalette::Button, 3.0));
    const QColor selection = blend(pal.color(QPalette::Window), pal.color(QPalette::Highlight), 0.25);
    pal.setColor(QPalette::Disabled, QPalette::Highlight, selection);
    pal.setColor(QPalette::Disabled, QPalette::HighlightedText, legible(pal.color(QPalette::WindowText), selection));
}
} // namespace detail

inline QPalette breezeDarkPalette(const QPalette &sys) {
    QPalette p;
    const QColor accent = sys.color(QPalette::Highlight).isValid()
                              ? sys.color(QPalette::Highlight)
                              : QColor("#3daee9");
    const QColor accentText = detail::legible(sys.color(QPalette::HighlightedText), accent);
    p.setColor(QPalette::Window, QColor("#232629"));
    p.setColor(QPalette::WindowText, QColor("#eff0f1"));
    p.setColor(QPalette::Base, QColor("#1b1e20"));
    p.setColor(QPalette::AlternateBase, QColor("#2a2e32"));
    p.setColor(QPalette::ToolTipBase, QColor("#31363b"));
    p.setColor(QPalette::ToolTipText, QColor("#eff0f1"));
    p.setColor(QPalette::Text, QColor("#eff0f1"));
    p.setColor(QPalette::Button, QColor("#31363b"));
    p.setColor(QPalette::ButtonText, QColor("#eff0f1"));
    p.setColor(QPalette::BrightText, QColor("#ffffff"));
    p.setColor(QPalette::Light, QColor("#454c54"));
    p.setColor(QPalette::Midlight, QColor("#3a4047"));
    p.setColor(QPalette::Mid, QColor("#4d545b"));
    p.setColor(QPalette::Dark, QColor("#17191b"));
    p.setColor(QPalette::Shadow, QColor("#111315"));
    p.setColor(QPalette::Highlight, accent);
    p.setColor(QPalette::HighlightedText, accentText);
    p.setColor(QPalette::Link, detail::legible(accent, p.color(QPalette::Window)));
    p.setColor(QPalette::LinkVisited, detail::legible(sys.color(QPalette::LinkVisited), p.color(QPalette::Window)));

    detail::setSecondaryColors(p);
    return p;
}

inline QPalette breezeLightPalette(const QPalette &sys) {
    QPalette p;
    const QColor accent = sys.color(QPalette::Highlight).isValid()
                              ? sys.color(QPalette::Highlight)
                              : QColor("#3daee9");
    const QColor accentText = detail::legible(sys.color(QPalette::HighlightedText), accent);
    p.setColor(QPalette::Window, QColor("#eff0f1"));
    p.setColor(QPalette::WindowText, QColor("#232629"));
    p.setColor(QPalette::Base, QColor("#fcfcfc"));
    p.setColor(QPalette::AlternateBase, QColor("#f5f6f7"));
    p.setColor(QPalette::ToolTipBase, QColor("#fcfcfc"));
    p.setColor(QPalette::ToolTipText, QColor("#232629"));
    p.setColor(QPalette::Text, QColor("#232629"));
    p.setColor(QPalette::Button, QColor("#eff0f1"));
    p.setColor(QPalette::ButtonText, QColor("#232629"));
    p.setColor(QPalette::BrightText, QColor("#ffffff"));
    p.setColor(QPalette::Light, QColor("#ffffff"));
    p.setColor(QPalette::Midlight, QColor("#f7f8f9"));
    p.setColor(QPalette::Mid, QColor("#bdc3c7"));
    p.setColor(QPalette::Dark, QColor("#95a5a6"));
    p.setColor(QPalette::Shadow, QColor("#7f8c8d"));
    p.setColor(QPalette::Highlight, accent);
    p.setColor(QPalette::HighlightedText, accentText);
    p.setColor(QPalette::Link, detail::legible(accent, p.color(QPalette::Window)));
    p.setColor(QPalette::LinkVisited, detail::legible(sys.color(QPalette::LinkVisited), p.color(QPalette::Window)));

    detail::setSecondaryColors(p);
    return p;
}

inline QPalette paletteForTheme(const QString &mode) {
    const QPalette sys = qApp ? qApp->palette() : baseSystemPalette();
    if (mode == QLatin1String("dark")) return breezeDarkPalette(sys);
    if (mode == QLatin1String("light")) return breezeLightPalette(sys);
    return sys;
}

inline QPalette applyTheme(QApplication &app, const QString &mode = {}) {
    baseSystemPalette();
    const QString effective = mode.isEmpty() ? themeSetting() : mode;
    if (effective == QLatin1String("auto")) {
        // Restore live platform theme palette inheritance so Plasma Light/Dark switches apply immediately
        app.setPalette(QPalette());
        return app.palette();
    }
    const QPalette pal = paletteForTheme(effective);
    app.setPalette(pal);
    return pal;
}

inline bool isDark(const QPalette &pal) {
    return pal.color(QPalette::Window).lightness() < 128;
}

} // namespace pt
