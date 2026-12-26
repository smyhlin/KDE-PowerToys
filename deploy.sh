#!/usr/bin/env bash
set -euo pipefail

fail() { printf 'KDE PowerToys: %s\n' "$*" >&2; exit 1; }
usage() {
    cat <<'USAGE'
Usage: ./install.sh [OPTIONS]
       ./install-prebuilt.sh [OPTIONS]
       bash deploy.sh [OPTIONS] BUILD [MODULE ...]
       bash deploy.sh --uninstall [--stage-only ABSOLUTE_HOME]
       kde-powertoys-user (--upgrade | --cleanup) [--stage-only ABSOLUTE_HOME]
Options: [--no-patches (default) | --apply-recommended] [--backup-existing]
         [--stage-only ABSOLUTE_HOME] [--uninstall]

Local installers deploy to ~/.local and enable the panel on first install.
An existing disabled panel stays disabled. Patches are opt-in.
--backup-existing is only for local installs without a manifest. Close running
tools first. Back up existing v0.3.2 files (including edits and disabled menus)
under ~/.local/state/kde-powertoys/backup.XXXXXXXX before replacing them.
To recover, uninstall the new version if installed, then review and restore
wanted files from the backup to the same relative paths under ~/.local.
After a live restore run systemctl --user daemon-reload and kbuildsycoca6.
Use systemctl --user enable --now powertoys-panel.service for autostart.
--uninstall stops the panel and removes unchanged, manifest-owned files only.
Native package users: run --upgrade after updating and --cleanup before removal.
Neither removal command reverts tweaks. If desired, run pt-patches --reset-all
first, review any conflicts, then remove the installation. Run as your user.
--stage-only uses an existing temporary home for any of the above operations;
it never manages a running session or applies patches.
USAGE
}

mode=install
input=build
location=
sandbox=
patches=
backup_existing=false
args=()
while (($#)); do
    case $1 in
        --source|--payload)
            [[ $input == build && -n ${2:-} ]] || fail 'Specify one source or payload directory.'
            input=${1#--}; location=$2; shift ;;
        --stage-only)
            [[ -z $sandbox && ${2:-} == /* && -d $2 ]] || fail 'Expected an existing absolute sandbox directory.'
            sandbox=$(realpath -e -- "$2"); shift ;;
        --backup-existing) backup_existing=true ;;
        --uninstall|--upgrade|--cleanup)
            [[ $mode == install ]] || fail 'Specify just one lifecycle operation.'
            mode=${1#--} ;;
        --no-patches|--apply-recommended)
            [[ -z $patches || $patches == "$1" ]] || fail 'Conflicting patch options.'
            patches=$1 ;;
        -h|--help) usage; exit 0 ;;
        -*) fail "Unknown option: $1" ;;
        *) args+=("$1") ;;
    esac
    shift
done
if [[ $mode == upgrade || $mode == cleanup ]]; then
    [[ $input == build ]] || fail 'Use kde-powertoys-user for native package operations.'
elif [[ ${0##*/} == kde-powertoys-user ]]; then
    fail 'Specify --upgrade or --cleanup for the native package.'
fi
if [[ $backup_existing == true && $mode != install ]]; then
    fail '--backup-existing is only for a local installation without a manifest.'
