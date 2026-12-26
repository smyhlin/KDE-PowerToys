#!/usr/bin/env bash
set -euo pipefail

check=$(realpath "$(dirname "$0")/check-release.sh")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
export HOME="$work" GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=CI GIT_AUTHOR_EMAIL=ci@example.invalid
export GIT_COMMITTER_NAME=$GIT_AUTHOR_NAME GIT_COMMITTER_EMAIL=$GIT_AUTHOR_EMAIL
git init -q
tree=$(git mktree </dev/null)
release=$(git commit-tree "$tree" -m release)
other=$(git commit-tree "$tree" -m unrelated)
git update-ref HEAD "$release"
git tag -a v1.0.0 -m release
git tag v2.0.0 "$other"

bash "$check" v1.0.0 "$release"
reject() {
    if bash "$check" "$@"; then
        echo "Accepted mismatched source for $1" >&2
        exit 1
    fi
}
reject v2.0.0 "$other"   # Dispatch checked out the branch instead of the tag.
reject v2.0.0 "$release" # Tag changed after the release commit was pinned.
reject v3.0.0 "$release" # No such tag.
git update-ref HEAD "$other"
bash "$check" v2.0.0 "$other"
