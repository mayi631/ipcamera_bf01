#!/bin/bash

set -e

CURRENT_PATH=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SDK_PATH=$(CDPATH= cd -- "$CURRENT_PATH/.." && pwd)
ACTION=${1-}
BOARD=${2:-cv1815ja_bf01_spinand}
APP_INSTALL_DIR="$CURRENT_PATH/install"
DATA_DIR="$SDK_PATH/install/soc_$BOARD/data"

case "$ACTION" in
	pack_data|pack_rootfs) ;;
	*) echo "Usage: $0 {pack_data|pack_rootfs} [board]" >&2; exit 2 ;;
esac

if [ "$BOARD" != cv1815ja_bf01_spinand ]; then
	echo "Unsupported BF01 board: $BOARD" >&2
	exit 2
fi

if [ ! -x "$APP_INSTALL_DIR/ipcamera" ]; then
	echo "Missing installed IPCamera at $APP_INSTALL_DIR/ipcamera; run make ipcamera install first." >&2
	exit 1
fi

if [ "$ACTION" = pack_data ]; then
	mkdir -p "$DATA_DIR"
fi

cd "$SDK_PATH"
source build/envsetup_soc.sh
defconfig "$BOARD"
pack_rootfs
if [ "$ACTION" = pack_data ]; then
	pack_data
fi
pack_upgrade
