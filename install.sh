#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APPLY_PATCHES="yes"

for arg in "$@"; do
    case "$arg" in
        --no-patches) APPLY_PATCHES="no" ;;
        --with-patches) APPLY_PATCHES="yes" ;;
        -h|--help)
            cat <<'USAGE'
Usage: ./install.sh [--with-patches | --no-patches]

Builds KDE PowerToys, deploys everything into ~/.local (panel, tray, systemd user
autostart, KRunner search, Dolphin context menus, Dolphin/Gwenview hooks, Ark DnD hook),
and optionally applies the recommended KDE Plasma 6 system patches & tweaks.
USAGE
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

echo "==> Checking required build & runtime tools..."
missing=()
for cmd in cmake ninja g++ rsync kbuildsycoca6 kreadconfig6 kwriteconfig6 qdbus6 desktop-file-validate wl-paste wl-copy spectacle tesseract ffmpeg ffprobe bsdtar qrencode; do
    command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
done
if (( ${#missing[@]} > 0 )); then
    echo "Missing tools: ${missing[*]}" >&2
    if command -v pacman >/dev/null 2>&1; then
        echo "Arch hint: sudo pacman -S --needed cmake ninja gcc pkgconf rsync qt6-base qt6-tools qt6-multimedia qt6-quick3d layer-shell-qt kglobalaccel kdbusaddons kstatusnotifieritem kwindowsystem karchive kio kde-cli-tools syntax-highlighting gstreamer gst-plugins-base gst-plugins-good gst-plugin-pipewire wl-clipboard libnotify spectacle tesseract tesseract-data-ukr tesseract-data-eng ffmpeg libarchive qrencode poppler desktop-file-utils" >&2
    elif command -v dnf >/dev/null 2>&1; then
        echo "Fedora hint: sudo dnf install cmake ninja-build gcc-c++ pkgconf-pkg-config rsync qt6-qtbase-devel qt6-qttools layer-shell-qt-devel kf6-kglobalaccel-devel kf6-kdbusaddons-devel kf6-kstatusnotifieritem-devel kf6-kwindowsystem-devel kf6-karchive-devel kf6-kio-devel kde-cli-tools kf6-syntax-highlighting-devel gstreamer1-plugins-base-devel pipewire-gstreamer wl-clipboard libnotify spectacle tesseract ffmpeg bsdtar qrencode poppler-utils desktop-file-utils" >&2
    fi
    exit 1
fi

echo "==> Configuring & building KDE PowerToys (local autodeploy to ~/.local)..."
cd "$ROOT"
cmake --preset desktop
cmake --build --preset desktop

if [[ "$APPLY_PATCHES" == "yes" ]]; then
    echo "==> Applying recommended KDE Plasma 6 system patches & tweaks..."
    "$HOME/.local/bin/pt-patches" --apply-recommended
fi

echo "==> Done! KDE PowerToys is running via powertoys-panel.service."
echo "    Open panel: $HOME/.local/bin/kde-powertoys"
echo "    Rebuild + autodeploy after edits: cmake --build --preset desktop"
