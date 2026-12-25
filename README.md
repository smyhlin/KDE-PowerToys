<p align="center">
  <img src="powertoys.svg" width="84" height="84" alt="KDE PowerToys icon" />
</p>

<h1 align="center">KDE PowerToys</h1>

<p align="center">
  <strong>Everyday power-user utilities &amp; one-click system fixes for KDE Plasma 6 Wayland.</strong><br/>
  <em>100% pure C++20 / Qt6 / KDE Frameworks 6 — zero Python, instant startup, everything user-scoped in <code>~/.local</code>.</em>
</p>

<p align="center">
  <a href="https://github.com/smyhlin/KDE-PowerToys/releases/latest">
    <img alt="Latest Release" src="https://img.shields.io/github/v/release/smyhlin/KDE-PowerToys?color=2ecc71&label=Release" />
  </a>
  <a href="https://github.com/smyhlin/KDE-PowerToys/actions/workflows/ci.yml">
    <img alt="CI" src="https://img.shields.io/github/actions/workflow/status/smyhlin/KDE-PowerToys/ci.yml?label=CI" />
  </a>
  <img alt="KDE Plasma 6" src="https://img.shields.io/badge/KDE%20Plasma-6%20Wayland-1d99f3?logo=kde&logoColor=white" />
  <img alt="Pure C++20" src="https://img.shields.io/badge/100%25%20C%2B%2B20-Qt6%20%2F%20KF6-41cd52?logo=qt&logoColor=white" />
  <img alt="Zero Python" src="https://img.shields.io/badge/Zero%20Python-Native%20ELF-9b59b6" />
  <img alt="Languages" src="https://img.shields.io/badge/Languages-30%20Included-3daee9" />
  <a href="LICENSE">
    <img alt="License: MIT" src="https://img.shields.io/badge/License-MIT-f67400" />
  </a>
</p>

<p align="center">
  <a href="#quick-start">Quick Start</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#whats-included">What's Included</a> ·
  <a href="#shortcuts-cheat-sheet">Shortcuts</a> ·
  <a href="#plasma-6-patches--tweaks">Plasma 6 Patches (14)</a> ·
  <a href="#languages">Languages (30)</a> ·
  <a href="#uninstall">Uninstall</a>
</p>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/overview-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/overview-light.png" />
    <img alt="KDE PowerToys Overview" src="docs/screenshots/overview-dark.png" width="900" />
  </picture>
</p>

---

## What Can It Do in 30 Seconds?

