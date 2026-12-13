#!/bin/sh
# Quill F75: turn on 16 kHz (k16.py on --settle 8) by itself each time the keyboard is plugged in.
#   sh tools/k16-auto.sh install     adds /etc/udev/rules.d/61-quill-k16.rules and /etc/systemd/system/quill-k16.service (sudo)
#   sh tools/k16-auto.sh uninstall   removes both again (sudo); the keyboard then starts at 4 kHz as before
#   sh tools/k16-auto.sh log         what the last plug-ins did
# Run it from the aula-f75max folder (the one with venv/ and tools/k16.py). To skip it for a while without
# uninstalling: touch ~/.config/quill-k16.off (rm it to turn it back on).
# It never runs while tools/flash.py is running, so it does not talk to the keyboard during a flash.
set -e
DIR=$(cd "$(dirname "$0")/.." && pwd)
U=$(id -un)
SETTLE=${SETTLE:-8}
RULE=/etc/udev/rules.d/61-quill-k16.rules
UNIT=/etc/systemd/system/quill-k16.service
case "$1" in
install)
    [ -x "$DIR/venv/bin/python" ] && [ -f "$DIR/tools/k16.py" ] || { echo "run this from the aula-f75max folder (venv/ and tools/k16.py not found in $DIR)"; exit 1; }
    [ "$U" != root ] || { echo "run it as yourself, not with sudo in front (it asks for sudo itself)"; exit 1; }
    sudo tee "$UNIT" >/dev/null <<UNITEOF
[Unit]
Description=Quill F75: 16 kHz scan when the keyboard is plugged in

[Service]
Type=oneshot
User=$U
ExecStart=/bin/sh -c 'test -e "\$\$HOME/.config/quill-k16.off" && exit 0; sleep 2; for i in \$\$(seq 60); do pgrep -f "tools/[f]lash.py" >/dev/null && exit 0; "$DIR/venv/bin/python" "$DIR/tools/k16.py" on --settle $SETTLE && exit 0; sleep 1; done; exit 1'
UNITEOF
    echo 'ACTION=="add", SUBSYSTEM=="usb", ENV{DEVTYPE}=="usb_device", ATTR{idVendor}=="0c45", ATTR{idProduct}=="800a", TAG+="systemd", ENV{SYSTEMD_WANTS}+="quill-k16.service"' | sudo tee "$RULE" >/dev/null
    sudo systemctl daemon-reload
    sudo udevadm control --reload
    echo "installed: unplug and replug the keyboard, then:  sh tools/k16-auto.sh log"
    ;;
uninstall)
    sudo rm -f "$RULE" "$UNIT"
    sudo systemctl daemon-reload
    sudo udevadm control --reload
    echo "removed: from the next plug-in the keyboard stays at 4 kHz (now: venv/bin/python tools/k16.py off)"
    ;;
log)
    journalctl -u quill-k16.service -n 30 --no-pager
    ;;
*)
    sed -n '2,8p' "$0"; exit 1
    ;;
esac
