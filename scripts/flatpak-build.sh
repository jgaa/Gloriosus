#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

mkdir -p build/flatpak
exec flatpak-builder --user --install --force-clean --disable-rofiles-fuse \
    --state-dir=build/flatpak/state \
    build/flatpak/app eu.lastviking.Gloriosus.yml
