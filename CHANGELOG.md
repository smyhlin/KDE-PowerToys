# Changelog

## [0.4.0] - 2026-12-26

### Added
- Customize Quick Launch, jump from session settings to the relevant controls and expand the active shortcuts list when needed. Search with Ctrl+F, locate with Enter, run the first enabled tool at the top of the results with Ctrl+Enter, or clear with Esc.
- Review the recommended patch list before applying it. Older local installations without a manifest can use `--backup-existing` to back up the old files before upgrading.
- Arch and Fedora release bundles include Qt PDF, multimedia and 3D preview support. The Arch package can also be built directly from a checkout.

### Changed
- Local installers now leave Plasma tweaks alone by default. Pass `--apply-recommended` to opt in. Local upgrades and `--uninstall` use an installation manifest to protect unrelated and edited files.
- Arch package users can run `kde-powertoys-user --upgrade` after upgrading or `kde-powertoys-user --cleanup` before removal. Reverting tweaks is a separate choice.
- Panel search takes you to the matching card. Shortcut displays reflect active assignments, and keyboard focus and narrow-window layouts are easier to use.
- Clean Paste preserves meaningful spaces and script joiners. Shelf collects mixed files and links without requesting a move.

### Fixed
- Dolphin toggles protect custom overrides. Opening a local file by drag and drop no longer requests a move. OCR checks installed languages without blocking the panel.
- Pinned snapshots now stay above ordinary windows on Plasma Wayland. Drag to move a snapshot or live crop, and hover to reveal its close button.
- Quick Look loads large previews in the background. Search supports keyboard opening and cancellation; removing a folder keeps results covered by another root.
- Patch reset respects saved settings and subsequent edits. Ghost restores managed windows rather than resetting unrelated windows. Layouts reports failed placements.
- Clipboard file links survive closing the tool. Capture and color selection distinguish integration failures from cancellation.
- Media batches report failed or cancelled jobs, and output creation avoids replacing existing files. Failed scans retain previously indexed content.
- Archive and EPUB editors protect unsaved changes. Duplicate removal rechecks files, nested rename undo restores parent paths first, and Locksmith reports limits on process visibility.

## [0.3.2] - 2026-12-25

### Added
- **Universal Drag Shelf (`pt-shelf`) Dragged Text, URL & Browser Image Support:** Shaking the cursor while dragging selected text, URLs, or web images now triggers the shelf just like local files, stages text snippets/URLs/images into clean drop cards with full preview, and supports smart drag-out back into browsers, editors, or file managers.

### Fixed — Deep Full-Codebase Audit & Hardening (All 22 Source Files & Packaging)
- **Crash, Memory & Thread Safety (P0):**
  - **Live Screen Crop (`pt-live`):** Fixed per-frame GStreamer use-after-free by keeping the `GstSample` reference alive inside the `QImage` deleter until `gst_video_frame_unmap()` finishes; wired pinned crop close to stop PipeWire/Portal cleanly and quit; added null-screen and zero-crop guards.
  - **Control Panel (`kde-powertoys`):** Fixed `KStatusNotifierItem` destructor use-after-free by heap-allocating the tray `QMenu` once and cleaning child submenus on UI rebuild; fixed `powertoys-panel.service` boot race (`After=plasma-workspace.target`) that caused `wl_display` `SIGABRT`; added `QMutex` + cached locale resolution to `theme_i18n.h` and live Plasma palette reload for `Auto` theme.
  - **Universal Drag Shelf (`pt-shelf`):** Eliminated off-thread `QPixmap` creation (moved thumbnail decoding to `QImage` on worker threads), joined `QFutureWatcher`s in `~Shelf()`, and switched D-Bus registration to `Q_SCRIPTABLE` + `ExportScriptableSlots` (eliminating `QPixmap grab()` journal spam and blocking D-Bus `deleteLater()`).
  - **Ark Drag & Drop Hook (`libpt-ark-dnd.so`):** Removed nonexistent `Ark::Part::isBusy()` checks, tracked completion via `ready()` with `QPointer` guards, stopped freezing password prompts (`ExcludeUserInputEvents`), never attached partial files on timeout, and cleaned temp dirs on `aboutToQuit`.
  - **Spatial Window Layouts (`pt-layouts`):** Fixed use-after-free by passing `LayoutProfile` by value into `restoreProfile()`, guarded KWin script re-entrancy, fixed swapped `setMaximize(vertical, horizontal)` bit order, polled only launched PIDs (eliminating 6-second freezes), fixed Flatpak `@@u %u @@` desktop launchers, and switched to `ExportScriptableSlots`.
  - **Video & Image Studios (`pt-video`, `pt-images`):** Fixed `QThread` teardown races (connected `deleteLater` to `&QThread::finished`, clean shutdown on close), moved Image Studio batch work off the UI thread with Cancel support, fixed Dolphin servicemenu flags (`--action nvenc|audio|subs|gif|small|sheet`, `--png`/`--webp`/`--avif`/`--jpg`/`--clean`), added NVENC probe with CPU fallback, true 2-pass GIF palette & target-size compression, and real PNG metadata stripping.
