#pragma once

#include <QApplication>
#include <QLocale>
#include <QPalette>
#include <QSettings>
#include <QString>

namespace pt {

inline QString langSetting() {
    QSettings s("KDEPowerToys", "kde-powertoys");
    const auto v = s.value("ui/lang", "auto").toString().toLower();
    return (v == "en" || v == "uk") ? v : QStringLiteral("auto");
}

inline QString resolvedLang() {
    const auto v = langSetting();
    if (v == "en" || v == "uk") return v;
    return QLocale::system().language() == QLocale::Ukrainian
               ? QStringLiteral("uk")
               : QStringLiteral("en");
}

inline bool isUkrainian() {
    return resolvedLang() == QLatin1String("uk");
}

inline QString tr(const char *uk, const char *en) {
    return isUkrainian() ? QString::fromUtf8(uk) : QString::fromUtf8(en);
}

inline QString tr(const QString &uk, const QString &en) {
    return isUkrainian() ? uk : en;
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
    const auto &sys = baseSystemPalette();
    if (mode == QLatin1String("dark")) return breezeDarkPalette(sys);
    if (mode == QLatin1String("light")) return breezeLightPalette(sys);
    return sys;
}

inline QPalette applyTheme(QApplication &app, const QString &mode = {}) {
    baseSystemPalette(); // ensure captured before first override
    const QString effective = mode.isEmpty() ? themeSetting() : mode;
    const QPalette pal = paletteForTheme(effective);
    app.setPalette(pal);
    return pal;
}

inline bool isDark(const QPalette &pal) {
    return pal.color(QPalette::Window).lightness() < 128;
}

} // namespace pt
