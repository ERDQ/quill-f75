#!/usr/bin/env python3
"""Quill F75: a small settings window for the aulad service (no Quickshell needed).

    python3 gui/quill_gui.py

Talks to aulad over $XDG_RUNTIME_DIR/aulad.sock: LED mode, debounce, SOCD, rapid trigger, music mode, backlight brightness and
speed, connection choice and the key latency test. Needs Tk (Arch: pacman -S tk, Debian/Ubuntu: apt install python3-tk).
"""
import json, os, socket, threading, queue
import tkinter as tk
from tkinter import ttk

SOCK = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/run/user/%d' % os.getuid(), 'aulad.sock')
RT = ['Kapalı / Off', '0 ms', '0.1 ms', '0.25 ms', '0.5 ms', '1 ms', '2 ms']
CONN = [('switch', 'Switch'), ('cable', 'Kablo / Cable'), ('bt', 'Bluetooth'), ('2.4g', '2.4G')]


def ask(req, timeout=3.0):
    """one request, one reply line"""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    s.connect(SOCK)
    req = dict(req, id='gui')
    s.sendall((json.dumps(req) + '\n').encode())
    buf = b''
    while b'\n' not in buf:
        d = s.recv(4096)
        if not d:
            break
        buf += d
    s.close()
    for line in buf.split(b'\n'):
        if line.strip():
            j = json.loads(line)
            if j.get('reply') == 'gui':
                return j
    return {}


