# Changelog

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
