<p align="center">
  <img src="powertoys.svg" width="84" height="84" alt="KDE PowerToys icon" />
</p>

<h1 align="center">KDE PowerToys</h1>

<p align="center">
  <strong>Desktop utilities and optional per-user tweaks for KDE Plasma 6 on Wayland.</strong><br/>
  <em>C++20 · Qt 6 · KDE Frameworks 6</em>
</p>

<p align="center">
  <a href="https://github.com/smyhlin/KDE-PowerToys/releases/latest">
    <img alt="Latest Release" src="https://img.shields.io/github/v/release/smyhlin/KDE-PowerToys?color=2ecc71&label=Release" />
  </a>
  <a href="https://github.com/smyhlin/KDE-PowerToys/actions/workflows/ci.yml">
    <img alt="CI" src="https://img.shields.io/github/actions/workflow/status/smyhlin/KDE-PowerToys/ci.yml?label=CI" />
  </a>
  <img alt="KDE Plasma 6" src="https://img.shields.io/badge/KDE%20Plasma-6%20Wayland-1d99f3?logo=kde&logoColor=white" />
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

Open **KDE PowerToys** from the application launcher or Plasma tray. Choose **Customize…** on the overview to keep frequently used tools in Quick Launch. Removing a tile does not disable its shortcut or Dolphin menu. **Session settings** links directly to clipboard history, the shelf gesture and Plasma patches.

Press **Ctrl+F** to search by tool, patch or shortcut. **Enter** takes you to the first result’s controls. **Ctrl+Enter** runs the first result if it is an enabled tool. **Esc** clears the search. Narrow windows keep the sidebar settings under **Categories**.

## Screenshots

| Dark Mode (Overview) | Light Mode (Overview) |
|---|---|
| ![Overview Dark](docs/screenshots/overview-dark.png) | ![Overview Light](docs/screenshots/overview-light.png) |

| Plasma 6 System Patches & Tweaks (14) | Ukrainian UI & Dolphin Context Menus |
|---|---|
| ![Patches Dark](docs/screenshots/patches-dark.png) | ![Ukrainian Context Menu](docs/screenshots/context-menu-uk.png) |

| Window Layout Studio | PowerRename preview |
|---|---|
| ![Layout Studio](docs/screenshots/layouts-studio-dark.png) | ![PowerRename Studio](docs/screenshots/rename-studio-dark.png) |

---

## Quick Start

Choose **one** installation method. A local copy can shadow a system package. Run user commands in your Plasma session, not with `sudo`. Only package management requires root.

**Plasma tweaks are opt-in.** The current `./install.sh` and `./install-prebuilt.sh` leave them alone unless you pass `--apply-recommended`. You can also review individual changes in **Patches & Tweaks** or run `pt-patches --apply-recommended` later. Older releases may apply tweaks by default; check their installer help before running them.

Both local installation methods require `rsync`, `util-linux` (`flock`), `desktop-file-utils`, Qt 6 tools (`qdbus6`), `libnotify`, KConfig (`kreadconfig6`, `kwriteconfig6`) and KService (`kbuildsycoca6`), in addition to the desktop and media dependencies below.

For desktop tweaks, install `dconf`, `glib2` (`gsettings`) and `gsettings-desktop-schemas` for primary-paste integration. Before using `--apply-recommended`, make sure `dconf`, Ark and Baloo's `balooctl6` are available.

### Option A — Download a release

