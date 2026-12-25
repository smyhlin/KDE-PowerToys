#pragma once

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMutex>
#include <QMutexLocker>
#include <QPalette>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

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
    if (low == "zh_tw" || low == "zh_hk" || low == "zh_mo" || low == "zh_hant") return QStringLiteral("zh_TW");
    if (low == "zh_cn" || low == "zh_sg" || low == "zh_hans" || low == "zh") return QStringLiteral("zh_CN");
    if (low == "no" || low == "nn") return QStringLiteral("nb");
    if (isSupportedLang(low)) return low;
    const QString base = low.section('_', 0, 0);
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
inline QString &cachedLangCode() {
    static QString code;
    return code;
}
inline QHash<QString, QString> &catalogStorage() {
    static QHash<QString, QString> map;
    return map;
}

inline QString findLocaleFile(const QString &lang) {
    const QString rel = QStringLiteral("kde-powertoys/locales/%1.json").arg(lang);
    QStringList candidates;
    if (QCoreApplication::instance()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        candidates << (appDir + QStringLiteral("/../share/") + rel)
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
        if (QFile::exists(c)) return c;
    }
    return {};
}

inline const QHash<QString, QString> &catalogFor(const QString &lang) {
    if (cachedLangCode() == lang) return catalogStorage();
    cachedLangCode() = lang;
    catalogStorage().clear();
    if (lang == QLatin1String("en") || lang == QLatin1String("uk")) return catalogStorage();

    const QString path = findLocaleFile(lang);
    if (path.isEmpty()) return catalogStorage();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return catalogStorage();
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return catalogStorage();
    const auto obj = doc.object();
    catalogStorage().reserve(obj.size());
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.value().isString()) {
            catalogStorage().insert(it.key(), it.value().toString());
        }
    }
    return catalogStorage();
}
} // namespace detail

inline void setLangOverride(const QString &code) {
    QMutexLocker lk(&detail::localeMutex());
    detail::langOverrideStorage() = normalizeLangCode(code);
    detail::cachedLangCode().clear();
    detail::cachedSettingLang().clear();
}

inline void reloadLocale() {
    QMutexLocker lk(&detail::localeMutex());
    detail::cachedLangCode().clear();
    detail::cachedSettingLang().clear();
}

inline QString langSetting() {
    QSettings s("KDEPowerToys", "kde-powertoys");
    const QString raw = s.value("ui/lang", "auto").toString();
    const QString norm = normalizeLangCode(raw);
    return norm.isEmpty() ? QStringLiteral("auto") : norm;
}

inline QString resolvedLang() {
    QMutexLocker lk(&detail::localeMutex());
    if (!detail::langOverrideStorage().isEmpty()) return detail::langOverrideStorage();
    if (detail::cachedSettingLang().isEmpty()) {
        detail::cachedSettingLang() = langSetting();
    }
    if (detail::cachedSettingLang() != QLatin1String("auto")) return detail::cachedSettingLang();
    return detectSystemLang();
}

inline bool isUkrainian() {
    return resolvedLang() == QLatin1String("uk");
}

inline QString tr(const QString &uk, const QString &en) {
    QMutexLocker lk(&detail::localeMutex());
    QString lang;
    if (!detail::langOverrideStorage().isEmpty()) {
        lang = detail::langOverrideStorage();
    } else {
        if (detail::cachedSettingLang().isEmpty()) detail::cachedSettingLang() = langSetting();
        lang = detail::cachedSettingLang() == QLatin1String("auto") ? detectSystemLang() : detail::cachedSettingLang();
    }
    if (lang == QLatin1String("uk")) return uk;
    if (lang == QLatin1String("en")) return en;
    const auto &cat = detail::catalogFor(lang);
    auto it = cat.constFind(en);
    return (it != cat.cend() && !it.value().isEmpty()) ? it.value() : en;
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

inline QPalette breezeDarkPalette(const QPalette &sys) {
    QPalette p;
    const QColor accent = sys.color(QPalette::Highlight).isValid()
                              ? sys.color(QPalette::Highlight)
                              : QColor("#3daee9");
    const QColor accentText = accent.lightness() > 165 ? QColor("#232629") : QColor("#fcfcfc");
    p.setColor(QPalette::Window, QColor("#232629"));
    p.setColor(QPalette::WindowText, QColor("#eff0f1"));
    p.setColor(QPalette::Base, QColor("#1b1e20"));
    p.setColor(QPalette::AlternateBase, QColor("#2a2e32"));
    p.setColor(QPalette::ToolTipBase, QColor("#31363b"));
    p.setColor(QPalette::ToolTipText, QColor("#eff0f1"));
    p.setColor(QPalette::PlaceholderText, QColor("#8f99a3"));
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
    p.setColor(QPalette::Link, QColor("#3daee9"));
    p.setColor(QPalette::LinkVisited, QColor("#9b59b6"));

    const QColor disText("#767e85");
    p.setColor(QPalette::Disabled, QPalette::WindowText, disText);
    p.setColor(QPalette::Disabled, QPalette::Text, disText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor("#3b4045"));
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, disText);
    return p;
}

inline QPalette breezeLightPalette(const QPalette &sys) {
    QPalette p;
    const QColor accent = sys.color(QPalette::Highlight).isValid()
                              ? sys.color(QPalette::Highlight)
                              : QColor("#3daee9");
    const QColor accentText = accent.lightness() > 165 ? QColor("#232629") : QColor("#fcfcfc");
    p.setColor(QPalette::Window, QColor("#eff0f1"));
    p.setColor(QPalette::WindowText, QColor("#232629"));
    p.setColor(QPalette::Base, QColor("#fcfcfc"));
    p.setColor(QPalette::AlternateBase, QColor("#f5f6f7"));
    p.setColor(QPalette::ToolTipBase, QColor("#fcfcfc"));
    p.setColor(QPalette::ToolTipText, QColor("#232629"));
    p.setColor(QPalette::PlaceholderText, QColor("#6c757d"));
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
    p.setColor(QPalette::Link, QColor("#1d99f3"));
    p.setColor(QPalette::LinkVisited, QColor("#8e44ad"));

    const QColor disText("#95a0a8");
    p.setColor(QPalette::Disabled, QPalette::WindowText, disText);
    p.setColor(QPalette::Disabled, QPalette::Text, disText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor("#c5cbd0"));
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, disText);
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