- **Pure native speed (Zero Python)** — every single one of the 19 binaries and 2 Qt6 hooks is compiled **C++20 / Qt6 / KF6**, sharing unified Breeze **Light / Dark / Auto** theming and **30 languages** with live switching.
- **Wayland Color Picker & WCAG Contrast (`Meta+Shift+C`)** — native `org.kde.kwin.ColorPicker` eyedropper with 1-click copy for **HEX, RGB, HSL, OKLCH, QColor, CSS**, persistent history palette, and live **WCAG AA / AAA** contrast checks.
- **Layout Typo Switcher & Clean Paste (`Meta+Shift+K` / `Meta+Shift+U`)** — typed `"ghbdsn"` instead of `"привіт"`? One shortcut converts `QWERTY ↔ ЙЦУКЕН` and switches KWin's layout. Another strips HTML, zero-width Unicode junk, and tracking parameters (`?utm_*`, `fbclid`, `si`, `gclid`) from URLs.
- **Always-on-Top & Ghost Window Mode (`Meta+Alt+T` / `Meta+Alt+G`)** — pin any window above all others or toggle translucent Ghost mode (55% opacity) via KWin Scripting, plus a live 25–100% Opacity & All-Desktops Manager with **Restore All**.
- **PowerRename & File/GPU Locksmith (Dolphin Right-Click)** — live Before → After batch renamer (RegEx, UA → Latin KMU 2010 transliteration, URL slugs, `{w}x{h}` image dims, `{title}`/`{author}` EPUB tags, collision checks, 1-click Undo) and a pure `/proc` Locksmith showing who holds a file, folder, mount, or `/dev/nvidia*` GPU.
- **Copy text from anywhere (`Meta+Shift+T`)** — drag over any video, game, manga, or screenshot and OCR (`ukr+eng+rus`) lands straight in your clipboard.
- **Pin anything on top (`Meta+Shift+P` / `Meta+Shift+M`)** — freeze a screenshot or pin a **live PipeWire mirror** of any cropped window region.
- **Dropover-style Drag Shelf (`Meta+Shift+D`)** — shake the mouse horizontally while dragging a file to collect files across folders, rename copies, convert images, or pack to ZIP.
- **14 Reversible Plasma 6 Patches & Tweaks** — including the version-independent **Ark Universal Drag & Drop fix ([KDE #408233](https://bugs.kde.org/show_bug.cgi?id=408233))**, Native KDE File Picker everywhere, Electron/Chromium native Wayland & HiDPI, Baloo dev exclusions, Okular Ignore-DRM, Kate Scratchpad, and Dolphin MIME guard.
- **Quick Look, KRunner Full-Text Search & KWin Layouts** — `Space` previews EPUB/PDF/PSD/SVG/video/archives/code/Markdown/fonts/3D; `Alt+Space` searches inside EPUBs and notes; `Meta+Ctrl+1…4` snaps multi-window workspaces.

---

## Screenshots

| Dark Mode (Overview) | Light Mode (Overview) |
|---|---|
| ![Overview Dark](docs/screenshots/overview-dark.png) | ![Overview Light](docs/screenshots/overview-light.png) |

| Plasma 6 System Patches & Tweaks (14) | Ukrainian UI & Dolphin Context Menus |
|---|---|
| ![Patches Dark](docs/screenshots/patches-dark.png) | ![Ukrainian Context Menu](docs/screenshots/context-menu-uk.png) |

| Spatial Window Layout Studio (Multi-Desktop Canvas) | PowerRename Studio & File/GPU Locksmith |
|---|---|
| ![Layout Studio](docs/screenshots/layouts-studio-dark.png) | ![PowerRename Studio](docs/screenshots/rename-studio-dark.png) |

---

## Quick Start

### Option A — Download Prebuilt Release (Recommended · No Compiling)

Download the latest artifact from **[GitHub Releases](https://github.com/smyhlin/KDE-PowerToys/releases/latest)**:

**Arch Linux / EndeavourOS / CachyOS (native package — pulls dependencies automatically):**
```bash
sudo pacman -U kde-powertoys-*-x86_64.pkg.tar.zst
systemctl --user daemon-reload
systemctl --user enable --now powertoys-panel.service
pt-patches --apply-recommended   # optional: Ark Drag & Drop + recommended Plasma 6 tweaks
```

**Arch Linux or Fedora KDE (user-scoped `~/.local`, no `sudo`, no compiler):**
```bash
tar -xzf kde-powertoys-*-x86_64.tar.gz
cd kde-powertoys-*
./install-prebuilt.sh
```

> **Tip:** Pass `--no-patches` to `./install-prebuilt.sh` if you prefer to review and toggle Plasma 6 system tweaks manually from the **Patches & Tweaks** tab. Make sure `~/.local/bin` is in your `PATH`.

Click the **KDE PowerToys** icon in your Plasma system tray anytime to open the control center, toggle modules, customize shortcuts, or switch theme/language.

### Option B — Build from Source

<details>
<summary><strong>1. Install build &amp; runtime dependencies (Arch / Fedora — zero Python!)</strong></summary>

**Arch Linux / EndeavourOS / CachyOS:**
```bash
sudo pacman -S --needed \
  cmake ninja gcc rsync desktop-file-utils \
  qt6-base qt6-multimedia qt6-quick3d layer-shell-qt \
  kglobalaccel kdbusaddons kstatusnotifieritem kwindowsystem karchive kio syntax-highlighting \
  gstreamer gst-plugins-base gst-plugins-good \
  wl-clipboard spectacle tesseract tesseract-data-eng tesseract-data-ukr \
  ffmpeg libarchive qrencode poppler
```

**Fedora KDE:**
```bash
sudo dnf install \
  cmake ninja-build gcc-c++ rsync desktop-file-utils \
  qt6-qtbase-devel qt6-qtmultimedia-devel qt6-qtquick3d-devel layer-shell-qt-devel \
  kf6-kglobalaccel-devel kf6-kdbusaddons-devel kf6-kstatusnotifieritem-devel \
  kf6-kwindowsystem-devel kf6-karchive-devel kf6-kio-devel kf6-syntax-highlighting-devel \
  gstreamer1-plugins-base-devel wl-clipboard spectacle tesseract ffmpeg bsdtar qrencode poppler-utils
```

</details>

<details>
<summary><strong>2. Clone &amp; run <code>./install.sh</code></strong></summary>

```bash
git clone https://github.com/smyhlin/KDE-PowerToys.git
cd KDE-PowerToys
./install.sh
```

</details>

---

## What's Included

### Screen, Color & OCR
- **Screen Text (OCR)** — select any region via Spectacle, recognize text locally with Tesseract (`ukr+eng+rus`), copy directly to clipboard.
- **Pin Snapshot on Top** — float a screenshot or local image over all windows (`Ctrl+C` copy, `Esc` close).
- **Live Screen Crop** — real-time Wayland PipeWire crop overlay via the standard ScreenCast portal (drag to move, scroll wheel to resize, `×` to stop).
- **Color Picker & WCAG Contrast (`pt-color`)** — native `org.kde.kwin.ColorPicker` eyedropper with 1-click HEX, RGB, HSL, OKLCH, `QColor`, and CSS variable copy, persistent history palette, and live WCAG 2.1 AA/AAA contrast ratios.

### Desktop Utilities
- **Universal Drag Shelf (`pt-shelf`)** — floating `LayerShellQt` file pocket summoned by shortcut or horizontal mouse shake during a drag; thumbnail Grid/List view, prominent Drag All Out handle, rename copies, convert images, or pack into ZIP before dragging out.
- **Smart Clipboard Studio (`pt-paste`)** — universal clipboard studio tracking Files, Images (thumbnails), URLs, and Text (`wl-paste --watch`) with search, category filter chips, pinning, preview pane, drag-out history, image → PNG, Clean Paste, Layout Fix, shell-quoted paths, TSV/CSV → Markdown, ZIP clipboard, and Telegram uncompressed image handoff.
- **Smart Text & Layout Utility (`pt-typos`)** — 3-tab studio with a live auto-detecting Clipboard Smart Banner, `QWERTY ↔ ЙЦУКЕН / RU` Layout Fixer (`--fix`), Clean Paste & URL De-Tracker with removed-tracker badges (`--clean`), and Quick Text Transforms with live word/char/line counters.
- **Always-on-Top & Ghost Window Mode (`pt-ghost`)** — toggle Always-on-Top (`--pin`), translucent Ghost mode (`--ghost`), or manage opacity (25–100%), pins, and All Desktops across all open KWin windows with 1-click **Restore All**.
- **Quick Look Preview (`pt-look`)** — standalone fast viewer with `KSyntaxHighlighting`, `KZip` EPUB reader, PDF (`Qt6::PdfWidgets` or `pdftoppm` fallback), PSD/SVG/images, video, archives, Markdown, fonts, and 3D models (`←`/`→` browse folder, `Space`/`Esc` close).
- **Dolphin & Gwenview Hooks (`pt-dolphin`)** — safe opt-in launchers adding `Space` Quick Look (even mid-drag), `Ctrl+V` clipboard image → PNG, FFmpeg video hover scrubbing, and `Ctrl+Shift+O` OCR in Gwenview.
- **Content Search & KRunner (`pt-search`)** — local SQLite FTS5 full-text search across chosen folders (EPUB, HTML, FB2, Markdown, text) surfaced directly in KRunner (`Alt+Space`).

<details>
<summary><strong>Dolphin Smart Right-Click Menus (7 categories, toggleable per tool)</strong></summary>

Right-click files in Dolphin to access any enabled menu (originals are never overwritten):

- **PowerRename (`pt-rename`):** Live Before → After diff table, RegEx, case transforms, UA → Latin (KMU 2010) transliteration, URL slugs, numbering tokens, `{date}`, `{w}x{h}` image sizes, `{title}`/`{author}` EPUB metadata, collision protection, and 1-click Undo.
- **File & GPU Locksmith (`pt-locksmith`):** Pure `/proc` scanner listing processes holding open FDs, CWD, memory maps, or `/dev/nvidia*` / `/dev/dri/renderD*` GPU handles, with Copy PID, SIGTERM, and SIGKILL actions.
- **Images (`pt-images`):** Convert to PNG / WebP / AVIF, native background cut, RealESRGAN / 2× Smooth upscaling, OCR, EXIF stripping, target-size binary-search WebP compression.
- **Video (`pt-video`):** NVIDIA NVENC transcoding (`h264_nvenc` / `hevc_nvenc` / `av1_nvenc`), lossless audio & subtitle extraction, GIF creation, 50 MB two-pass compression, 4×4 contact sheets.
- **EPUB Books (`pt-books`):** Extract or replace cover, edit metadata, validate ZIP/OPF/XML/spine, Ukrainian text audit, local `epub-translator` Konsole handoff.
- **Nested Archives (`pt-archive`):** Edit files inside nested ZIP/TAR/EPUB archives with Kate or Ark, automatic safe repacking, `.bak` backups, and symlink/traversal protection.
- **Any File (`pt-files`):** Send via Telegram (with confirmation), copy SHA-256, share over ephemeral `QTcpServer` HTTP + QR code, threaded duplicate finder.

</details>

---

## Shortcuts Cheat-Sheet

Every shortcut can be customized or cleared directly in the PowerToys panel:

| Action | Default Shortcut |
|---|---|
| Screen Text (OCR) | `Meta+Shift+T` |
| Pin Snapshot on Top | `Meta+Shift+P` |
| Live Screen Crop | `Meta+Shift+M` |
| Color Picker & WCAG Contrast | `Meta+Shift+C` |
| Universal Drag Shelf | `Meta+Shift+D` *(or shake mouse while dragging)* |
| Smart Clipboard | `Meta+Shift+V` |
| Telegram Image as Document | `Meta+Shift+G` |
| Layout Typo Switcher (`QWERTY ↔ ЙЦУКЕН`) | `Meta+Shift+K` |
| Clean Paste & Strip URL Trackers | `Meta+Shift+U` |
| Always-on-Top Window Pin | `Meta+Alt+T` |
| Ghost Window Mode (55% Opacity + Pin) | `Meta+Alt+G` |
| Quick Look Preview | `Meta+Shift+O` *(or `Space` in Dolphin PowerToys)* |
| Content Search & KRunner | `Meta+Shift+F` *(or `Alt+Space` in KRunner)* |
| Window Layout Manager | `Meta+Shift+L` |
| Spatial Presets 1–4 (Everyday / Translation / Dev / Monitoring) | `Meta+Ctrl+1` … `Meta+Ctrl+4` |

---

## Plasma 6 Patches & Tweaks

Open the **Patches & Tweaks** tab (or click **Apply Recommended**) to fix common fresh-install KDE Plasma 6 rough edges — all **14 tweaks** are user-scoped and reversible with one switch:

| Patch / Tweak | What It Fixes | Recommended |
|---|---|:-:|
| **Ark Universal Drag & Drop ([KDE #408233](https://bugs.kde.org/show_bug.cgi?id=408233))** | Version-independent Qt6 hook (`libpt-ark-dnd.so`) adding `text/uri-list` via Ark's public D-Bus `DndExtract` API — works in browsers, Telegram, Kate, and survives `ark` updates. | ★ |
| **Klipper Image Persistence & 100 Items** | Saves copied images in clipboard history (`SaveImages=true`), prevents clearing on app exit, and raises history from 20 → 100. | ★ |
| **Spectacle Instant Copy & Auto-Save** | Automatically copies screenshots to clipboard and saves silently without extra dialogs. | ★ |
| **Dolphin Power-User Defaults** | Opens external folders in new tabs, remembers tabs, and displays the full path in the bar and titlebar. | ★ |
| **KWin Block Focus Stealing (Always On)** | Raises `FocusStealingPreventionLevel=2` (Off resets to `0`). Note: KWin Wayland cannot detect text inputs, so popups may open behind even when not typing. | Optional |
| **KWin Centered Window Placement** | Opens new windows neatly centered (`Placement=Centered`) with live reload. | ★ |
| **Native KDE File Picker Everywhere** | Sets `GTK_USE_PORTAL=1` in `~/.config/environment.d/` so GTK/Firefox/Electron apps use Plasma's native file dialog. | ★ |
| **Electron / Chromium Native Wayland & HiDPI** | Adds `--ozone-platform-hint=auto` + Wayland IME flags so Electron & Chromium apps render crisp on fractional scaling without XWayland blur. | ★ |
| **Tame Baloo Dev Exclusions** | Excludes `node_modules`, `.git`, `target`, `build`, `.venv`, `__pycache__`, and AI model folders from Baloo indexing. | ★ |
| **Okular Ignore-DRM & Tabs** | Opens PDFs in tabs (`ShellOpenFileInTabs=true`) and allows copying from copy-restricted PDFs (`ObeyDRM=false`). | ★ |
| **Kate Unsaved Scratchpad Mode** | Keeps unsaved buffers across restarts like Notepad++ / VS Code (`StashUnsavedFiles=true`). | ★ |
| **MIME Guard (`inode/directory`)** | Pins Dolphin as the default folder handler so VS Code / browsers never hijack directory opens. | ★ |
| **Snappier Plasma Animations (2×)** | Sets `AnimationDurationFactor=0.5` with live `--notify` + `KGlobalSettings.notifyChange`. | Optional |
| **Disable Wayland Middle-Click Paste** | Neutralizes primary-selection middle-click paste immediately (no logout required) across Wayland, XWayland, GTK 3/4, and Klipper. | Optional |

---

<details>
<summary><strong>Developing &amp; Local Autodeploy</strong></summary>

After making any code change, rebuild and hot-deploy to your live Plasma session in one command:

```bash
cmake --build --preset desktop
```

This compiles changed C++20 targets, validates all ELF binaries and `.desktop` entries in a staging directory, syncs changes atomically into `~/.local`, refreshes systemd / D-Bus / icon / KBuildSycoca6 caches, and restarts `powertoys-panel.service` only when files changed. See [CONTRIBUTING.md](CONTRIBUTING.md) for the module contract.

</details>

<details>
<summary><strong id="uninstall">Uninstall</strong></summary>

```bash
~/.local/bin/pt-patches --reset-all
systemctl --user disable --now powertoys-panel.service
rm -f ~/.local/bin/kde-powertoys ~/.local/bin/pt-* \
      ~/.local/share/systemd/user/powertoys-panel.service \
      ~/.local/share/applications/local.kde-powertoys.desktop \
      ~/.local/share/applications/pt-dolphin-enhanced.desktop \
      ~/.local/share/applications/pt-gwenview-enhanced.desktop \
      ~/.local/share/icons/hicolor/scalable/apps/powertoys.svg \
      ~/.local/share/dbus-1/services/org.kde.runners.ptsearch.service \
      ~/.local/share/krunner/dbusplugins/plasma-runner-ptsearch.desktop \
      ~/.local/share/kio/servicemenus/pt-*.desktop*
rm -rf ~/.local/lib/pt-dolphin ~/.local/lib/pt-patches ~/.local/share/kde-powertoys
systemctl --user daemon-reload && kbuildsycoca6
```

</details>

---

## Languages

KDE PowerToys includes **30 languages** for the interface, system tray, all 27 modules, and all 14 Plasma 6 patches. On first launch, it uses your system display language if available, otherwise English. Change it anytime from the **Lang** selector in the sidebar — no restart required.

| | | | | |
|---|---|---|---|---|
| 🇺🇸 English | 🇺🇦 Українська | 🇧🇾 Беларуская | 🇵🇱 Polski | 🇨🇿 Čeština |
| 🇩🇪 Deutsch | 🇳🇱 Nederlands | 🇫🇷 Français | 🇪🇸 Español | 🇵🇹 Português |
| 🇮🇹 Italiano | 🇷🇴 Română | 🇱🇹 Lietuvių | 🇱🇻 Latviešu | 🇪🇪 Eesti |
| 🇫🇮 Suomi | 🇳🇴 Norsk (bokmål) | 🇸🇪 Svenska | 🇩🇰 Dansk | 🇹🇷 Türkçe |
| 🇦🇿 Azərbaycanca | 🇬🇪 ქართული | 🇦🇲 Հայերեն | 🇰🇿 Қазақша | 🇨🇳 简体中文 |
| 🇹🇼 繁體中文 | 🇯🇵 日本語 | 🇰🇷 한국어 | 🇻🇳 Tiếng Việt | 🇮🇩 Bahasa Indonesia |

---

## License

Released under the [MIT License](LICENSE).