class App:
    def __init__(self, root):
        self.root = root
        root.title('Quill F75')
        root.resizable(False, False)
        self.q = queue.Queue()
        self.busy = False
        self.st = {}
        self.quiet = 0                       # skip a few reads after a change so the sliders do not jump back

        f = ttk.Frame(root, padding=14)
        f.grid()
        self.status = ttk.Label(f, text='aulad...', foreground='#666')
        self.status.grid(row=0, column=0, columnspan=3, sticky='w', pady=(0, 10))

        r = 1
        ttk.Label(f, text='Mod / LED mode').grid(row=r, column=0, sticky='w')
        self.mode = ttk.Combobox(f, values=[], state='readonly', width=28)
        self.mode.grid(row=r, column=1, columnspan=2, sticky='w', pady=(0, 8))
        self.mode.bind('<<ComboboxSelected>>', lambda e: self.select_mode())
        self.modes = []                      # [(id, name)] from aulad's list; empty until it answers
        self.cur_mode = None

        r += 1
        ttk.Label(f, text='Debounce').grid(row=r, column=0, sticky='w')
        self.db = tk.IntVar(value=1)
        ttk.Scale(f, from_=1, to=30, variable=self.db, length=220,
                  command=lambda v: self.db_txt.config(text=self.db_text(int(float(v))))).grid(row=r, column=1)
        self.db_txt = ttk.Label(f, text='', width=18)
        self.db_txt.grid(row=r, column=2, sticky='w')
        self.root.bind_all('<ButtonRelease-1>', lambda e: self.slider_done(), add='+')

        r += 1
        self.socd = tk.BooleanVar()
        ttk.Checkbutton(f, text='SOCD', variable=self.socd,
                        command=lambda: self.send({'socd': int(self.socd.get())})).grid(row=r, column=0, sticky='w', pady=4)
        self.music = tk.BooleanVar()
        ttk.Checkbutton(f, text='Müzik modu / Music mode', variable=self.music,
                        command=lambda: self.send({'music': int(self.music.get())})).grid(row=r, column=1, sticky='w')

        r += 1
        ttk.Label(f, text='Rapid trigger').grid(row=r, column=0, sticky='w')
        self.rt = ttk.Combobox(f, values=RT, state='readonly', width=16)
        self.rt.grid(row=r, column=1, sticky='w', pady=4)
        self.rt.bind('<<ComboboxSelected>>', lambda e: self.send({'rt': self.rt.current()}))

        r += 1
        ttk.Label(f, text='Parlaklık / Brightness').grid(row=r, column=0, sticky='w')
        self.br = tk.IntVar()
        ttk.Scale(f, from_=0, to=5, variable=self.br, length=220,
                  command=lambda v: self.br_txt.config(text=str(round(float(v))))).grid(row=r, column=1)
        self.br_txt = ttk.Label(f, text='')
        self.br_txt.grid(row=r, column=2, sticky='w')

        r += 1
        ttk.Label(f, text='Hız / Speed').grid(row=r, column=0, sticky='w')
        self.sp = tk.IntVar()
        ttk.Scale(f, from_=0, to=5, variable=self.sp, length=220,
                  command=lambda v: self.sp_txt.config(text=str(round(float(v))))).grid(row=r, column=1)
        self.sp_txt = ttk.Label(f, text='')
        self.sp_txt.grid(row=r, column=2, sticky='w')

        r += 1
        ttk.Label(f, text='Bağlantı / Connection').grid(row=r, column=0, sticky='w', pady=(10, 0))
        cf = ttk.Frame(f)
        cf.grid(row=r, column=1, columnspan=2, sticky='w', pady=(10, 0))
        self.conn = tk.StringVar(value='switch')
        for cid, label in CONN:
            ttk.Radiobutton(cf, text=label, value=cid, variable=self.conn,
                            command=lambda: self.send({'connection': self.conn.get()})).pack(side='left', padx=(0, 6))
        r += 1
        self.conn_now = ttk.Label(f, text='', foreground='#666')
        self.conn_now.grid(row=r, column=1, columnspan=2, sticky='w')

        r += 1
        ttk.Separator(f).grid(row=r, column=0, columnspan=3, sticky='ew', pady=10)
        r += 1
        ttk.Label(f, text='Gecikme testi / Latency').grid(row=r, column=0, sticky='nw')
        self.lat = ttk.Label(f, text='yazmaya başlayın / start typing', justify='left')
        self.lat.grid(row=r, column=1, sticky='w')
        ttk.Button(f, text='Sıfırla / Reset', command=lambda: self.send({'latency_reset': True})).grid(row=r, column=2)

        self.root.after(100, self.pump)
        self.turn = 0
        self.read()

    @staticmethod
    def db_text(v):
        return 'Anında / Instant' if v == 1 else '%d tur / passes' % v

    # ---------------------------------------------------------- aulad in a worker thread (the window never blocks)
    def call(self, req):
        if self.busy:
            return
        self.busy = True
        def run():
            try:
                self.q.put(ask(req))
            except OSError as e:
                self.q.put({'ok': False, 'error': 'aulad çalışmıyor / not running (%s)' % e})
        threading.Thread(target=run, daemon=True).start()

    def read(self):
        if self.quiet > 0:
            self.quiet -= 1
        elif self.busy:
            pass
        else:
            # one request at a time: the mode list (until it arrives), then settings and status in turn
            self.turn += 1
            if not self.modes:
                self.call({'cmd': 'modes', 'lang': 'tr' if os.environ.get('LANG', '').startswith('tr') else 'en'})
            elif self.turn % 2:
                self.call({'cmd': 'status'})
            else:
                self.call({'cmd': 'settings'})
        self.root.after(500, self.read)

    def select_mode(self):
        i = self.mode.current()
        if 0 <= i < len(self.modes):
            self.cur_mode = self.modes[i][0]
            self.quiet = 2
            self.busy = False
            self.call({'cmd': 'select', 'mode': self.modes[i][0]})   # 'id' is the reply tag

    def show_mode(self):
        ids = [m[0] for m in self.modes]
        if self.cur_mode in ids:
            self.mode.current(ids.index(self.cur_mode))

    def send(self, change):
        self.quiet = 2
        self.busy = False
        self.call({'cmd': 'settings', 'set': change})

    def slider_done(self):
        if not self.st:
            return
        ch = {}
        if int(self.db.get()) != self.st.get('debounce'):
            ch['debounce'] = int(self.db.get())
        if round(self.br.get()) != self.st.get('brightness'):
            ch['brightness'] = round(self.br.get())
        if round(self.sp.get()) != self.st.get('speed'):
            ch['speed'] = round(self.sp.get())
        if ch:
            self.send(ch)

    def pump(self):
        try:
            while True:
                self.show(self.q.get_nowait())
                self.busy = False
        except queue.Empty:
            pass
        self.root.after(100, self.pump)

    def show(self, j):
        if isinstance(j.get('modes'), list):   # mode list reply (status carries a mode count under the same key)
            self.modes = [(m['id'], m['name']) for m in j['modes'] if m.get('kind') != 'empty']
            self.mode.config(values=[n for _, n in self.modes])
            if isinstance(j.get('current'), int):
                self.cur_mode = j['current']
            self.show_mode()
            return
        if 'connected' in j and 'debounce' not in j:   # status reply: only the current mode is used here
            if j.get('connected') and isinstance(j.get('mode'), int) and self.quiet == 0:
                self.cur_mode = j['mode']
                self.show_mode()
            return
        if 'id' in j and len(j) <= 3:        # select reply
            return
        if not j.get('ok'):
            self.status.config(text=j.get('error') or 'klavye bağlı değil / keyboard not connected', foreground='#b00')
            return
        if self.quiet > 0 and 'debounce' not in j:
            return
        self.st = j
        radio = j.get('dongle')
        self.status.config(text='aulad  ·  ' + ('2.4G' if radio else 'Kablo / Cable'), foreground='#666')
        self.db.set(j.get('debounce', 1)); self.db_txt.config(text=self.db_text(j.get('debounce', 1)))
        self.socd.set(bool(j.get('socd')))
        self.music.set(bool(j.get('music')))
        self.rt.current(min(j.get('rt', 0), len(RT) - 1))
        self.br.set(j.get('brightness', 0)); self.br_txt.config(text=str(j.get('brightness', 0)))
        self.sp.set(j.get('speed', 0)); self.sp_txt.config(text=str(j.get('speed', 0)))
        self.conn.set(j.get('connection', 'switch'))
        self.conn_now.config(text='şu an / now: %s   ·   switch: %s' % (j.get('connection_now', '?'), j.get('switch', '?')))
        lat = j.get('latency')
        if not lat:
            self.lat.config(text='yalnızca kabloda / cable only')
        elif not lat.get('keys'):
            self.lat.config(text='yazmaya başlayın / start typing')
        else:
            ms = lambda us: '%.2f ms' % (us / 1000)
            self.lat.config(text='ortalama / avg %s\nen iyi / best %s   en kötü / worst %s\n%d tuş / keys'
                            % (ms(lat['avg_us']), ms(lat['min_us']), ms(lat['max_us']), lat['keys']))


if __name__ == '__main__':
    root = tk.Tk()
    App(root)
    root.mainloop()
