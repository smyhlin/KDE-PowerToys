#!/usr/bin/env bash
set -euo pipefail
build=$1
shift
prefix="$HOME/.local"
lock_dir="${XDG_RUNTIME_DIR:-/tmp}"
exec 9>"$lock_dir/kde-powertoys-deploy-$(id -u).lock"
flock 9
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
DESTDIR="$stage" cmake --install "$build" --prefix "$prefix"
root=$stage$prefix
for id in "$@"; do
    test -x "$root/bin/pt-$id" || { echo "Missing pt-$id" >&2; exit 1; }
done
desktop-file-validate "$root"/share/applications/*.desktop
for entry in "$root"/share/kio/servicemenus/pt-*.desktop; do
    id=${entry##*/pt-}
    if [[ $(kreadconfig6 --file KDEPowerToys/kde-powertoys.conf --group "${id%.desktop}" --key enabled --default true) == false ]]; then
        mv "$entry" "$entry.disabled"
        rm -f "$prefix/share/kio/servicemenus/pt-$id"
    else
        rm -f "$prefix/share/kio/servicemenus/pt-$id.disabled"
    fi
done
changes=$(rsync -rcpi --delay-updates "$root/" "$prefix/")
if [[ -n $changes ]] || ! systemctl --user cat powertoys-panel.service >/dev/null 2>&1; then
    [[ -n $changes ]] && printf '%s\n' "$changes"
    systemctl --user daemon-reload
    qdbus6 org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ReloadConfig >/dev/null 2>&1 || true
    touch "$prefix/share/icons/hicolor" 2>/dev/null || true
    command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t -f "$prefix/share/icons/hicolor" 2>/dev/null || true
    rm -f "$HOME/.cache/icon-cache.kcache" 2>/dev/null || true
    dbus-send --session --type=signal /KIconLoader org.kde.KIconLoader.iconChanged int32:0 2>/dev/null || true
    kbuildsycoca6
fi
systemctl --user enable powertoys-panel.service
if ! systemctl --user is-active --quiet powertoys-panel.service; then
    if systemctl --user is-active --quiet kde-powertoys.service; then
        systemctl --user stop kde-powertoys.service
    elif qdbus6 | grep -Fx ' local.kde-powertoys' >/dev/null; then
        "$prefix/bin/kde-powertoys" --quit
        for _ in {1..30}; do
            qdbus6 | grep -Fx ' local.kde-powertoys' >/dev/null || break
            sleep 0.1
        done
    fi
    systemctl --user start powertoys-panel.service
elif [[ -n $changes ]]; then
    if grep -qE 'bin/pt-shelf|shelf/shake\.js' <<<"$changes"; then
        "$prefix/bin/pt-shelf" --stop-watch >/dev/null 2>&1 || true
    fi
    if grep -qE 'bin/pt-paste' <<<"$changes"; then
        "$prefix/bin/pt-paste" --quit >/dev/null 2>&1 || true
    fi
    if grep -qE 'bin/pt-search' <<<"$changes"; then
        pkill -u "$(id -u)" -f 'pt-search --runner' >/dev/null 2>&1 || true
    fi
    systemctl --user restart powertoys-panel.service
fi
systemctl --user is-active powertoys-panel.service
