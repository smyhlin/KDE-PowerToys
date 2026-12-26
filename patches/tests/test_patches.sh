#!/usr/bin/env bash
# Usage: bash patches/tests/test_patches.sh /absolute/path/to/pt-patches
set -euo pipefail

if [[ $# != 1 || $1 != /* || ! -f $1 || ! -x $1 ]]; then
    printf 'Usage: %s /absolute/path/to/pt-patches\n' "$0" >&2
    exit 2
fi
binary=$1
root=$(mktemp -d /tmp/pt-patches.XXXXXXXX)
trap 'rm -rf -- "$root"' EXIT
trap 'printf "Failed at line %s: %s\n" "$LINENO" "$BASH_COMMAND" >&2' ERR

# Expose only the real KConfig utilities. Reload commands must fail without
# reaching the user's session or modifying any configuration outside the test.
mkdir "$root/bin"
for tool in jq kreadconfig6 kwriteconfig6; do
    path=$(type -P "$tool") || { printf 'Missing dependency: %s\n' "$tool" >&2; exit 1; }
    if [[ $tool != jq ]]; then
        ln -s "$(realpath "$path")" "$root/bin/$tool"
    fi
done

new_home() {
    printf 'Testing %s\n' "$1"
    home=$root/$1
    config=$home/.config
    wrapper=$home/.local/bin/ark
    desktop=$home/.local/share/applications/org.kde.ark.desktop
    mkdir -p "$config" "$home/run"
    chmod 700 "$home/run"
    isolated=(env -i HOME="$home" PATH="$root/bin" XDG_CONFIG_HOME="$config"
              XDG_CONFIG_DIRS="$home" XDG_DATA_HOME="$home/.local/share"
              XDG_RUNTIME_DIR="$home/run" DBUS_SESSION_BUS_ADDRESS="unix:path=$home/absent")
}

cli() {
    local expected=$1 actual=0
    shift
    timeout 20s "${isolated[@]}" "$binary" --lang en "$@" >"$home/out" 2>"$home/err" || actual=$?
    if (( actual != expected )); then
        printf 'pt-patches %s: expected exit %s, got %s\n' "$*" "$expected" "$actual" >&2
        cat "$home/err" >&2
        exit 1
    fi
}

check_status() {
    cli 0 --status
    jq -e --arg id "$1" --argjson applied "$2" '
        [.[] | select(.id == $id)] | length == 1 and
        .[0].applied == $applied and .[0].partial == ($applied | not) and .[0].error == ""
    ' "$home/out" >/dev/null || {
        printf 'Unexpected status for %s:\n' "$1" >&2
        cat "$home/out" >&2
        exit 1
    }
}

check_key() {
    local value
    value=$("${isolated[@]}" kreadconfig6 --file "$config/$1" --group "$2" --key "$3" --default '<missing>')
    if [[ $value != "$4" ]]; then
        printf '%s [%s] %s: expected %q, got %q\n' "$1" "$2" "$3" "$4" "$value" >&2
        exit 1
    fi
}

new_home missing_empty_and_changed_keys
printf '[General]\nclipboardGroup=\n' >"$config/spectaclerc"
cli 0 --apply spectacle_instant
cli 0 --apply spectacle_instant
check_key spectaclerc General autoSaveImage true
"${isolated[@]}" kwriteconfig6 --file "$config/spectaclerc" --group General --key autoSaveImage false
check_status spectacle_instant false
cli 0 --reset-all
check_key spectaclerc General clipboardGroup ''
check_key spectaclerc General autoSaveImage false
check_key spectaclerc GuiConfig quitAfterSaveCopyExport '<missing>'

new_home unmanaged_files_are_untouched
mkdir -p "${wrapper%/*}" "${desktop%/*}"
printf '# Managed by KDE PowerToys (ark_dnd)\nExec=%s' "$wrapper" >"$home/original"
cp "$home/original" "$wrapper"
cp "$home/original" "$desktop"
cli 0 --reset-all
cmp "$home/original" "$wrapper"
cmp "$home/original" "$desktop"

if [[ -f /usr/share/applications/org.kde.ark.desktop ]]; then
    new_home ark_round_trip
    mkdir -p "${wrapper%/*}" "${desktop%/*}" "$home/.local/lib/pt-patches"
    printf 'private\0data' >"$home/original"
    for file in "$wrapper" "$desktop"; do
        cp "$home/original" "$file"
        chmod 700 "$file"
    done
    touch "$home/.local/lib/pt-patches/libpt-ark-dnd.so"
    cli 3 --apply ark_dnd
    check_status ark_dnd true
    cli 3 --revert ark_dnd
    for file in "$wrapper" "$desktop"; do
        cmp "$home/original" "$file"
        [[ $(stat -c %a "$file") == 700 ]]
    done
else
    printf 'Skipping Ark round trip: system desktop entry not installed\n'
fi

# The second file is readable during staging but fails at commit time.
if (( EUID != 0 )); then
    new_home rollback_after_second_file_fails
    first=$config/electron-flags.conf
    second=$config/code-flags.conf
    printf '%s' --user-flag >"$first"
    printf '%s' --code-flag >"$second"
    chmod 600 "$first"
    chmod 400 "$second"
    cli 2 --apply electron_wayland
    grep -Fq "Read-only file: $second" "$home/err"
    printf '%s' --user-flag | cmp - "$first"
    printf '%s' --code-flag | cmp - "$second"
    [[ ! -e $config/chromium-flags.conf ]]
else
    printf 'Skipping read-only rollback: requires a non-root user\n'
fi

new_home partial_electron_and_later_edits
flags=$config/electron-flags.conf
printf '%s\n' --mine >"$flags"
cli 0 --apply electron_wayland
printf '%s\n' --later >>"$flags"
rm "$config/chromium-flags.conf"
check_status electron_wayland false
cli 0 --revert electron_wayland
printf '%s\n' --mine --later | cmp - "$flags"
[[ ! -e $config/code-flags.conf ]]

new_home baloo_merge_and_reload_failure
printf '[General]\nexclude filters=mine,build,.git\n' >"$config/baloofilerc"
cli 3 --apply tame_baloo
grep -Fq 'Live reload failed' "$home/err"
check_status tame_baloo true
sed -i 's/mine,/mine,later,/' "$config/baloofilerc"
cli 3 --reset-all
check_key baloofilerc General 'exclude filters' 'mine,later,build,.git'
