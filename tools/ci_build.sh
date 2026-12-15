#!/usr/bin/env bash
# Build the firmware inside the pinned ESP-IDF container, exactly as CI does.
#   tools/ci_build.sh [image]        (default espressif/idf:v5.5.6)
# Run from the repository root, with submodules checked out. Writes build/,
# including build/size.txt and build/THIRD_PARTY_LICENSES.txt. The build fails if the app exceeds 85% of a slot.
set -euo pipefail
IMAGE="${1:-espressif/idf:v5.5.6}"
cd "$(dirname "$0")/.."
docker run --rm \
  -v "$PWD:/project" -w /project \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  "$IMAGE" \
  bash -c '
    set -euo pipefail
    git config --global --add safe.directory "*"
    . "$IDF_PATH/export.sh" >/dev/null
    rm -rf build sdkconfig
    idf.py set-target esp32s3
    idf.py build
    idf.py size | sed -n "/Memory Type Usage Summary/,\$p" > build/size.txt
    python tools/collect_licenses.py build/THIRD_PARTY_LICENSES.txt
    # The image runs as root (IDF component manager writes under /opt/esp);
    # give the outputs back to the calling user.
    chown -R "$HOST_UID:$HOST_GID" build sdkconfig dependencies.lock 2>/dev/null || true
  '
