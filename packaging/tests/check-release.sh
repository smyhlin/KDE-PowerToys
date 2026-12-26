#!/usr/bin/env bash
set -euo pipefail

tag=${1:?expected a release tag}
expected=${2:?expected a pinned commit}
# GitHub's container jobs mount the checkout under a different UID.
checkout=(git -c "safe.directory=$(pwd -P)")
head=$("${checkout[@]}" rev-parse --verify HEAD)
tagged=$("${checkout[@]}" rev-parse --verify "refs/tags/${tag}^{commit}")
if [[ $head != "$expected" || $tagged != "$expected" ]]; then
    printf 'Release source mismatch: expected %s, HEAD %s, %s points to %s\n' \
        "$expected" "$head" "$tag" "$tagged" >&2
    exit 1
fi
