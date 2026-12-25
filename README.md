<p align="center">
  <img src="powertoys.svg" width="84" height="84" alt="KDE PowerToys icon" />
</p>

<h1 align="center">KDE PowerToys</h1>

<p align="center">
  <strong>Everyday power-user utilities &amp; one-click system fixes for KDE Plasma 6 Wayland.</strong><br/>
  <em>Everything runs locally in <code>~/.local</code> — no root required, no system files modified.</em>
</p>

<p align="center">
  <a href="https://github.com/smyhlin/KDE-PowerToys/releases/latest">
    <img alt="Latest Release" src="https://img.shields.io/github/v/release/smyhlin/KDE-PowerToys?color=2ecc71&label=Release" />
  </a>
  <a href="https://github.com/smyhlin/KDE-PowerToys/actions/workflows/ci.yml">
    <img alt="CI" src="https://github.com/smyhlin/KDE-PowerToys/actions/workflows/ci.yml/badge.svg" />
  </a>
  <img alt="KDE Plasma 6" src="https://img.shields.io/badge/KDE%20Plasma-6%20Wayland-1d99f3?logo=kde&logoColor=white" />
  <img alt="C++20 & Qt6" src="https://img.shields.io/badge/C%2B%2B20-Qt6%20%2F%20KF6-41cd52?logo=qt&logoColor=white" />
  <img alt="Languages" src="https://img.shields.io/badge/UI-English%20%7C%20%D0%A3%D0%BA%D1%80%D0%B0%D1%97%D0%BD%D1%81%D1%8C%D0%BA%D0%B0-3daee9" />
  <a href="LICENSE">
    <img alt="License: MIT" src="https://img.shields.io/badge/License-MIT-f67400" />
  </a>
</p>

<p align="center">
  <a href="#quick-start">Quick Start</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#whats-included">What's Included</a> ·
  <a href="#shortcuts-cheat-sheet">Shortcuts</a> ·
  <a href="#plasma-6-patches--tweaks">Plasma 6 Patches</a> ·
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

- **Copy text from anywhere** — press `Meta+Shift+T`, drag a box over a video, game, manga, or screenshot, and the text is already in your clipboard.
- **Pin anything on top** — freeze a screenshot (`Meta+Shift+P`) or pin a **live PipeWire mirror** of part of another window (`Meta+Shift+M`) so you can watch a progress bar or GPU monitor without keeping a huge terminal open.
- **Dropover-style Drag Shelf** — start dragging a file and shake the mouse horizontally (or press `Meta+Shift+D`) to collect files across folders, rename copies, convert images, or zip them, then drag everything out together.
- **Drag files out of KDE Ark into any app** — built-in **version-independent fix for KDE Bug #408233**, so dragging from archives straight into Chrome, Firefox, Telegram, or Kate just works (and survives `ark` updates).
- **Instant Quick Look & Dolphin superpowers** — press `Space` to preview EPUB, PDF, PSD, SVG, video, archives, code, Markdown, fonts, and 3D models; hover video thumbnails to scrub frames; press `Ctrl+V` in Dolphin to save clipboard images straight to PNG.
- **Smart Clipboard & Telegram without compression** — draggable history of copied files, shell-quoted paths, TSV/CSV → Markdown tables, files → ZIP, and one shortcut (`Meta+Shift+G`) to paste a clipboard image into Telegram as an uncompressed file.
- **Full-text search in KRunner (`Alt+Space`)** — search inside EPUB books, Markdown, HTML, FB2, and notes across folders you pick.
- **One-click KWin workspace layouts** — snap apps into named multi-window layouts (`Meta+Ctrl+1…4`) with automatic app launching and monitor scaling.
- **Native KDE UX** — Breeze **Light / Dark / Auto** themes (respecting your Plasma accent color), live **English / Українська** switching, responsive layout, and native Plasma tray integration.

---

## Screenshots

| Dark Mode (Overview) | Light Mode (Overview) |
|---|---|
| ![Overview Dark](docs/screenshots/overview-dark.png) | ![Overview Light](docs/screenshots/overview-light.png) |