fi
if [[ $mode == install && $input == build ]]; then
    ((${#args[@]})) || { usage >&2; exit 2; }
    location=${args[0]}
    args=("${args[@]:1}")
elif ((${#args[@]})); then
    fail "Unexpected argument: ${args[0]}"
fi
if [[ $patches == --apply-recommended && ( -n $sandbox || $mode != install ) ]]; then
    fail 'Patches can only be requested during a live local install.'
fi
if [[ -n $sandbox ]]; then
    [[ $sandbox != / && $sandbox != "$(realpath -e -- "$HOME")" && -O $sandbox ]] || fail 'Use a private temporary directory, not your home.'
    export HOME="$sandbox" XDG_CONFIG_HOME="$sandbox/.config" XDG_DATA_HOME="$sandbox/.local/share"
    export XDG_CACHE_HOME="$sandbox/.cache" XDG_STATE_HOME="$sandbox/.local/state" XDG_CONFIG_DIRS="$sandbox/.config"
    unset DBUS_SESSION_BUS_ADDRESS DISPLAY WAYLAND_DISPLAY XDG_RUNTIME_DIR
    [[ ! -L $XDG_CONFIG_HOME && ! -L $XDG_CONFIG_HOME/KDEPowerToys && ! -L $XDG_CONFIG_HOME/KDEPowerToys/kde-powertoys.conf ]] || fail 'Linked sandbox configuration is unsafe.'
elif ((EUID == 0)); then
    fail 'Run this command as the Plasma user, not as root.'
fi
[[ $HOME == /* && $HOME != / && $HOME != *[$'\n\r']* ]] || fail 'Expected an absolute user home.'
prefix=$HOME/.local
state=$prefix/state/kde-powertoys
manifest=$state/manifest.sha256
unit=powertoys-panel.service
service=share/systemd/user/$unit
runner=share/dbus-1/services/org.kde.runners.ptsearch.service
menus=share/kio/servicemenus
menu_ids=(archive books files images locksmith rename video)
bin=$prefix/bin
if [[ $mode == upgrade || $mode == cleanup ]]; then bin=/usr/bin; fi

required=(flock cmp)
if [[ $mode == install ]]; then
    required+=(rsync desktop-file-validate kreadconfig6 ldd find sort sha256sum)
    if [[ $input != payload ]]; then required+=(cmake); fi
    if [[ $input == source ]]; then required+=(ninja g++); fi
    if [[ -z $sandbox ]]; then
        required+=(kwriteconfig6 notify-send wl-paste wl-copy spectacle tesseract ffmpeg ffprobe bsdtar qrencode)
    fi
    if [[ $patches == --apply-recommended ]]; then required+=(ark balooctl6 dconf gsettings); fi
elif [[ $mode == uninstall ]]; then
    required+=(sha256sum)
fi
if [[ -z $sandbox ]]; then required+=(systemctl qdbus6 dbus-send kbuildsycoca6); fi
missing=()
for cmd in "${required[@]}"; do
    command -v "$cmd" >/dev/null || missing+=("$cmd")
done
((${#missing[@]} == 0)) || fail "Missing required tools: ${missing[*]}. Install the dependencies listed in README.md."
if [[ $patches == --apply-recommended ]]; then
    [[ -x /usr/bin/ark && -r /usr/share/applications/org.kde.ark.desktop ]] || fail 'Recommended patches require the system Ark application.'
fi

# Never follow an existing link out of the destination, including one in a
# parent directory. Inspect the leaf separately: edited obsolete files stay.
check_parents() {
    local dir=${1%/*}
    [[ $dir == /* && /$dir/ != */../* ]] || fail "Unsafe destination directory: $dir"
    while [[ $dir != / && $dir != "$HOME" ]]; do
        [[ ! -L $dir && ( ! -e $dir || -d $dir ) ]] || fail "Unsafe destination directory: $dir"
        dir=${dir%/*}
        [[ -n $dir ]] || break
    done
}
check_parents "$manifest"
mkdir -p -- "$state"
exec 9<"$state"
flock -w 30 9 || fail 'Another deployment is running.'
stage=$(mktemp -d "$state/.deploy.XXXXXXXX")
trap 'rm -rf -- "$stage"; flock -u 9' EXIT

bus() { qdbus6 org.freedesktop.DBus /org/freedesktop/DBus "org.freedesktop.DBus.$1" "${@:2}"; }
if [[ -z $sandbox ]]; then
    systemctl --user show-environment >/dev/null || fail 'Cannot reach the systemd user manager.'
    bus ListNames >/dev/null || fail 'Cannot reach the session bus.'
    fragment=$(systemctl --user show "$unit" -p FragmentPath --value)
    expected=$prefix/$service
    if [[ $bin == /usr/bin ]]; then expected=/usr/lib/systemd/user/$unit; fi
    [[ -z $fragment || $fragment == "$expected" ]] || fail "Another installation controls $unit: $fragment"
fi

# Never execute a replacement supplied by the user while uninstalling.
declare -A obsolete=()
can_invoke() {
    [[ -x $bin/$1 && ! -L $bin/$1 && ( $mode != uninstall || ${obsolete[bin/$1]+owned} ) ]]
}
# Use the helper protocols and the actual D-Bus owner, not a command-line
# substring that can match unrelated processes in the user's session.
stop_helpers() {
    local pid exe
    if [[ $(bus NameHasOwner local.kdePowerToys.Shelf) == true ]] && can_invoke pt-shelf; then "$bin/pt-shelf" --stop-watch; fi
    if [[ $(bus NameHasOwner local.kde-powertoys.pt-paste) == true ]] && can_invoke pt-paste; then "$bin/pt-paste" --quit; fi
    if [[ $(bus NameHasOwner org.kde.runners.ptsearch) == true ]]; then
        pid=$(bus GetConnectionUnixProcessID org.kde.runners.ptsearch)
        [[ $pid =~ ^[1-9][0-9]*$ ]] || fail 'Invalid KRunner process ID.'
        exe=$(readlink "/proc/$pid/exe") || return 0
        if [[ $exe == "$bin/pt-search" || $exe == "$bin/pt-search (deleted)" ]]; then kill -TERM "$pid"; fi
    fi
}
stop_panel() {
    if [[ -n $fragment ]]; then systemctl --user disable --now "$unit"; fi
    if systemctl --user is-active --quiet kde-powertoys.service; then systemctl --user stop kde-powertoys.service; fi
    if [[ $(bus NameHasOwner local.kde-powertoys) == true ]] && can_invoke kde-powertoys; then "$bin/kde-powertoys" --quit; fi
    stop_helpers
}
refresh_session() {
    systemctl --user daemon-reload
    bus ReloadConfig >/dev/null
    kbuildsycoca6
    if [[ -d $prefix/share/icons/hicolor && $bin != /usr/bin ]] && command -v gtk-update-icon-cache >/dev/null; then
        gtk-update-icon-cache -q -t -f "$prefix/share/icons/hicolor" || printf 'Could not refresh the icon cache.\n' >&2
    fi
    dbus-send --session --type=signal /KIconLoader org.kde.KIconLoader.iconChanged int32:0
}

if [[ $mode == upgrade || $mode == cleanup ]]; then
    if [[ $mode == cleanup ]]; then
        if [[ -z $sandbox ]]; then stop_panel; fi
        # These are the only user overrides written by the system-wide panel.
        printf '[Desktop Entry]\nType=Service\nHidden=true\n' > "$stage/hidden"
        for id in "${menu_ids[@]}"; do
            file=${XDG_DATA_HOME:-$prefix/share}/kio/servicemenus/pt-$id.desktop
            check_parents "$file"
            if [[ -f $file && ! -L $file ]] && cmp -s "$stage/hidden" "$file"; then rm -- "$file"; fi
        done
    elif [[ -z $sandbox ]]; then
        stop_helpers
    fi
    if [[ -z $sandbox ]]; then
        refresh_session
        if [[ $mode == upgrade ]]; then systemctl --user try-restart "$unit"; fi
    fi
    exit 0
fi

# Only names in the project's install namespaces may enter a manifest or
# participate in pruning. No absolute paths, dot components or shell syntax.
check_path() {
    local rel=$1
    [[ $rel =~ ^([[:alnum:]_+-][[:alnum:]_.+-]*/)*[[:alnum:]_+-][[:alnum:]_.+-]*$ ]] || fail "Unsafe relative path: $rel"
    case $rel in
        bin/kde-powertoys|bin/pt-*|lib/pt-*/*|share/kde-powertoys/*|\
        share/applications/local.kde-powertoys.desktop|share/applications/pt-*.desktop|\
        share/icons/hicolor/*/apps/powertoys.svg|share/krunner/dbusplugins/plasma-runner-ptsearch.desktop|\
        "$menus"/pt-*.desktop|"$menus"/pt-*.desktop.disabled|"$runner"|"$service") ;;
        *) fail "Not a KDE PowerToys installation path: $rel" ;;
    esac
    check_parents "$prefix/$rel"
}
other_menu() {
    if [[ $1 == *.disabled ]]; then alternate=${1%.disabled}; else alternate=$1.disabled; fi
}
declare -A previous=() incoming=() legacy=()
backup_files=()
[[ ! -L $manifest && ( ! -e $manifest || -f $manifest ) ]] || fail "Unsafe manifest: $manifest"
if [[ -f $manifest ]]; then
    [[ $backup_existing == false ]] || fail "Already managed by $manifest. Omit --backup-existing; review any edited files individually."
    while IFS= read -r line || [[ -n $line ]]; do
        [[ $line =~ ^([0-9a-f]{64})'  '(.+)$ ]] || fail "Invalid manifest: $manifest"
        digest=${BASH_REMATCH[1]}; rel=${BASH_REMATCH[2]}
        check_path "$rel"
        # The panel toggles a menu by renaming it, without rewriting its bytes.
        if [[ $rel == "$menus/"* && ! -e $prefix/$rel && ! -L $prefix/$rel ]]; then
            other_menu "$rel"
            if [[ -f $prefix/$alternate && ! -L $prefix/$alternate ]]; then rel=$alternate; fi
        fi
        [[ ! ${previous[$rel]+present} ]] || fail "Duplicate manifest entry: $rel"
        previous[$rel]=$digest
    done < "$manifest"
elif [[ $mode == uninstall ]]; then
    fail "No installation manifest at $manifest. Inspect legacy files manually; nothing was removed."
fi

# Only adopt a legacy file when the new payload targets that exact path
# (or the other state of the same menu). Never sweep a directory or pt-*.
inspect_destination() {
    local rel=$1 file=$prefix/$1
    [[ ! -L $file && ( ! -e $file || -f $file ) ]] || fail "Unsafe destination: $file"
    actual=
    [[ -f $file ]] || return 0
    actual=$(sha256sum < "$file")
    actual=${actual%% *}
    if [[ $backup_existing == true && ${legacy[$rel]+known} ]]; then
        backup_files+=("$rel")
        previous[$rel]=$actual
    fi
}
conflict() {
    if [[ ! -e $manifest && ${legacy[$1]+known} ]]; then
        fail "Untracked file: $prefix/$1. Move it aside or retry with --backup-existing to back up and replace existing v0.3.2 files."
    fi
    fail "Edited or untracked file; move it aside and retry: $prefix/$1"
}

root=$stage/root
changed=()
if [[ $mode == install ]]; then
    if [[ $input == payload ]]; then
        [[ -d $location && ! -L $location ]] || fail "Missing payload: $location"
        cp -a -- "$location" "$root"
    else
        if [[ $input == source ]]; then
            cd "$location"
            location=build/dev
            if [[ -n $sandbox ]]; then location=$stage/build; fi
            cmake --preset dev -B "$location"
            cmake --build "$location" --parallel 4
        fi
        DESTDIR="$stage" cmake --install "$location" --prefix "$prefix"
        root=$stage$prefix
    fi
    [[ -d $root ]] || fail 'The installer produced no payload.'
    special=$(find "$root" ! -type f ! -type d -print -quit)
    [[ -z $special ]] || fail "Unexpected link or special file: $special"

    # Keep the migration list fixed to v0.3.2, independent of build arguments
    # and of any additional files present in a newer bundle.
    legacy_modules=(shelf paste look dolphin archive layouts search images video books files live patches typos ghost color rename locksmith)
    legacy_integrations=("$service" share/applications/{local.kde-powertoys,pt-dolphin-enhanced,pt-gwenview-enhanced}.desktop
        share/krunner/dbusplugins/plasma-runner-ptsearch.desktop lib/pt-patches/libpt-ark-dnd.so
        lib/pt-dolphin/generic/libpt-dolphin-hooks.so share/icons/hicolor/scalable/apps/powertoys.svg
        share/kde-powertoys/shelf/shake.js)
    for rel in bin/kde-powertoys "${legacy_modules[@]/#/bin/pt-}" "${legacy_integrations[@]}" "$runner" \
               share/kde-powertoys/locales/{az,be,cs,da,de,es,et,fi,fr,hy,id,it,ja,ka,kk,ko,lt,lv,nb,nl,pl,pt,ro,sv,tr,vi,zh_CN,zh_TW}.json \
               "$menus"/pt-{archive,books,files,images,locksmith,rename,video}.desktop{,.disabled}; do
        legacy[$rel]=1
    done
    modules=("${legacy_modules[@]}")
    if ((${#args[@]})); then modules=("${args[@]}"); fi
    for id in "${modules[@]}"; do
        [[ $id =~ ^[a-z0-9_-]+$ && -f $root/bin/pt-$id && -x $root/bin/pt-$id ]] || fail "Missing executable: pt-$id"
    done
    [[ -x $root/bin/kde-powertoys && -f $root/bin/kde-powertoys ]] || fail 'Missing executable: kde-powertoys'
    for rel in "${legacy_integrations[@]}"; do
        [[ -f $root/$rel && -s $root/$rel ]] || fail "Missing integration: $rel"
    done
    desktop-file-validate "$root"/share/applications/*.desktop
    if ! LC_ALL=C ldd "$root"/bin/* "$root"/lib/pt-patches/*.so "$root"/lib/pt-dolphin/generic/*.so > "$stage/ldd" 2>&1 || grep -Eq 'not found|not a dynamic executable' "$stage/ldd"; then
        grep -E '(^/.*:$|not found|not a dynamic executable|error)' "$stage/ldd" >&2 || true
        fail 'Incompatible binaries or missing shared libraries; install the matching distribution dependencies.'
    fi
    escaped=${prefix//\\/\\\\}
    escaped=${escaped//\"/\\\"}
    if [[ $input == payload ]]; then
        exec_path=%h/.local/bin/kde-powertoys
        mkdir -p "$root/${runner%/*}"
        printf '[D-BUS Service]\nName=org.kde.runners.ptsearch\nExec="%s/bin/pt-search" --runner\n' "$escaped" > "$root/$runner"
    else
        exec_path=${escaped//%/%%}
        exec_path=${exec_path//\$/\$\$}
        exec_path="\"$exec_path/bin/kde-powertoys\""
    fi
    [[ $(grep '^ExecStart=' "$root/$service") == "ExecStart=$exec_path --background" ]] || fail 'Incorrect panel service executable.'
    grep -Fxq 'BusName=local.kde-powertoys' "$root/$service" || fail 'Incorrect panel service name.'
    [[ $(grep '^Exec=' "$root/$runner") == "Exec=\"$escaped/bin/pt-search\" --runner" ]] || fail 'Incorrect runner service executable.'
    grep -Fxq 'Name=org.kde.runners.ptsearch' "$root/$runner" || fail 'Incorrect runner service name.'
    for id in "${menu_ids[@]}"; do
        rel=$menus/pt-$id.desktop
        entry=$root/$rel
        [[ -f $entry && -x $entry && ! -e $entry.disabled ]] && grep -Fxq 'Type=Service' "$entry" && grep -Eq "^Exec=pt-$id( |$)" "$entry" || fail "Invalid service menu: $rel"
        check_parents "$prefix/$rel"
        default=true
        if [[ ! -L $prefix/$rel.disabled && -f $prefix/$rel.disabled && ! -e $prefix/$rel ]]; then default=false; fi
        enabled=$(kreadconfig6 --file KDEPowerToys/kde-powertoys.conf --group "$id" --key enabled --default "$default")
        if [[ ${enabled,,} == false || $enabled == 0 ]]; then mv -- "$entry" "$entry.disabled"; rel+=.disabled; fi
        other_menu "$rel"
        if [[ ! ${previous[$alternate]+present} && ( -e $prefix/$alternate || -L $prefix/$alternate ) ]]; then
            inspect_destination "$alternate"
            [[ ${previous[$alternate]+present} ]] || conflict "$alternate"
        fi
    done

    (cd "$root" && find . -type f -printf '%P\0' | sort -z) > "$stage/files"
    mapfile -d '' -t files < "$stage/files"
    for rel in "${files[@]}"; do check_path "$rel"; done
    (cd "$root" && sha256sum -- "${files[@]}") > "$stage/manifest"
    # Reject all conflicts before touching the existing files. An identical
    # legacy installation can be adopted even if it predates the manifest.
    while read -r digest rel; do
        incoming[$rel]=$digest
        inspect_destination "$rel"
        if [[ -n $actual ]]; then
            if [[ $actual == "$digest" && ( ! -x $root/$rel || -x $prefix/$rel ) ]]; then continue; fi
            [[ $actual == "${previous[$rel]:-}" ]] || conflict "$rel"
        fi
        changed+=("$rel")
    done < "$stage/manifest"
fi
for rel in "${!previous[@]}"; do
    [[ ! ${incoming[$rel]+present} ]] || continue
    file=$prefix/$rel
    [[ -e $file || -L $file ]] || continue
    if [[ -f $file && ! -L $file ]] && sha256sum --status -c - <<<"${previous[$rel]}  $file"; then
        obsolete[$rel]=1
    else
        if [[ $rel == "$menus/"* ]]; then
            other_menu "$rel"
            [[ ! ${incoming[$alternate]+present} ]] || fail "Edited menu conflicts with the new state: $file"
        fi
        printf 'Preserving modified file: %s\n' "$file" >&2
    fi
done
if ((${#backup_files[@]})); then
    backup=$(mktemp -d "$state/backup.XXXXXXXX")
    printf 'Backing up existing files to %s\n' "$backup"
    (cd "$prefix" && cp -a --parents -- "${backup_files[@]}" "$backup/") ||
        fail "Backup incomplete: $backup. No installation files were replaced."
    for rel in "${backup_files[@]}"; do
        check_parents "$prefix/$rel"
        [[ ! -L $prefix/$rel && ! -L $backup/$rel ]] && cmp -s "$prefix/$rel" "$backup/$rel" ||
            fail "Could not verify backup of $rel. No installation files were replaced."
    done
    printf 'Backup complete: %s\n' "$backup"
    printf 'To recover, uninstall the new version if installed, then review and restore wanted files to the same relative paths under %s.\n' "$prefix"
    if [[ -z $sandbox ]]; then
        printf '%s\n' 'After restoring, run systemctl --user daemon-reload and kbuildsycoca6. For autostart: systemctl --user enable --now powertoys-panel.service'
    fi
fi
if [[ $mode == uninstall && -z $sandbox ]]; then stop_panel; fi
if ((${#changed[@]})); then
    # Contents have already been compared; don't have rsync hash them again.
    printf '%s\0' "${changed[@]}" | rsync -Ip --delay-updates --no-implied-dirs --from0 --files-from=- "$root/" "$prefix/"
fi
for rel in "${!obsolete[@]}"; do
    file=$prefix/$rel
    check_parents "$file"
    [[ -e $file || -L $file ]] || continue
    if [[ -f $file && ! -L $file ]] && sha256sum --status -c - <<<"${previous[$rel]}  $file"; then
        rm -- "$file"
        printf 'Removed %s\n' "$file"
    else
        printf 'Preserving file changed during deployment: %s\n' "$file" >&2
    fi
done
if [[ $mode == uninstall ]]; then
    rm -- "$manifest"
    if [[ -z $sandbox ]]; then refresh_session; fi
    echo 'Local installation removed. User settings and patches were retained.'
    exit 0
fi
mv -fT -- "$stage/manifest" "$manifest"
if [[ -n $sandbox ]]; then
    printf 'Staged KDE PowerToys in %s\n' "$prefix"
    exit 0
fi

if [[ -z $fragment ]] || ((${#changed[@]} || ${#obsolete[@]})); then
    refresh_session
    stop_helpers
fi
if [[ -z $fragment ]]; then systemctl --user enable "$unit"; fi
running=true
if systemctl --user is-active --quiet "$unit"; then
    if ((${#changed[@]} || ${#obsolete[@]})); then systemctl --user restart "$unit"; fi
elif systemctl --user is-enabled --quiet "$unit"; then
    if systemctl --user is-active --quiet kde-powertoys.service; then systemctl --user stop kde-powertoys.service; fi
    if [[ $(bus NameHasOwner local.kde-powertoys) == true ]]; then
        "$bin/kde-powertoys" --quit
        for _ in {1..30}; do
            [[ $(bus NameHasOwner local.kde-powertoys) == true ]] || break
            sleep 0.1
        done
    fi
    systemctl --user start "$unit"
else
    running=false
    printf 'Panel left disabled. To enable it: systemctl --user enable --now %s\n' "$unit"
fi
if [[ $running == true ]]; then
    systemctl --user is-active "$unit"
    printf 'KDE PowerToys is running via %s.\n' "$unit"
fi
if [[ $patches == --apply-recommended ]]; then
    "$bin/pt-patches" --apply-recommended
fi
if [[ :$PATH: != *":$bin:"* ]]; then printf 'Add %s to your session PATH for desktop and Dolphin actions.\n' "$bin"; fi