From [GitHub Releases](https://github.com/smyhlin/KDE-PowerToys/releases/latest), download the x86_64 artifact for your distribution and `SHA256SUMS.txt`. In the download directory, run `sha256sum --check --ignore-missing SHA256SUMS.txt` and check that your chosen file is listed as `OK`.

**Arch Linux, EndeavourOS or CachyOS — system package:** replace the example filename with the downloaded package. Each user who wants the panel must enable it separately.

```bash
sudo pacman -U ./kde-powertoys-0.4.0-1-x86_64.pkg.tar.zst
systemctl --user daemon-reload
systemctl --user enable --now powertoys-panel.service
```

**Arch or Fedora KDE — local bundle:** add `~/.local/bin` to your session `PATH`. Replace the example filename below with your downloaded Arch or Fedora tarball. The bundle needs compatible system libraries and runtime tools; install missing dependencies with your distribution's package manager.

```bash
bundle=kde-powertoys-0.4.0-fedora-x86_64.tar.gz
tar -xzf "$bundle"
cd "${bundle%.tar.gz}" && ./install-prebuilt.sh
```

### Option B — Build and install for your user

<details>
<summary><strong>1. Install build &amp; runtime dependencies (package names vary by release)</strong></summary>

**Arch Linux / EndeavourOS / CachyOS:**
```bash
sudo pacman -S --needed \
  git cmake ninja gcc pkgconf rsync util-linux desktop-file-utils kde-cli-tools libnotify kconfig kservice \
  qt6-base qt6-tools qt6-webengine qt6-multimedia qt6-declarative qt6-quick3d assimp \
  qt6-imageformats qt6-svg layer-shell-qt \
  kglobalaccel kdbusaddons kstatusnotifieritem kwindowsystem karchive kio syntax-highlighting \
  gstreamer gst-plugins-base gst-plugins-good gst-plugin-pipewire \
  wl-clipboard spectacle tesseract tesseract-data-eng tesseract-data-ukr \
  ffmpeg libarchive qrencode poppler
```

**Fedora KDE:**
```bash
sudo dnf install \
  git cmake ninja-build gcc-c++ pkgconf-pkg-config rsync util-linux desktop-file-utils kde-cli-tools libnotify \
  kf6-kconfig kf6-kservice \
  qt6-qtbase-devel qt6-qttools qt6-qtpdf-devel qt6-qtmultimedia-devel qt6-qtdeclarative-devel \
  qt6-qtquick3d qt6-qtimageformats qt6-qtsvg layer-shell-qt-devel \
  kf6-kglobalaccel-devel kf6-kdbusaddons-devel kf6-kstatusnotifieritem-devel \
  kf6-kwindowsystem-devel kf6-karchive-devel kf6-kio-devel kf6-syntax-highlighting-devel \
  gstreamer1-devel gstreamer1-plugins-base-devel pipewire-gstreamer \
  wl-clipboard spectacle tesseract tesseract-langpack-eng ffmpeg-free bsdtar qrencode poppler-utils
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

To build the **native Arch package** from a checkout instead, install `base-devel` and run `cd packaging && makepkg -Csi` as your normal user. Enable the panel service as in Option A. Do not run the local installer as well.

## What's Included

### Screen and desktop

- **Screen Text** uses Spectacle and local Tesseract OCR. Install the English, Ukrainian or Russian language data you need. **Pin Snapshot** keeps a still image on top.
- **Live Screen Crop** needs the ScreenCast portal, PipeWire and its GStreamer plugin. Choose a source when prompted. If capture times out, check the Plasma portal backend and PipeWire before retrying.
- **Color Picker** uses KWin or a compatible desktop portal. Copy colors in several formats and compare WCAG contrast.
- **Ghost** manages opacity, pinning and virtual desktop visibility. **Restore All** is for windows managed by Ghost, not a desktop-wide reset. **Layouts** can start applications and arrange windows via KWin. Missing monitors, slow launches and application size constraints can prevent an exact match. Review imported profiles before running their commands.

### Clipboard and drag-and-drop

- **Shelf** collects files, links, text and images. Use the shortcut or shake the pointer horizontally during a drag. The shelf collects copies or references, not moves. Check any failed items before discarding the source.
- **Smart Clipboard** keeps searchable clipboard history and can publish images and ZIPs as file links. Treat staged files as temporary, not permanent storage. Clearing history is not a secure erase: another application, Klipper or a staged copy may retain data.
- **Smart Text** converts keyboard layouts and cleans pasted text. Clean Paste preserves significant whitespace and script joiners and removes known tracking parameters, not every query parameter. Review transformed links before sharing them.

### Preview, search and Dolphin

- **Quick Look** previews documents, images, archives, code and media. PDF support needs Qt PDF or `pdftoppm`; media playback depends on installed codecs. Large EPUBs may exceed preview limits.
- **Content Search** indexes selected folders locally for full-text search and KRunner. If a scan fails, results may reflect the last successful index. Reconnect unavailable drives and reindex.
- **Dolphin and Gwenview hooks** apply only to instances started through the PowerToys launchers. Enabling them does not change existing or normally launched windows. Use `Space` for Quick Look, `Ctrl+V` for clipboard images in Dolphin or `Ctrl+Shift+O` for OCR in Gwenview. Video scrubbing needs `ffprobe` and `ffmpeg`.

### Dolphin right-click actions

Service menus are separate from the launcher hooks. Enable the desired category in the panel, then right-click a suitable selection in Dolphin.

- **PowerRename** previews batch renames, including nested paths. Undo depends on those paths remaining available. If rollback fails, review the reported paths before retrying.
- **File & GPU Locksmith** lists visible processes using a file, directory, mount or GPU. Permissions can hide `/proc` entries; an empty list does not prove a file is unused. Terminating a process can lose unsaved work.
- **Images** converts, resizes, removes metadata and runs OCR. **Video** uses FFmpeg for conversion, extraction, trimming, GIFs and contact sheets. Check per-file results and stream selection: output formats may omit tracks. Stream-copy cuts depend on keyframes, and compressed sizes are targets, not guarantees.
- **EPUB Books** edits covers and metadata; use **Save Copy** with a different destination. **Nested Archives** repacks supported formats on save, changing the outer archive. Back up important archives first and keep the editor open if saving fails.
- **Any File** computes checksums, finds duplicates and shares files. Keep a verified copy when moving duplicates to Trash; rescan changed files. LAN shares use unencrypted HTTP. Share only on trusted networks and stop sharing when finished.

## Shortcuts Cheat-Sheet

These are suggested defaults. Check the panel for the active global bindings. If Plasma has already assigned a key combination, choose another or clear the conflict in System Settings. Dolphin and KRunner shortcuts are separate.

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

Choose **Review recommended…** in the panel to see the full list before applying it. These settings affect your account outside PowerToys, including clipboard retention and screenshot storage. Disabling a managed patch uses the saved prior settings where available. Later manual edits and settings from older releases without saved originals may need manual review. If live reload fails, restart the affected application or sign out and back in before checking again.

| Patch / Tweak | What It Fixes | Recommended |
|---|---|:-:|
| **Ark Drag & Drop ([KDE #408233](https://bugs.kde.org/show_bug.cgi?id=408233))** | Launches Ark through a user wrapper to offer extracted files to compatible drop targets. Restart Ark via the patched launcher. Existing custom wrappers or desktop overrides can prevent activation. | ★ |
| **Klipper Image Persistence & 100 Items** | Saves copied images in clipboard history (`SaveImages=true`), prevents clearing on app exit, and raises history from 20 → 100. | ★ |
| **Spectacle Instant Copy & Auto-Save** | Automatically copies screenshots to clipboard and saves silently without extra dialogs. | ★ |
| **Dolphin Power-User Defaults** | Opens external folders in new tabs, remembers tabs, and displays the full path in the bar and titlebar. | ★ |
| **KWin Block Focus Stealing** | Sets `FocusStealingPreventionLevel=2`. Popups may open behind other windows even when not typing. | Optional |
| **KWin Centered Window Placement** | Requests centered placement for new windows. | ★ |
| **Native KDE File Picker** | Requests portal dialogs with `GTK_USE_PORTAL=1` for compatible applications in the next session. | ★ |
| **Electron / Chromium Native Wayland & HiDPI** | Adds Wayland and input-method flags. Support varies by application version and packaging. | ★ |
| **Tame Baloo Dev Exclusions** | Excludes `node_modules`, `.git`, `target`, `build`, `.venv`, `__pycache__`, and AI model folders from Baloo indexing. | ★ |
| **Okular Ignore-DRM & Tabs** | Opens PDFs in tabs (`ShellOpenFileInTabs=true`) and allows copying from copy-restricted PDFs (`ObeyDRM=false`). | ★ |
| **Kate Unsaved Scratchpad Mode** | Keeps unsaved buffers across restarts like Notepad++ / VS Code (`StashUnsavedFiles=true`). | ★ |
| **MIME Guard (`inode/directory`)** | Sets Dolphin as the default folder handler. | ★ |
| **Snappier Plasma Animations** | Sets `AnimationDurationFactor=0.5`. | Optional |
| **Disable Wayland Middle-Click Paste** | Changes primary-selection settings for KWin, Klipper and GTK. Applications with their own paste handling may behave differently. | Optional |

## Development

To build **without installing or restarting anything**, use `cmake --preset dev` followed by `cmake --build --preset dev`. The `desktop` preset deploys to your live session. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Upgrading

- **Local install:** close running tools and repeat `./install.sh` from the updated source tree or `./install-prebuilt.sh` from the new bundle. Keep `~/.local/state/kde-powertoys/manifest.sha256` in place so the installer can identify obsolete files.
- **Native Arch package:** upgrade with `pacman -U` as above. Each affected user should then run `kde-powertoys-user --upgrade` in their Plasma session.

**Upgrading from a local v0.3.2 install without a manifest?** Close the tools. From the new release run `./install-prebuilt.sh --backup-existing` (or `./install.sh --backup-existing` from source). The installer backs up the old files, including edited and disabled menus, under `~/.local/state/kde-powertoys/backup.XXXXXXXX` before replacement. Keep the printed backup path. Symlinks and unrelated conflicts require manual review. Without the flag, conflicting untracked files still stop the install.

Reopen applications using hooks. If the panel fails to start, inspect `systemctl --user status powertoys-panel.service` and `journalctl --user -u powertoys-panel.service -b`.

## Uninstall

Before removing the binaries, close the tools and have each affected user review and disable unwanted tweaks, including the Ark wrapper. To revert all managed tweaks instead, run `pt-patches --reset-all` and resolve any reported conflicts first. Uninstall does not reset patches.

- **Native Arch package:** each user runs `kde-powertoys-user --cleanup` **before** the administrator runs `sudo pacman -R kde-powertoys`. Package hooks cannot manage other users' running sessions.
- **Local install:** run `./install.sh --uninstall` from the source tree or `./install-prebuilt.sh --uninstall` from the extracted bundle. This disables and stops the panel and removes unchanged files tracked by the manifest. Review any retained edited files individually.
- **Legacy local install without a manifest:** run `systemctl --user disable --now powertoys-panel.service`, compare installed paths against the matching release payload and remove confirmed files individually. Other tools may also use the `pt-` prefix.

After removal, run `systemctl --user daemon-reload` and `kbuildsycoca6` in each affected account. Removing binaries does not erase personal settings, indexed content or exported files.

## Languages

Choose a language in the panel sidebar. The panel follows your display language initially and falls back to English for missing translations or unavailable catalogs. Reopen standalone tools to pick up changes.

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
