#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

build_dir="$PWD/build/flatpak"
app_id=eu.lastviking.Gloriosus
bundle="$build_dir/$app_id.flatpak"

mkdir -p "$build_dir"
flatpak-builder --force-clean --disable-rofiles-fuse \
    --state-dir="$build_dir/state" --repo="$build_dir/repo" \
    "$build_dir/app" "$app_id.yml"

flatpak build-bundle "$build_dir/repo" "$bundle" "$app_id" master
printf '%s\n' "$bundle"
