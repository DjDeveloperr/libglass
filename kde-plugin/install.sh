#!/usr/bin/env bash
# Build and install the KDE Plasma 6 `libglass` Liquid Glass suite.
# Usage:
#   ./install.sh              # Build + install into /usr (requires sudo)
#   ./install.sh --build-only # Configure and build into ./build only
#   ./install.sh --apply      # Build + install + apply KDE Glass DE config

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/build"
BUILD_ONLY=0
DO_APPLY=0

for arg in "$@"; do
  case "$arg" in
    --build-only) BUILD_ONLY=1 ;;
    --apply)      DO_APPLY=1 ;;
    *) echo "Unknown argument: $arg" >&2; exit 1 ;;
  esac
done

cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr

cmake --build "$BUILD_DIR" -j"$(nproc)"

if [[ "$BUILD_ONLY" -eq 1 ]]; then
  echo "Build succeeded in $BUILD_DIR"
  exit 0
fi

sudo cmake --install "$BUILD_DIR"

if [[ "$DO_APPLY" -eq 1 ]]; then
  "$SCRIPT_DIR/libglass-kde-apply" apply
fi

echo "Installed KDE Plasma 6 libglass suite."
