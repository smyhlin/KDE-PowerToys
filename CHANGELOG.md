# Changelog

## [0.2.1] - 2026-12-25

### Added
- **30-Language Localization (`locales/*.json`):** Added full JSON locale architecture in `theme_i18n.h` with automatic system locale detection and live switching without restart across the panel, system tray, and `pt-patches`. Includes English, Українська, Беларуская, Polski, Čeština, Deutsch, Nederlands, Français, Español, Português, Italiano, Română, Lietuvių, Latviešu, Eesti, Suomi, Norsk (bokmål), Svenska, Dansk, Türkçe, Azərbaycanca, ქართული, Հայերեն, Қазақша, 简体中文, 繁體中文, 日本語, 한국어, Tiếng Việt, and Bahasa Indonesia.
- Updated `README.md` with the 30-language matrix and refreshed screenshots.

## [0.2.0] - 2026-12-25

### Changed
- **100% Pure C++20 / Qt6 / KDE Frameworks 6 — Zero Python:** Ported all 9 former Python modules (`pt-patches`, `pt-layouts`, `pt-video`, `pt-files`, `pt-images`, `pt-archive`, `pt-books`, `pt-search`, `pt-look`) to native C++20 ELF binaries sharing unified Breeze Light/Dark/Auto theming and live English/Ukrainian localization (`theme_i18n.h`). Added `.gitattributes` to mark C++ headers accurately and removed all Python dependencies from `PKGBUILD`, `install.sh`, `deploy.sh`, and CI workflows.
- Wired `theme_i18n.h` localization & Breeze theming into `pt-live` so every UI module across the entire suite shares consistent appearance and language.

### Added
- **Wayland Color Picker & WCAG Contrast (`pt-color`, `Meta+Shift+C`):** Native `org.kde.kwin.ColorPicker` D-Bus eyedropper with 1-click HEX/RGB/HSL/OKLCH/`QColor`/CSS copy, persistent palette history, and WCAG 2.1 AA/AAA contrast ratios.
- **Layout Typo Switcher & Clean Paste (`pt-typos`, `Meta+Shift+K` / `Meta+Shift+U`):** Instant `QWERTY ↔ ЙЦУКЕН` layout conversion + KWin layout switch, tracking-URL (`?utm_*`, `fbclid`, `si`, `gclid`) & zero-width Unicode cleaner, and side-by-side interactive GUI.
- **Always-on-Top & Ghost Window Mode (`pt-ghost`, `Meta+Alt+T` / `Meta+Alt+G`):** Native KWin Scripting window pinning, translucent Ghost mode (55% opacity), and a live 25–100% Opacity & All-Desktops Manager with 1-click Restore All.
- **PowerRename (`pt-rename` + Dolphin right-click):** Live Before → After batch renamer with RegEx, case transforms, Ukrainian KMU 2010 transliteration, URL slugs, `{date}`/`{w}x{h}`/`{title}`/`{author}` tokens, collision detection, and 1-click Undo.
- **File & GPU Locksmith (`pt-locksmith` + Dolphin right-click):** Pure `/proc` scanner showing processes locking files, directories, mount points, or `/dev/nvidia*` / `/dev/dri/renderD*` GPUs with Copy PID, SIGTERM, and SIGKILL controls.
- **Patches Pack v2 (`pt-patches` — 14 total reversible Plasma 6 tweaks):** Added *Native KDE File Picker Everywhere*, *Electron/Chromium Native Wayland & HiDPI*, *Tame Baloo Dev Exclusions*, *Okular Ignore-DRM & Tabs*, *Kate Unsaved Scratchpad Mode*, and *Dolphin `inode/directory` MIME Guard*.

## [0.1.0] - 2026-12-25

### Added
- Native Qt6 / KDE Frameworks 6 control center (`kde-powertoys`) with Breeze Light / Dark / Auto themes, live English / Ukrainian localization, responsive layout, search, overview dashboard, and custom KDE Breeze SVG icon (`powertoys.svg`).
- Native `KStatusNotifierItem` tray integration with Wayland `xdg_activation_v1` token forwarding via `KWindowSystem`.
- **Screen & OCR:** Screen OCR (`tesseract`), static pinned snapshots, and PipeWire/Portal live screen crops (`pt-live`).
- **Desktop:** Universal Drag Shelf (`pt-shelf` + KWin shake gesture), Smart Clipboard (`pt-paste` + Telegram document mode), Quick Look viewer (`pt-look`), Dolphin & Gwenview opt-in hooks (`pt-dolphin` + `libpt-dolphin-hooks.so`), KRunner full-text content search (`pt-search`).
- **Dolphin Smart Right-Click:** Images (`pt-images`), Video (`pt-video`), EPUB Books (`pt-books`), Nested Archives (`pt-archive`), Universal File Actions (`pt-files`).
- **Spatial Window Layouts:** KWin layout manager and 4 workspace presets (`pt-layouts`).
- **Plasma 6 System Patches & Tweaks (`pt-patches`):** Version-independent Ark Universal Drag & Drop (`libpt-ark-dnd.so`), Klipper image persistence & 100-item history, Spectacle instant copy/auto-save, Dolphin power defaults, KWin focus protection, centered window placement, 2× animation speed, and Wayland middle-click paste toggle.
- Local autodeploy (`deploy.sh`, `CMakePresets.json`, `powertoys-panel.service`) and first-time bootstrap installer (`install.sh`).
