<p align="center">
  <img src="powertoys.svg" width="84" height="84" alt="KDE PowerToys icon" />
</p>

<h1 align="center">KDE PowerToys</h1>

<p align="center">
  <strong>A native Qt6 / KDE Frameworks 6 utility suite &amp; Plasma 6 system-tweaks hub for Wayland.</strong><br/>
  <em>Набір нативних утиліт та системних патчів для KDE Plasma 6 Wayland (EN / UA · Light / Dark / Auto).</em>
</p>

<p align="center">
  <img alt="KDE Plasma 6" src="https://img.shields.io/badge/KDE%20Plasma-6%20Wayland-1d99f3?logo=kde&logoColor=white" />
  <img alt="C++20 & Qt6" src="https://img.shields.io/badge/C%2B%2B20-Qt6%20%2F%20KF6-41cd52?logo=qt&logoColor=white" />
  <img alt="Languages" src="https://img.shields.io/badge/UI-English%20%7C%20%D0%A3%D0%BA%D1%80%D0%B0%D1%97%D0%BD%D1%81%D1%8C%D0%BA%D0%B0-3daee9" />
  <img alt="License" src="https://img.shields.io/badge/License-MIT-f67400" />
</p>

---

## Why KDE PowerToys?

KDE Plasma 6 already ships powerful building blocks (KWin Scripting, KGlobalAccel, LayerShellQt, KIO ServiceMenus, KRunner D-Bus plugins, PipeWire ScreenCast Portal), yet everyday power-user workflows are missing or buried.

**KDE PowerToys** brings them together into one native, user-scoped (`~/.local`) control center:

