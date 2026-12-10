#!/usr/bin/env python3
"""Now playing on the Quill F75 screen without Quickshell: any MPRIS player (Spotify, mpv, browsers...) -> aulad.

    python3 extras/music_bridge.py            (needs playerctl; aulad must be running)

Sends {"cmd": "music", ...} to $XDG_RUNTIME_DIR/aulad.sock on every change and every 3 s. Covers: only http(s)
art URLs are passed on (aulad downloads them); players that give file:// art show the title without a cover.
"""
import json, os, socket, subprocess, time

SOCK = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/run/user/%d' % os.getuid(), 'aulad.sock')
FMT = '{{status}}\t{{xesam:title}}\t{{xesam:artist}}\t{{position}}\t{{mpris:length}}\t{{mpris:artUrl}}'


def send(msg):
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(3)
        s.connect(SOCK)
        s.sendall((json.dumps(dict(msg, cmd='music', id='bridge')) + '\n').encode())
        s.recv(4096)
        s.close()
    except OSError:
        pass


def now():
    try:
        out = subprocess.run(['playerctl', 'metadata', '--format', FMT], capture_output=True, text=True, timeout=3).stdout
    except (OSError, subprocess.TimeoutExpired):
        return None
    p = out.rstrip('\n').split('\t')
    if len(p) < 6 or p[0] not in ('Playing', 'Paused') or not p[1]:
        return None
    num = lambda s: int(s) / 1e6 if s.strip().isdigit() else 0
    art = p[5] if p[5].startswith(('http://', 'https://')) else ''
    return {'active': True, 'title': p[1], 'artist': p[2], 'pos': num(p[3]), 'len': num(p[4]),
            'paused': p[0] == 'Paused', 'cover': art, 'bar': True, 'color': True}


def main():
    last = None
    while True:
        m = now()
        if m is None:
            if last is not None:
                send({'active': False})
            last = None
        else:
            send(m)
            last = m
        time.sleep(3)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        send({'active': False})