| Plasma 6 System Patches & Tweaks | Ukrainian UI & Dolphin Context Menus |
|---|---|
| ![Patches Dark](docs/screenshots/patches-dark.png) | ![Ukrainian Context Menu](docs/screenshots/context-menu-uk.png) |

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
<summary><strong>1. Install build &amp; runtime dependencies (Arch / Fedora)</strong></summary>

**Arch Linux / EndeavourOS / CachyOS:**
```bash
sudo pacman -S --needed \
  cmake ninja gcc rsync desktop-file-utils \
  qt6-base qt6-multimedia qt6-quick3d layer-shell-qt \
  kglobalaccel kdbusaddons kstatusnotifieritem kwindowsystem karchive kio \
  gstreamer gst-plugins-base gst-plugins-good \
  wl-clipboard spectacle tesseract tesseract-data-eng tesseract-data-ukr \
  ffmpeg libarchive qrencode \
  python-pyqt6 pyside6 python-pillow python-lxml python-pygments
```

**Fedora KDE:**
```bash
sudo dnf install \
  cmake ninja-build gcc-c++ rsync desktop-file-utils \
  qt6-qtbase-devel qt6-qtmultimedia-devel qt6-qtquick3d-devel layer-shell-qt-devel \
  kf6-kglobalaccel-devel kf6-kdbusaddons-devel kf6-kstatusnotifieritem-devel \
  kf6-kwindowsystem-devel kf6-karchive-devel kf6-kio-devel \
  gstreamer1-plugins-base-devel wl-clipboard spectacle tesseract ffmpeg bsdtar qrencode \
  python3-pyqt6 python3-pyside6 python3-pillow python3-lxml python3-pygments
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

### Screen & OCR
- **Screen Text (OCR)** — select any region via Spectacle, recognize text locally with Tesseract (`ukr+eng+rus`), copy directly to clipboard.
- **Pin Snapshot on Top** — float a screenshot or local image over all windows (`Ctrl+C` copy, `Esc` close).
- **Live Screen Crop** — real-time Wayland PipeWire crop overlay via the standard ScreenCast portal (drag to move, scroll wheel to resize, `×` to stop).

### Desktop Utilities
- **Universal Drag Shelf** — floating `LayerShellQt` file pocket summoned by shortcut or horizontal mouse shake during a drag; rename copies, convert images, or pack into ZIP before dragging out.
- **Smart Clipboard** — monitors copied files (`wl-paste --watch`), supports drag-out history, image → PNG file, shell-escaped paths, TSV/CSV → Markdown, and multi-file → ZIP clipboard.
- **Telegram Image as Document** — puts an uncompressed local file URL on your clipboard and focuses Telegram (no auto-sending; you press `Ctrl+V`).
- **Quick Look Preview** — standalone fast viewer for EPUB, PDF, PSD, SVG, video, archives, code, Markdown, fonts, and 3D models (`←`/`→` browse folder, `Space`/`Esc` close).
- **Dolphin & Gwenview Hooks** — safe opt-in launchers (**Dolphin (PowerToys)** & **Gwenview (PowerToys)**) adding `Space` Quick Look (even mid-drag), `Ctrl+V` clipboard image → PNG, FFmpeg video hover scrubbing, and `Ctrl+Shift+O` OCR in Gwenview.
- **Content Search & KRunner** — local full-text search across chosen folders (EPUB, HTML, FB2, Markdown, text) surfaced directly in KRunner (`Alt+Space`).

<details>
<summary><strong>Dolphin Smart Right-Click Menus (toggleable per category)</strong></summary>

Right-click files in Dolphin to access any enabled submenu (originals are never overwritten):

- **Images:** Convert to PNG / WebP / AVIF, GrabCut background removal, local AI upscaling (Spandrel / RealESRGAN via optional `PT_AI_DIR`), OCR, EXIF stripping, target-size WebP compression.
- **Video:** NVIDIA NVENC transcoding (`h264_nvenc` / `hevc_nvenc` / `av1_nvenc`), lossless audio & subtitle extraction, GIF creation, 50 MB two-pass compression, 4×4 contact sheets.
- **EPUB Books:** Extract or replace cover, edit metadata, validate ZIP/OPF/XML/spine, Ukrainian text audit, local OpenAI-compatible `epub-translator` handoff.
- **Nested Archives:** Edit files inside nested ZIP/TAR/EPUB archives with Kate or Ark, automatic safe repacking, backups, and symlink/traversal protection.
- **Any File:** Send via Telegram (with confirmation), copy SHA-256, share over ephemeral local HTTP + QR code, find duplicates.

</details>

---

## Shortcuts Cheat-Sheet

Every shortcut can be customized or cleared directly in the PowerToys panel:

| Action | Default Shortcut |
|---|---|
| Screen Text (OCR) | `Meta+Shift+T` |
| Pin Snapshot on Top | `Meta+Shift+P` |
| Live Screen Crop | `Meta+Shift+M` |
| Universal Drag Shelf | `Meta+Shift+D` *(or shake mouse while dragging)* |
| Smart Clipboard | `Meta+Shift+V` |
| Telegram Image as Document | `Meta+Shift+G` |
| Quick Look Preview | `Meta+Shift+O` *(or `Space` in Dolphin PowerToys)* |
| Content Search & KRunner | `Meta+Shift+F` *(or `Alt+Space` in KRunner)* |
| Window Layout Manager | `Meta+Shift+L` |
| Spatial Presets 1–4 (Everyday / Translation / Dev / Monitoring) | `Meta+Ctrl+1` … `Meta+Ctrl+4` |

---

## Plasma 6 Patches & Tweaks

Open the **Patches & Tweaks** tab (or click **Apply Recommended**) to fix common fresh-install KDE Plasma 6 rough edges — every item is user-scoped and reversible with one switch:

| Patch / Tweak | What It Fixes | Recommended |
|---|---|:-:|
| **Ark Universal Drag & Drop (KDE #408233)** | Version-independent Qt6 hook (`libpt-ark-dnd.so`) adding `text/uri-list` via Ark's public D-Bus `DndExtract` API — works in browsers, Telegram, Kate, and survives `ark` updates. | ★ |
| **Klipper Image Persistence & 100 Items** | Saves copied images in clipboard history (`SaveImages=true`), prevents clearing on app exit, and raises history from 20 → 100. | ★ |
| **Spectacle Instant Copy & Auto-Save** | Automatically copies screenshots to clipboard and saves silently without extra dialogs. | ★ |
| **Dolphin Power-User Defaults** | Opens external folders in new tabs, remembers tabs, and displays the full path in the bar and titlebar. | ★ |
| **KWin Focus Stealing Prevention** | Raises `FocusStealingPreventionLevel=2` and reloads KWin live so background windows don't hijack typing. | ★ |
| **KWin Centered Window Placement** | Opens new windows neatly centered (`Placement=Centered`) with live reload. | ★ |
| **Snappier Plasma Animations (2×)** | Sets `AnimationDurationFactor=0.5` with live `--notify` + `KGlobalSettings.notifyChange`. | Optional |
| **Disable Wayland Middle-Click Paste** | Turns off accidental middle-click primary-selection paste (`EnablePrimarySelection=false`). | Optional |

---

<details>
<summary><strong>Developing & Local Autodeploy</strong></summary>

After making any code change, rebuild and hot-deploy to your live Plasma session in one command:

```bash
cmake --build --preset desktop
```

This compiles changed targets, validates all binaries, Python scripts, and `.desktop` entries in a staging directory, syncs changes atomically into `~/.local`, refreshes systemd / D-Bus / icon / KBuildSycoca6 caches, and restarts `powertoys-panel.service` only when files changed. See [CONTRIBUTING.md](CONTRIBUTING.md) for the module contract.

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

## License

Released under the [MIT License](LICENSE).
