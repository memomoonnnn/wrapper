#!/usr/bin/env bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
QEMU_DIR="${REPO_DIR}/qemu"
DATA_IMG="${QEMU_DIR}/data.img"
# Never package an existing guest disk or the developer's login data.
if [[ -e "$DATA_IMG" || -L "$DATA_IMG" ]]; then
    echo "[mkdata] refusing to overwrite data.img" >&2
    exit 1
fi

if ! command -v mke2fs >/dev/null 2>&1; then
    echo "[mkdata] mke2fs not found (install e2fsprogs)" >&2
    exit 1
fi

echo "[mkdata] creating blank 64MB ext4 data disk"
EMPTY_ROOT="$(mktemp -d)"
trap 'rm -rf "$EMPTY_ROOT"' EXIT
mkdir -p "$EMPTY_ROOT/data/com.apple.android.music"
truncate -s 64M "$DATA_IMG"
mke2fs -q -t ext4 -d "$EMPTY_ROOT" -F "$DATA_IMG"
echo "[mkdata] done: ${DATA_IMG}"