- **Security & Data Integrity (P0/P1):**
  - **Universal File Hub (`pt-files`):** Replaced full-file RAM buffering in the LAN HTTP server with 64 KB chunked streaming (`bytesWritten` backpressure, zero OOM on multi-GB files), added full HTTP header buffering + `HEAD` support, closed one-time shares atomically, RFC 6266 UTF-8 headers, and fixed duplicate scanner `(st_dev, st_ino)` deduplication and trash fallback.
  - **Nested Archive Explorer (`pt-archive`):** Blocked symlinks, hardlinks, FIFOs, and device nodes BEFORE extraction via `bsdtar -tvf`; passed repack file lists NUL-delimited via `--null -T -` to prevent `-flag`/`@archive` injection; added proper OCF-compliant `KZip` repacking for `.epub`; tracked unsaved inline edits and safe atomic `.bak` backups.
  - **EPUB Book Studio (`pt-books`):** Fixed EPUB OCF compliance (`KZip::NoExtraField` + `NoCompression` on `mimetype`), atomic sibling temp-file rewrite, namespace-aware OPF parsing, adding missing `<dc:*>` tags and covers to coverless books, and Dolphin `--extract`/`--replace`/`--edit` flags.
  - **File & GPU Locksmith (`pt-locksmith`):** Fixed broken `/proc/<pid>/maps` reading (pseudo-files report `st_size == 0` so `atEnd()` returned true immediately), added `/proc/<pid>/exe` + `/dev/dri/card*` + graphics VRAM aggregation, protected critical Plasma/Wayland session processes from `Terminate All`, copied entries by value + paused auto-refresh across confirmation dialogs, verified `/proc/<pid>/comm` before `kill()`, and enabled true headless `--cli` (`QCoreApplication`).
- **Plasma 6 Patches, Utilities & Packaging (P1):**
  - **Plasma 6 Patches (`pt-patches`):** Fixed `tame_baloo` writing to Plasma 6's real `[General]` section in `baloofilerc` (verified with `balooctl6`), fixed `wayland_no_midpaste` writing Plasma 6 Klipper's `SaveSelection=false`, hardened `ark_dnd` wrapper shell escaping, and fixed section-aware GTK 3/4 `settings.ini` parsing.
  - **Smart Text & Layout (`pt-typos`) & Color Picker (`pt-color`):** Fixed Wayland `wl-copy`/`wl-paste` MIME mismatch (omitting forced `--type`), fixed `cleanUrl()` corrupting percent-encoded `%26`/`%3D` query values and Wikipedia balanced parentheses, fixed `looksLikeMistypedLayout()` false positives on contractions/filenames, added XDG Portal `Screenshot.PickColor` fallback, and fixed KMU 2010 mid-word uppercase transliteration.
  - **PowerRename (`pt-rename`):** Fixed `"EPUB: Author - Title"` preset doubling filenames (`^.*$`), made token expansion single-pass with regex backslash escaping, added `(st_dev, st_ino)` case-insensitive FS detection and depth-first nested folder/child rename ordering.
  - **Quick Look (`pt-look`), Content Search (`pt-search`), Dolphin Hooks (`libpt-dolphin-hooks.so`), Smart Clipboard (`pt-paste`), Ghost (`pt-ghost`):** Fixed Qt6 video/audio teardown, FTS5 WAL concurrency + EPUB decompression budget + async background reindexing, Wayland cursor/hover positioning and `ffprobe` respawn guards, clipboard deduplication & ephemeral temp caps, and unique D-Bus bridge paths.
  - **CMake, Deploy & Packaging:** Installed `powertoys-panel.service` to `lib/systemd/user` for `/usr` prefixes, fixed executable permissions on `pt-rename.desktop` and `pt-locksmith.desktop`, added missing runtime deps (`gst-plugin-pipewire`, `libnotify`, `kde-cli-tools`, `qt6-tools`), and hardened `deploy.sh` & `install-prebuilt.sh`.

## [0.3.1] - 2026-12-25

### Fixed
- **Universal Drag Shelf (`pt-shelf` + `shake.js`):** Fixed broken black-box window triggered by shaking an empty cursor on Wayland. Replaced in-place masking/hiding of the main shelf with a dedicated 100%-invisible `DragProbe` overlay that immediately cancels on empty-cursor `wl_pointer.enter` (<1 frame) and only opens the shelf when a real local-file drag (`wl_data_device.enter`) is active. Also tightened `shake.js` gesture thresholds and updated `deploy.sh` to cleanly restart background `pt-shelf` and `pt-paste` daemons on upgrade.

### Added
- **Universal Drag Shelf Rich Media Preview & Quick Look:** Added a toggleable live Media Preview pane inside `pt-shelf` supporting high-res images & razor-sharp SVGs on transparency checkerboard, animated GIF/WebP playback, async FFmpeg video frame thumbnails + duration/resolution/codec badges, audio tags & cover art, EPUB covers, PDF first-page previews, archive contents, and text snippets. Added `Space` / click / double-click **Quick Look (`pt-look`)** integration, `Ctrl+V` clipboard file/screenshot paste, folder support, right-click item menu, **Copy Image**, and context-aware **Open in Studio** handoff.

