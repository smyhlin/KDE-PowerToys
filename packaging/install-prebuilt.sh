#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PAYLOAD="$HERE/payload"
PREFIX="$HOME/.local"
APPLY_PATCHES="yes"

for arg in "$@"; do
    case "$arg" in
        --no-patches) APPLY_PATCHES="no" ;;
        --with-patches) APPLY_PATCHES="yes" ;;
        -h|--help)
            cat <<'USAGE'
Usage: ./install-prebuilt.sh [--with-patches | --no-patches]

Installs prebuilt KDE PowerToys binaries and integrations into ~/.local
without compiling or requiring sudo, enables powertoys-panel.service,
and optionally applies the recommended Plasma 6 system patches.
USAGE
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

if [[ ! -d "$PAYLOAD/bin" ]]; then
    echo "Payload directory not found: $PAYLOAD" >&2
    exit 1
fi

echo "==> Installing prebuilt KDE PowerToys into $PREFIX ..."
mkdir -p "$PREFIX"

# Stop helper daemons cleanly before swapping binaries
[[ -x "$PREFIX/bin/pt-shelf" ]] && "$PREFIX/bin/pt-shelf" --stop-watch >/dev/null 2>&1 || true
[[ -x "$PREFIX/bin/pt-paste" ]] && "$PREFIX/bin/pt-paste" --quit >/dev/null 2>&1 || true
pkill -u "$(id -u)" -f 'pt-search --runner' >/dev/null 2>&1 || true

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
cp -a "$PAYLOAD/." "$stage/"

# Preserve disabled Dolphin servicemenus from user config
if command -v kreadconfig6 >/dev/null 2>&1; then
    for entry in "$stage"/share/kio/servicemenus/pt-*.desktop; do
        [[ -e "$entry" ]] || continue
        id=${entry##*/pt-}
        if [[ $(kreadconfig6 --file KDEPowerToys/kde-powertoys.conf --group "${id%.desktop}" --key enabled --default true) == false ]]; then
            mv "$entry" "$entry.disabled"
            rm -f "$PREFIX/share/kio/servicemenus/pt-$id"
        else
            rm -f "$PREFIX/share/kio/servicemenus/pt-$id.disabled"
        fi
    done
fi

if command -v rsync >/dev/null 2>&1; then
    rsync -a --delay-updates "$stage/" "$PREFIX/"
else
    cp -a "$stage/." "$PREFIX/"
fi

# Ensure absolute Exec path for D-Bus KRunner activation
mkdir -p "$PREFIX/share/dbus-1/services"
cat > "$PREFIX/share/dbus-1/services/org.kde.runners.ptsearch.service" <<EOF
[D-BUS Service]
Name=org.kde.runners.ptsearch
Exec="$PREFIX/bin/pt-search" --runner
EOF

# Refresh Plasma caches and systemd user unit
touch "$PREFIX/share/icons/hicolor" 2>/dev/null || true
command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f "$PREFIX/share/icons/hicolor" 2>/dev/null || true
rm -f "$HOME/.cache/icon-cache.kcache" 2>/dev/null || true
dbus-send --session --type=signal /KIconLoader org.kde.KIconLoader.iconChanged int32:0 2>/dev/null || true
qdbus6 org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ReloadConfig >/dev/null 2>&1 || true
command -v kbuildsycoca6 >/dev/null 2>&1 && kbuildsycoca6 >/dev/null 2>&1 || true

systemctl --user daemon-reload
systemctl --user enable --now powertoys-panel.service
systemctl --user restart powertoys-panel.service

if [[ "$APPLY_PATCHES" == "yes" ]]; then
    echo "==> Applying recommended Plasma 6 patches & tweaks..."
    "$PREFIX/bin/pt-patches" --apply-recommended || true
fi

echo "==> Done! KDE PowerToys is active in your Plasma system tray."
if [[ ":$PATH:" != *":$PREFIX/bin:"* ]]; then
    echo "    Note: add $PREFIX/bin to your PATH so commands and Dolphin menus resolve cleanly."
fi