- **100% user-scoped:** installs strictly under `~/.local` and `~/.config` — never touches system files or requires `sudo` to run.
- **Native KDE integration:** `KStatusNotifierItem` tray icon with Wayland XDG activation tokens, `KGlobalAccel` global shortcuts, Breeze Light / Dark / Auto themes, and live **English / Ukrainian** language switching.
- **Modular:** every tool can be independently enabled, disabled, and bound to custom global shortcuts.
- **First-time Plasma 6 patches included:** fixes long-standing KDE annoyances (including a **version-independent Ark Drag & Drop hook** for KDE Bug #408233) with 1-click apply & revert.

---

## Modules Overview

### Screen & OCR
| Module | Default Shortcut | Description |
|---|---|---|
| **Screen Text (OCR)** | `Meta+Shift+T` | Select any region via Spectacle → recognize text locally via Tesseract (`ukr+eng+rus`) → copied straight to clipboard. |
| **Pin Snapshot on Top** | `Meta+Shift+P` | Pin a static capture or local image floating above all windows (`Ctrl+C` to copy, `Esc` to close). |
| **Live Screen Crop** | `Meta+Shift+M` | Portal-authorized PipeWire live mirror of any cropped region of a window or screen (draggable overlay, scroll-wheel resize, `×` stops stream). |

### Desktop Utilities
| Module | Default Shortcut | Description |
|---|---|---|
| **Universal Drag Shelf** | `Meta+Shift+D` / mouse shake | Dropover-style floating file pocket (`LayerShellQt`). Shake the mouse horizontally while dragging (KWin script), collect files across apps, rename staged copies, convert images, or zip before dragging out. |
| **Smart Clipboard** | `Meta+Shift+V` | Background file-copy history (`wl-paste --watch`) with draggable items, clipboard image → PNG file, shell-quoted paths, TSV/CSV → Markdown tables, and files → ZIP clipboard. |
| **Telegram Image as Document** | `Meta+Shift+G` | Prepares clipboard image as an uncompressed local file URL and focuses Telegram (no auto-sending; paste with `Ctrl+V`). |
| **Quick Look Preview** | `Meta+Shift+O` | Instant standalone viewer for EPUB, PDF, PSD, SVG, video, archives, syntax-highlighted code, Markdown, fonts, and 3D models (`←`/`→` browse folder, `Space`/`Esc` closes). |
| **Dolphin & Gwenview Hooks** | Opt-in launchers | User-scoped `QGenericPlugin` (`Dolphin (PowerToys)` & `Gwenview (PowerToys)`): `Space` for Quick Look (including mid-drag), `Ctrl+V` clipboard image → PNG, video thumbnail hover scrubbing via FFmpeg, and `Ctrl+Shift+O` region OCR in Gwenview. |
| **Content Search & KRunner** | `Meta+Shift+F` / `Alt+Space` | Local SQLite full-text search inside EPUB, HTML, FB2, Markdown, and text files in user-chosen folders, integrated directly into Plasma KRunner via D-Bus. |

### Dolphin Smart Right-Click (`~/.local/share/kio/servicemenus/`)
Each submenu can be toggled on/off live from the PowerToys panel:
- **Images:** Convert to PNG / WebP / AVIF, GrabCut background removal, local AI upscaling (Spandrel/RealESRGAN), OCR, EXIF stripping, target-size WebP compression.
- **Video:** NVIDIA NVENC transcoding (`h264_nvenc` / `hevc_nvenc` / `av1_nvenc`), lossless audio & subtitle extraction, GIF creation, 50 MB two-pass compression, 4×4 contact sheet.
- **EPUB Books:** Extract/replace cover, edit metadata, validate ZIP/OPF/XML/spine, Ukrainian text audit, local OpenAI-compatible `epub-translator` handoff.
- **Nested Archives:** Edit files inside nested ZIP/TAR/EPUB archives via Kate or Ark with automatic safe repacking, backup, and traversal/symlink protection.
- **Any File:** Send to Telegram (with confirmation), copy SHA-256, share over ephemeral local HTTP + QR code, find duplicates.

### Spatial Window Layouts (KWin)
| Preset | Default Shortcut | Layout |
|---|---|---|
| **Layout Manager** | `Meta+Shift+L` | Save/restore named KWin layouts scaled proportionally to monitor geometry, auto-launching missing apps. |
| **Everyday** | `Meta+Ctrl+1` | Waterfox (70%) + Telegram (30%) |
| **Translation** | `Meta+Ctrl+2` | 4 browser windows in a 2×2 grid |
| **Development** | `Meta+Ctrl+3` | Antigravity (60%) + Tern (40% top) + Dolphin (40% bottom) |
| **Monitoring** | `Meta+Ctrl+4` | Konsole (50%) + `btop` (top-right) + `nvtop` (bottom-right) |

### System Patches & Plasma 6 Tweaks (`Patches & Tweaks` tab)
Reversible, user-scoped patches ideal for fresh Plasma 6 installations:
- **Ark Universal Drag & Drop (KDE #408233)** ★ — Version-independent Qt6 interposer (`libpt-ark-dnd.so`) using Ark's public `org.kde.ark.DndExtract` API so dragging files from Ark into Chrome/Firefox/Telegram/Kate works across Ark updates.
- **Klipper Image Persistence & 100-Item History** ★ — `SaveImages=true`, `KeepClipboardContents=true`, `NoEmptyClipboard=true`, `MaxClipItems=100`.
- **Spectacle Instant Copy & Auto-Save** ★ — Copies screenshots straight to clipboard and saves silently.
- **Dolphin Power-User Defaults** ★ — Open external folders in new tab, remember tabs, show full path.
- **KWin Focus Stealing Prevention** ★ — `FocusStealingPreventionLevel=2` with live `KWin.reconfigure`.
- **KWin Centered Window Placement** ★ — `Placement=Centered` with live `KWin.reconfigure`.
- **Snappier Plasma Animations (2×)** *(optional)* — `AnimationDurationFactor=0.5` with live `--notify` & `KGlobalSettings.notifyChange`.
- **Disable Wayland Middle-Click Paste** *(optional)* — `EnablePrimarySelection=false`.

---

## Installation

### Prerequisites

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

### One-Command Install & Autostart

```bash
git clone https://github.com/<your-username>/KDE-PowerToys.git
cd KDE-PowerToys
./install.sh
```

- Pass `--no-patches` if you prefer to review and enable Plasma 6 system tweaks manually from the **Patches & Tweaks** tab.
- Make sure `~/.local/bin` is in your `PATH`.
- The installer builds all targets, deploys into `~/.local`, enables `powertoys-panel.service` (`systemd --user`), refreshes KRunner / KIO / icon caches, and starts the tray panel automatically.

### Local Autodeploy During Development

```bash
cmake --build --preset desktop
```

After any code edit, this rebuilds changed targets, validates binaries/Python scripts/`.desktop` files in a temporary staging directory, syncs changed files atomically into `~/.local`, reloads systemd/D-Bus/KBuildSycoca6, and restarts `powertoys-panel.service` only when files changed.

### Uninstall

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

---

## License

Released under the [MIT License](LICENSE).
