#!/usr/bin/env bash
# Exercise the actual installers, without talking to a Plasma user session.
set -Eeuo pipefail
trap 'echo "Lifecycle assertion failed at line $LINENO: $BASH_COMMAND" >&2' ERR
mode=${1:?expected source, prebuilt or native}
input=$(realpath -e "${2:?expected build directory, tarball or extracted usr directory}")
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export HOME="$work/session" XDG_RUNTIME_DIR="$work/runtime"
export DBUS_SESSION_BUS_ADDRESS="unix:path=$work/no-session"
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME XDG_STATE_HOME DISPLAY WAYLAND_DISPLAY
mkdir -m700 "$HOME" "$XDG_RUNTIME_DIR"

unit=systemd/user/powertoys-panel.service
runner=share/dbus-1/services/org.kde.runners.ptsearch.service
menus=share/kio/servicemenus
check_payload() {
    local root=$1 bin menu catalog
    for bin in kde-powertoys pt-{shelf,paste,look,dolphin,archive,layouts,search,images,video,books,files,live,patches,typos,ghost,color,rename,locksmith}; do
        test -x "$root/bin/$bin"
        file -b "$root/bin/$bin" | grep -q ELF
    done
    test -f "$root/lib/pt-dolphin/generic/libpt-dolphin-hooks.so"
    test -f "$root/lib/pt-patches/libpt-ark-dnd.so"
    test -f "$root/share/icons/hicolor/scalable/apps/powertoys.svg"
    test -f "$root/share/krunner/dbusplugins/plasma-runner-ptsearch.desktop"
    test -f "$root/share/applications/local.kde-powertoys.desktop"
    desktop-file-validate "$root"/share/applications/*.desktop
    for menu in archive books files images locksmith rename video; do
        test -x "$root/$menus/pt-$menu.desktop"
    done
    for catalog in locales/*.json; do
        cmp "$catalog" "$root/share/kde-powertoys/$catalog"
    done
    test "$(find "$root/share/kde-powertoys/locales" -maxdepth 1 -name '*.json' | wc -l)" -ge 28
}

# The staged root can differ from the prefix on the target machine. Check the
# entire invocation, including quoting, to catch a leaked DESTDIR or /payload.
check_activation() {
    local root=$1 prefix=$2 unit_dir=$3 panel=$4
    test -x "$root/bin/kde-powertoys"
    test -x "$root/bin/pt-search"
    grep -Fx "ExecStart=$panel --background" "$root/$unit_dir/$unit"
    grep -Fx 'Name=org.kde.runners.ptsearch' "$root/$runner"
    grep -Fx "Exec=\"$prefix/bin/pt-search\" --runner" "$root/$runner"
}

native_lifecycle() {
    local helper=$1 sandbox="$work/native"
    local dir="$sandbox/.local/$menus"
    test -x "$helper"
    mkdir -p "$dir"
    printf '[Desktop Entry]\nType=Service\nHidden=true\n' > "$dir/pt-archive.desktop"
    cp "$dir/pt-archive.desktop" "$dir/pt-independent.desktop"
    cp "$dir/pt-archive.desktop" "$dir/pt-images.desktop"
    echo 'Name=User override' >> "$dir/pt-images.desktop"
    reject "$helper" --stage-only "$sandbox" --upgrade --backup-existing
    reject "$helper" --stage-only "$sandbox" --cleanup --backup-existing
    "$helper" --stage-only "$sandbox" --upgrade
    test -e "$dir/pt-archive.desktop"
    "$helper" --stage-only "$sandbox" --cleanup
    test ! -e "$dir/pt-archive.desktop"
    grep -Fx 'Name=User override' "$dir/pt-images.desktop"
    grep -Fx 'Hidden=true' "$dir/pt-independent.desktop"
}

reject() {
    if "$@"; then
        echo "Unexpectedly accepted: $*" >&2
        exit 1
    fi
}

sandbox="$work/staged user"
prefix="$sandbox/.local"
config="$sandbox/.config/KDEPowerToys/kde-powertoys.conf"
manifest="$prefix/state/kde-powertoys/manifest.sha256"
archive="$prefix/$menus/pt-archive.desktop"
mkdir -p "${config%/*}" "$prefix/bin"
printf '[archive]\nenabled=false\n' > "$config"
echo 'unrelated user data' > "$prefix/bin/pt-independent"
case "$mode" in
    source)
        for dest in /usr /usr/local; do
            DESTDIR="$work/stage" cmake --install "$input" --prefix "$dest"
            check_payload "$work/stage$dest"
            check_activation "$work/stage$dest" "$dest" lib "\"$dest/bin/kde-powertoys\""
            rm -rf "$work/stage"
        done
        dest='/opt/KDE PowerToys 100%'
        DESTDIR="$work/stage" cmake --install "$input" --prefix "$dest"
        check_activation "$work/stage$dest" "$dest" share '"/opt/KDE PowerToys 100%%/bin/kde-powertoys"'
        install -m755 deploy.sh "$work/stage/kde-powertoys-user"
        native_lifecycle "$work/stage/kde-powertoys-user"
        installer=(bash deploy.sh --stage-only "$sandbox")
        deploy=("${installer[@]}" "$input")
        panel="\"$prefix/bin/kde-powertoys\""
        ;;
    native)
        check_payload "$input"
        check_activation "$input" /usr lib '"/usr/bin/kde-powertoys"'
        native_lifecycle "$input/bin/kde-powertoys-user"
        exit 0
        ;;
    prebuilt)
        mkdir "$work/bundle"
        tar -xzf "$input" -C "$work/bundle" --strip-components=1
        payload="$work/bundle/payload"
        check_payload "$payload"
        test ! -e "$payload/$runner"
        test -x "$work/bundle/deploy.sh"
        installer=("$work/bundle/install-prebuilt.sh" --stage-only "$sandbox")
        deploy=("${installer[@]}")
        panel=%h/.local/bin/kde-powertoys
        reject "${deploy[@]}" --apply-recommended
        mv "$payload/bin/pt-color" "$work/pt-color"
        reject "${deploy[@]}"
        mv "$work/pt-color" "$payload/bin/pt-color"
        desktop=share/applications/local.kde-powertoys.desktop
        mv "$payload/$desktop" "$work/valid.desktop"
        echo 'invalid desktop entry' > "$payload/$desktop"
        reject "${deploy[@]}"
        mv "$work/valid.desktop" "$payload/$desktop"
        mv "$payload/share/$unit" "$work/valid.service"
        printf '[Service]\nExecStart=/payload/bin/kde-powertoys --background\n' > "$payload/share/$unit"
        reject "${deploy[@]}"
        mv "$work/valid.service" "$payload/share/$unit"
        test ! -e "$prefix/bin/kde-powertoys"
        test ! -e "$manifest"
        obsolete=share/kde-powertoys/obsolete.txt
        echo 'old payload' > "$payload/$obsolete"
        cp "$payload/$obsolete" "$payload/$obsolete.edited"
        ;;
    *) echo "Unknown lifecycle mode: $mode" >&2; exit 2 ;;
esac

# An untracked, conflicting file must not be claimed by a first install.
echo 'personal tool' > "$prefix/bin/pt-search"
reject "${deploy[@]}"
grep -Fx 'personal tool' "$prefix/bin/pt-search"
test ! -e "$prefix/bin/kde-powertoys"
rm "$prefix/bin/pt-search"
"${deploy[@]}"
test -s "$manifest"
check_activation "$prefix" "$prefix" share "$panel"
test ! -e "$archive"
test -x "$archive.disabled"
test -x "$prefix/$menus/pt-images.desktop"
if [[ $mode == prebuilt ]]; then
    cmp "$payload/$obsolete" "$prefix/$obsolete"
    echo 'personal changes' > "$prefix/$obsolete.edited"
    rm "$payload/$obsolete" "$payload/$obsolete.edited"
fi

printf '[archive]\nenabled=true\n' > "$config"
"${deploy[@]}"
check_activation "$prefix" "$prefix" share "$panel"
test -x "$archive"
test ! -e "$archive.disabled"
if [[ $mode == prebuilt ]]; then
    test ! -e "$prefix/$obsolete"
    grep -Fx 'personal changes' "$prefix/$obsolete.edited"
fi

echo '// local edit' >> "$prefix/share/kde-powertoys/shelf/shake.js"
"${installer[@]}" --uninstall
test ! -e "$manifest"
test ! -e "$prefix/bin/kde-powertoys"
test ! -e "$prefix/bin/pt-search"
test ! -e "$prefix/share/$unit"
test ! -e "$prefix/$runner"
test ! -e "$archive"
grep -Fx '// local edit' "$prefix/share/kde-powertoys/shelf/shake.js"
grep -Fx 'unrelated user data' "$prefix/bin/pt-independent"
grep -Fx 'enabled=true' "$config"
test ! -e "$HOME/.local/bin/kde-powertoys"

# Recreate the pre-manifest layout left by both v0.3.2 installers. Include
# an edited script retained above, both states of a stale menu, and another
# disabled solely by its filename. The service enablement link is not ours.
state=${manifest%/*}
locale=share/kde-powertoys/locales/de.json
books=$menus/pt-books.desktop
images=$menus/pt-images.desktop
wants="$sandbox/.config/systemd/user/graphical-session.target.wants"
mkdir -p "$wants" "$prefix/${locale%/*}" "$prefix/${runner%/*}" "$prefix/share/systemd/user" "$prefix/$menus"
ln -s "$prefix/share/$unit" "$wants/powertoys-panel.service"
printf '[archive]\nenabled=false\n' > "$config"
echo 'old panel' > "$prefix/bin/kde-powertoys"
echo 'edited runner' > "$prefix/bin/pt-search"
chmod 755 "$prefix/bin/kde-powertoys" "$prefix/bin/pt-search"
echo 'custom panel unit' > "$prefix/share/$unit"
echo 'old activation' > "$prefix/$runner"
echo 'custom translation' > "$prefix/$locale"
echo 'old archive' > "$archive"
echo 'edited archive' > "$archive.disabled"
echo 'legacy disabled' > "$prefix/$books.disabled"
echo 'unrelated menu' > "$prefix/$menus/pt-independent.desktop"
reject "${installer[@]}" --uninstall
reject "${installer[@]}" --uninstall --backup-existing
reject "${deploy[@]}"
grep -Fx 'old archive' "$archive"

# Opt-in cannot follow a link (even a dangling alternate), skip a bad
# destination, or allow a bundle to extend the legacy replacement list.
ln -s "$work/missing" "$prefix/$images.disabled"
reject "${deploy[@]}" --backup-existing
test -L "$prefix/$images.disabled"
test ! -e "$work/missing"
rm "$prefix/$images.disabled"
mv "$prefix/${locale%/*}" "$work/catalogs"
ln -s "$work/catalogs" "$prefix/${locale%/*}"
reject "${deploy[@]}" --backup-existing
test -L "$prefix/${locale%/*}"
grep -Fx 'custom translation' "$work/catalogs/de.json"
rm "$prefix/${locale%/*}"
mv "$work/catalogs" "$prefix/${locale%/*}"
if [[ $mode == prebuilt ]]; then
    cp "$payload/bin/pt-search" "$payload/bin/pt-independent"
    reject "${deploy[@]}" --backup-existing
    grep -Fx 'unrelated user data' "$prefix/bin/pt-independent"
    rm "$payload/bin/pt-independent"
fi
test ! -e "$manifest"
test -z "$(find "$state" -name 'backup.*' -print -quit)"
grep -Fx 'old panel' "$prefix/bin/kde-powertoys"
grep -Fx 'custom panel unit' "$prefix/share/$unit"
grep -Fx 'edited archive' "$archive.disabled"

"${deploy[@]}" --backup-existing
backups=("$state"/backup.*)
test "${#backups[@]}" = 1
backup=${backups[0]}
test "$(stat -c %a "$backup")" = 700
test -x "$backup/bin/kde-powertoys"
grep -Fx 'old panel' "$backup/bin/kde-powertoys"
grep -Fx 'edited runner' "$backup/bin/pt-search"
grep -Fx 'custom panel unit' "$backup/share/$unit"
grep -Fx 'old activation' "$backup/$runner"
grep -Fx 'custom translation' "$backup/$locale"
grep -Fx '// local edit' "$backup/share/kde-powertoys/shelf/shake.js"
grep -Fx 'old archive' "$backup/$menus/pt-archive.desktop"
grep -Fx 'edited archive' "$backup/$menus/pt-archive.desktop.disabled"
grep -Fx 'legacy disabled' "$backup/$books.disabled"
test ! -e "$backup/bin/pt-independent"
test ! -e "$backup/$menus/pt-independent.desktop"
test -s "$manifest"
check_activation "$prefix" "$prefix" share "$panel"
cmp locales/de.json "$prefix/$locale"
test -x "$archive.disabled"
test ! -e "$archive"
test -x "$prefix/$books.disabled"
test ! -e "$prefix/$books"
test -x "$prefix/$images"
test "$(readlink "$wants/powertoys-panel.service")" = "$prefix/share/$unit"

# A managed edit is not legacy. Changing the setting must not silently
# remove an edited .disabled file, even if migration is requested again.
echo 'personal menu edit' >> "$archive.disabled"
printf '[archive]\nenabled=true\n' > "$config"
reject "${deploy[@]}" --backup-existing
reject "${deploy[@]}"
test ! -e "$archive"
"${installer[@]}" --uninstall
test ! -e "$manifest"
test ! -e "$prefix/bin/kde-powertoys"
grep -Fx 'personal menu edit' "$archive.disabled"
grep -Fx 'old panel' "$backup/bin/kde-powertoys"
grep -Fx 'edited archive' "$backup/$menus/pt-archive.desktop.disabled"
grep -Fx 'unrelated user data' "$prefix/bin/pt-independent"
grep -Fx 'unrelated menu' "$prefix/$menus/pt-independent.desktop"
grep -Fx 'enabled=true' "$config"
