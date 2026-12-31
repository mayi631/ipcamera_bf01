#!/bin/sh

set -eu
umask 077
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -f "$SCRIPT_DIR/ipcamera" ]; then
    SOURCE=$SCRIPT_DIR
    RESOURCE=$SCRIPT_DIR
else
    SOURCE="$SCRIPT_DIR/../install"
    RESOURCE="$SCRIPT_DIR/../resource/preview"
fi
usage()
{
    echo 'Usage: install-preview.sh ROOTFS [--boot off|sta|ap] [--ap-config PRIVATE_FILE]' >&2
    exit 1
}
[ "$#" -ge 1 ] || usage
ROOTFS=$1
shift
BOOT_MODE=off
AP_CONFIG=
while [ "$#" -gt 0 ]; do
    [ "$#" -ge 2 ] || usage
    case "$1" in
        --boot) BOOT_MODE=$2 ;;
        --ap-config) AP_CONFIG=$2 ;;
        *) usage ;;
    esac
    shift 2
done
case "$BOOT_MODE" in off|sta|ap) ;; *) usage ;; esac
[ -d "$ROOTFS/etc/init.d" ] || { echo 'Target must be an existing staged rootfs' >&2; exit 1; }
ROOTFS=$(CDPATH= cd -- "$ROOTFS" && pwd)
[ "$ROOTFS" != / ] || { echo 'Refusing to install into host /' >&2; exit 1; }
[ ! -e "$ROOTFS/usr/bin/bf01-preview" ] || [ -L "$ROOTFS/usr/bin/bf01-preview" ] || {
    echo 'Refusing to replace an existing /usr/bin/bf01-preview file' >&2
    exit 1
}
for FILE in ipcamera param_config.ini bf01_atbm_ap bf01-preview bf01-wifi bf01-poweroff bf01-wait.sh bf01-boot-priority wifi/bf01-sdio-up.sh wifi/atbm_wifi_ctl wifi/atbm6461_wifi_sdio.ko wifi/cfg80211.ko ap.conf capture.ini boot_ai.ini cloud.ini cloud-ca.pem yolov5s_cv181x_bf16.cvimodel lib/libcviruntime.so lib/libcvikernel.so lib/libssl.so.1.1 lib/libcrypto.so.1.1; do
    [ -f "$SOURCE/$FILE" ] || { echo "Missing $SOURCE/$FILE; build and install IPC first" >&2; exit 1; }
done
if [ -n "$AP_CONFIG" ]; then
    [ -r "$AP_CONFIG" ] || { echo 'Cannot read AP config' >&2; exit 1; }
    awk 'NR == 1 { if (length < 1 || length > 32) exit 1 }
         NR == 2 { if (length < 8 || length > 63) exit 1 }
         NR == 3 { if ($0 !~ /^([1-9]|1[0-3])$/) exit 1 }
         END { if (NR != 3) exit 1 }' "$AP_CONFIG" || { echo 'Invalid AP config' >&2; exit 1; }
fi
DEST="$ROOTFS/app"
[ ! -L "$DEST" ] || { echo 'Refusing a symlink at /app' >&2; exit 1; }
install -d -m 755 "$DEST" "$ROOTFS/usr/bin"
install -m 644 "$SOURCE/VERSION" "$DEST/VERSION"
install -d -m 755 "$DEST/beep"
for id in 01 02 03 04 05 06 07; do
    install -m 644 "$SOURCE/beep/$id.mp3" "$DEST/beep/"
done
install -m 755 "$SOURCE/ipcamera" "$SOURCE/bf01_atbm_ap" "$SOURCE/bf01-preview" "$DEST/"
install -m 755 "$SOURCE/bf01-poweroff" "$DEST/"
install -m 644 "$SOURCE/bf01-wait.sh" "$DEST/"
install -m 644 "$SOURCE/param_config.ini" "$DEST/param_config.ini"
install -m 644 "$SOURCE/bf01-boot-priority" "$DEST/bf01-boot-priority"
install -m 600 "$SOURCE/capture.ini" "$DEST/capture.ini"
install -m 600 "$SOURCE/boot_ai.ini" "$DEST/boot_ai.ini"
install -m 600 "$SOURCE/cloud.ini" "$DEST/cloud.ini"
install -d -m 755 "$DEST/wifi"
install -m 755 "$SOURCE/bf01-wifi" "$DEST/bf01-wifi"
install -m 755 "$SOURCE/wifi/bf01-sdio-up.sh" "$SOURCE/wifi/atbm_wifi_ctl" "$DEST/wifi/"
install -m 644 "$SOURCE/wifi/atbm6461_wifi_sdio.ko" "$SOURCE/wifi/cfg80211.ko" "$DEST/wifi/"
install -m 644 "$SOURCE/yolov5s_cv181x_bf16.cvimodel" "$DEST/yolov5s_cv181x_bf16.cvimodel"
install -d -m 755 "$DEST/lib"
install -m 755 "$SOURCE/lib/libcviruntime.so" "$SOURCE/lib/libcvikernel.so" "$DEST/lib/"
install -m 755 "$SOURCE/lib/libssl.so.1.1" "$SOURCE/lib/libcrypto.so.1.1" "$DEST/lib/"
install -m 644 "$SOURCE/cloud-ca.pem" "$DEST/cloud-ca.pem"
install -m 600 "${AP_CONFIG:-$SOURCE/ap.conf}" "$DEST/ap.conf"
printf '%s\n' "$BOOT_MODE" > "$DEST/boot.mode"
install -m 755 "$RESOURCE/S99zpreview" "$ROOTFS/etc/init.d/S99zpreview"
if [ -f "$ROOTFS/etc/init.d/P01syslog" ]; then
    install -m 755 "$RESOURCE/P01syslog" "$ROOTFS/etc/init.d/P01syslog"
fi
install -m 755 "$RESOURCE/auto.sh.example" "$DEST/auto.sh"
AUTOMOUNT="$ROOTFS/etc/init.d/S10auto_mount"
if [ -f "$AUTOMOUNT" ] && [ ! -L "$AUTOMOUNT" ] &&
   grep -q '^ENV_DLFLAG=`fw_printenv dl_flag ' "$AUTOMOUNT" &&
   [ "$(grep -c 'ENV_DLFLAG' "$AUTOMOUNT")" = 1 ] &&
   grep -q '^[[:space:]]*ubiattach /dev/ubi_ctrl -m 10$' "$AUTOMOUNT"; then
    sed -i '/^ENV_DLFLAG=`fw_printenv dl_flag /d
        /^[[:space:]]*ubiattach \/dev\/ubi_ctrl -m 10$/i\
    read -r uptime rest < /proc/uptime; echo "[app-startup] DATA pre-attach uptime=${uptime}s" >> /run/bf01-data-startup.log || :
        /^[[:space:]]*mount -t ubifs .* \/mnt\/data$/i\
    read -r uptime rest < /proc/uptime; echo "[app-startup] DATA pre-mount uptime=${uptime}s" >> /run/bf01-data-startup.log || :' "$AUTOMOUNT"
fi
ln -sfn /app/bf01-preview "$ROOTFS/usr/bin/bf01-preview"
echo "Staged read-only application bundle under $DEST; factory boot=$BOOT_MODE"
echo 'APP settings remain on the writable configuration partition; BF01 S09bf01 starts /app before DATA mounting.'
