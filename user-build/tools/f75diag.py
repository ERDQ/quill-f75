#!/usr/bin/env python3
"""Where is the F75 right now? Reads only /sys and /dev (sends nothing to the keyboard), then says what it means.
usage: python3 tools/f75diag.py"""
import glob, os

VID = '0c45'
APP, ROM = '800a', '7140'


def rd(p):
    try: return open(p).read().strip()
    except OSError: return ''


lock = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/run/user/%d' % os.getuid(), 'aula-flash.lock')
if os.path.exists(lock):
    pid = rd(lock)
    alive = pid.isdigit() and os.path.exists('/proc/' + pid)
    print('flash lock %s exists (pid %s, %s)' % (lock, pid or '?', 'running' if alive else 'NOT running: stale'))
    if not alive: print('  -> a stale lock makes aula-rgb leave the keyboard alone: rm %s' % lock)
else:
    print('flash lock: none')

devs = []
for d in sorted(glob.glob('/sys/bus/usb/devices/*')):
    if rd(d + '/idVendor') == VID:
        devs.append((os.path.basename(d), rd(d + '/idProduct'), rd(d + '/product'), rd(d + '/speed')))
print('\nUSB devices %s:' % VID)
for n, p, name, sp in devs: print('  %-10s %s:%s  %-28s speed %s Mbit/s' % (n, VID, p, name, sp))
if not devs: print('  none')

print('\nhidraw nodes of %s:' % VID)
nodes = []
for h in sorted(glob.glob('/sys/class/hidraw/hidraw*')):
    ue = rd(h + '/device/uevent')
    hid = [l for l in ue.splitlines() if l.startswith('HID_ID=')]
    if not hid or ('0000%s' % VID.upper()) not in hid[0].upper(): continue
    pid = hid[0].split(':')[-1][-4:].lower()
    intf = os.path.basename(os.path.dirname(os.path.realpath(h + '/device'))).rsplit('.', 1)[-1]
    dev = '/dev/' + os.path.basename(h)
    rw = os.access(dev, os.R_OK | os.W_OK)
    nodes.append((dev, pid, intf, rw))
    print('  %-14s pid %s  interface %-3s %s' % (dev, pid, intf, 'read/write ok' if rw else 'NO PERMISSION for this user'))
if not nodes: print('  none')

ev = []
for e in sorted(glob.glob('/sys/class/input/event*')):
    if rd(e + '/device/id/vendor') == VID: ev.append((os.path.basename(e), rd(e + '/device/id/product'), rd(e + '/device/name')))
print('\nkey/input devices of %s:' % VID)
for n, p, name in ev: print('  %-8s pid %s  %s' % (n, p, name))
if not ev: print('  none')

print('\nverdict:')
pids = {p for _, p, _, _ in devs}
if APP in pids and any(p == APP and not rw for _, p, _, rw in nodes):
    print('  F75 is on the cable (800a) but this user cannot open its hidraw nodes: udev rule / group missing')
elif APP in pids and nodes:
    print('  F75 is on the cable and running its firmware (800a). If aula-rgb still finds nothing, its own lookup fails:')
    print('  send the output above.')
elif APP in pids:
    print('  F75 is on the cable (800a) but has no hidraw nodes: the firmware enumerated without working HID interfaces')
    print('  (or usbhid did not bind). Replug once; if it stays like this, the image on it does not run properly.')
elif ROM in pids:
    print('  F75 waits in the ROM bootloader (7140): the firmware is not running. It is safe there.')
    print('  Program v102 from here:  venv/bin/python tools/usb_rescue.py f75max_fx_v102.bin')
elif devs:
    print('  only other %s devices (the 2.4G receiver?): the keyboard is not on the cable, or is in 2.4G/Bluetooth mode.' % VID)
    print('  Plug the cable in and switch the keyboard to wired mode.')
else:
    print('  no %s device at all: the cable is not plugged in, or the keyboard does not enumerate (dark?).' % VID)