## [0.3.0] - 2026-12-25

### Changed — Full UX/UI Studio Overhaul (All 11 Modules)
- **Shared Breeze Modern UI Kit (`ui_kit.h`):** Introduced a unified KDE Plasma 6 design system across all sub-tools (`pt::applyModernStyle`, headers, rounded cards, accent/status badges, drag-and-drop zones, checkerboard transparency previews, and Dolphin reveal helpers).
- **Spatial Window Layout Studio (`pt-layouts`):** Replaced the basic list dialog with a full multi-virtual-desktop studio featuring an interactive drag/resize/draw canvas with 5% snap grid, Virtual Desktop tabs, Quick Grid Templates (`50/50`, `60/40`, `70/30`, `3 Cols`, `2×2`, `Main+2`), a searchable installed `.desktop` App Picker + Custom Command tab, per-slot geometry/desktop/monitor/flags inspector, Capture Current/All Desktops, and JSON Import/Export.
- **PowerRename Studio (`pt-rename`):** Fixed broken directory renaming (`QDir().rename()`) and missing drag-and-drop; added folder expansion + recursive toggle, token expansion inside Replace/Prefix/Suffix, clickable token & preset chips, per-row include checkboxes, live Before → After diff table, and 1-click Undo.
- **File & GPU Locksmith (`pt-locksmith`):** Added drag-and-drop, Quick Target chips (GPU / Mounted Drives / File / Folder), live `nvidia-smi` VRAM MiB column, live filter, 2s auto-refresh, Process Detail Card, Reveal Path, Copy PID, SIGTERM, SIGKILL, and Terminate All.
- **Universal Drag Shelf (`pt-shelf`):** Eliminated clipped buttons with a clean 2-row toolbar (`640×440`), added image thumbnails with Grid/List toggle, prominent **Drag All Out** handle, format conversion dropdown, Pack ZIP, Copy Paths, and PowerRename handoff.
- **Smart Clipboard Studio (`pt-paste`):** Upgraded from file-only to a universal clipboard studio tracking Files, Images (with runtime PNG thumbnails), URLs, and Text (up to 100 items), with search, category filter chips, Pin/Unpin, live preview pane, and 1-click Smart Transforms.
- **Video Studio (`pt-video`):** Added drag-and-drop, FFprobe media card + extracted frame thumbnail, 5 tabbed modes (Transcode NVENC/CPU, Trim & Palette GIF, Target Size, real probed Audio/Subtitle stream picker, Contact Sheet), live FFmpeg progress bar, Cancel, Reveal Output, and Quick Look.
- **Image Studio (`pt-images`):** Added thumbnail batch queue, checkerboard preview canvas, and 5 tabs (Convert/Resize/EXIF, Target Size WebP, Background Cut with live tolerance preview, 2×/4×/RealESRGAN Upscale, and inline OCR with Copy).
- **Universal File Hub (`pt-files`):** Rebuilt into a 4-tab hub: Checksums (MD5/SHA-1/SHA-256/SHA-512) + live Hash Verifier badge, LAN Share + live QR + one-time mode + download log, Threaded Grouped Duplicate Finder with Move-to-Trash, and Quick Send handoff.
- **EPUB Book Studio (`pt-books`):** Added cover thumbnail banner with chapter/word counts, Cover & Metadata editor, Chapter Reader, structured Validation & Ukrainian Audit table, and Local Translator tab.
- **Nested Archive Explorer & Editor (`pt-archive`):** Added breadcrumb drill-down into nested archives, filterable tree view, inline text editor / image checkerboard preview / Edit in Kate, Add/Extract/Delete entries, Unsaved Changes badge, and atomic multi-level repack with `.bak` backups.
- **Smart Text & Layout Utility (`pt-typos`):** Redesigned into a 3-tab utility with an auto-detecting Live Clipboard Smart Banner, QWERTY ↔ ЙЦУКЕН / RU Layout Fixer with swap button & example chips, Clean Paste & URL De-Tracker showing removed-tracker badges, and Quick Text Transforms with live word/char/line counts.

### Fixed
- **Wayland Middle-Click Paste Disabler (`wayland_no_midpaste`):** Now neutralizes primary-selection middle-click paste immediately without logout by writing `kwinrc` (`EnablePrimarySelection=false`), `klipperrc` (`IgnoreSelection=true`), GTK 3/4 `settings.ini` + `gsettings` (`gtk-enable-primary-paste=false`), and running a zero-CPU event-driven `wl-paste --primary --watch` neutralizer inside `kde-powertoys`.
- **KWin Focus Stealing Prevention (`kwin_focus`):** Fixed revert value to `0` (None), marked optional, and clarified Wayland behavior.
- **KDE #408233 Bugzilla Link:** Linked Ark Universal Drag & Drop directly to `https://bugs.kde.org/show_bug.cgi?id=408233` across the UI, `README.md`, and release notes.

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
