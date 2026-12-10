#!/bin/sh
# Quill F75: faster USB polling for the F75 Max on Linux (xHCI), installed with DKMS so it survives kernel updates.
#
#   sudo kmod/install.sh [2000|4000|8000]     install / change the rate (default 2000), load it now and at boot
#   sudo kmod/install.sh --remove             unload, back to 1000 Hz, uninstall
#
# Needs dkms and your kernel's headers (Arch: pacman -S dkms linux-headers / linux-zen-headers).
# Above 1000 Hz is outside the USB spec for full-speed devices: it depends on your USB controller. Check the result:
#   sudo cat /sys/kernel/debug/usb/xhci/*/devices/*/ep-context | grep "Type Int"
# If keys stick or the keyboard keeps resetting (dmesg), run --remove.
set -e
NAME=f75-poll; VER=1.0; SRC=/usr/src/$NAME-$VER
HERE=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
command -v dkms >/dev/null || { echo "dkms is not installed (Arch: pacman -S dkms)"; exit 1; }

remove() {
    if lsmod | grep -q '^f75_poll'; then rmmod f75_poll; fi           # the module puts the keyboard back at 1 ms
    dkms remove -m $NAME -v $VER --all >/dev/null 2>&1 || true
    rm -rf "$SRC" /etc/modules-load.d/f75-poll.conf /etc/modprobe.d/f75-poll.conf
}

case "${1:-2000}" in
    --remove) remove; echo "removed: the keyboard is back at 1000 Hz"; exit 0 ;;
    2000) EXP=2 ;; 4000) EXP=1 ;; 8000) EXP=0 ;;
    *) echo "rate must be 2000, 4000 or 8000"; exit 1 ;;
esac

remove
mkdir -p "$SRC" && cp "$HERE/f75_poll.c" "$HERE/Makefile" "$HERE/dkms.conf" "$SRC/"
dkms add -m $NAME -v $VER >/dev/null
dkms build -m $NAME -v $VER
dkms install -m $NAME -v $VER >/dev/null
echo f75_poll > /etc/modules-load.d/f75-poll.conf
echo "options f75_poll exp=$EXP oneshot=0" > /etc/modprobe.d/f75-poll.conf
modprobe f75_poll
echo "installed: F75 Max key endpoints at $1 Hz, now and at every boot / plug-in"
