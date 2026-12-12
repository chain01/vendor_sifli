#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run once in a synced SF57 tree. Check all repositories before editing.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
patches="$PWD/vendor/sifli/patches"
targets=()
files=()

prepare() {
    local repo=$1 file=$2
    if git -C "$repo" apply --reverse --check "$file" 2>/dev/null; then
        echo "Already applied: $repo / ${file##*/}"
        return
    fi
    git -C "$repo" apply --check "$file"
    targets+=("$repo")
    files+=("$file")
}

for file in 0001-writable-system-storage.patch 0002-libuv-brightness.patch \
            0003-sf57-file-paths.patch 0004-jidl-public-property-names.patch; do
    prepare frameworks/runtimes/feature "$patches/feature/$file"
done
prepare frameworks/system/utils/uv "$patches/uv/0001-uv-db-commit-status.patch"
if [[ $(uname -s) == Darwin ]]; then
    prepare apps "$patches/apps/0002-darwin-jidl-generator.patch"
fi
for ((i = 0; i < ${#files[@]}; i++)); do
    git -C "${targets[i]}" apply "${files[i]}"
    echo "Applied: ${targets[i]} / ${files[i]##*/}"
done
