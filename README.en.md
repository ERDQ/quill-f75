# Quill F75

**Türkçe: [README.md](README.md)** (longer, with every feature)

Custom firmware for the **AULA F75 Max** keyboard, with a Linux service (`aulad`), a settings window (`quill`) and an
installer.

**From the key contact to the PC having the key: 0.13 ms on average.** The same keyboard needs about 15 ms with its
factory firmware and settings. No hardware was changed. These are our own measurements, on the cable, with 16 kHz key
scanning in the firmware and a small Linux kernel module (`kmod/`) that makes the PC ask the keyboard 8000 times a second.
Without the module (any other PC, 1000 Hz) it is about 0.6 ms, by calculation.

**We are looking for someone with a USB analyzer or a logic analyzer to check this.** See [Latency](#latency).

> Made with Claude: firmware analysis, patches, service, installer and these documents were developed together with
> Anthropic's Claude Opus 5.5 and 5.6.

## Disclaimer

This is unofficial software with no relation to AULA. Flashing can void the warranty and can leave the keyboard
unusable. The authors and distributors accept no responsibility of any kind for any damage. Use it at your own risk.
The chip has an emergency mode in ROM, so a bad flash can nearly always be repaired:
[docs/KURTARMA.md](docs/KURTARMA.md) (Turkish).

## Latency

Measured on this keyboard, on the cable, **from the moment the switch contact closes until the PC has the report**:

| | Average |
|---|---|
| Stock v1.10, factory settings | ~14.6 ms |
| **Quill s16, 16 kHz scan, 8 kHz USB (`kmod/`)** | **~0.13 ms** |
| Quill s16, 16 kHz scan, no module (1000 Hz USB) | ~0.6 ms (calculated) |

Where the 0.13 ms goes (lights and screen on, 201 real key presses, 2027-01-01):

| Step | Average | Source |
|---|---|---|
| Waiting for the next scan (half of a 62.5 µs pass) | 31 µs | calculated |
| Start of the scan to its time stamp | 7 µs | simulator |
| Time stamp until the report is in the USB hardware | 14 µs | keyboard's clock |
| Until the PC has taken and acknowledged it | 79 µs | keyboard's clock |

The part the keyboard measures itself (the last two rows) is 93 µs on average, 24 at best, 266 at worst. The stock
figure comes from the same keyboard running the stock firmware with only a measurement added: 12.7 ms inside the
keyboard (181 presses, 11.3 to 23.8), plus about 1.4 ms waiting for the scan and 0.5 ms for USB.

**No independent device has confirmed these numbers yet.** The keyboard uses its own clock. Start: the time stamp of the
scan that first sees the contact closed. End: the USB interrupt raised when the host acknowledges the report on endpoint
`0x81`. The travel of the key before the contact closes and the time spent in the operating system afterwards are not
included.

To repeat it: open quill, **Performance > Measure 20 s**, type for 20 seconds and read the "Scan → PC" row. Or:

```
aulad settings '{"latency_arm":true}'     # type for 20 seconds
aulad settings                            # latency.pc: keys, avg_us, min_us, max_us
```

With an analyzer: the start is the moment the two sides of the switch connect, the end is the ACK of the IN packet on
endpoint `0x81`. Please open an issue with your result. We will add it here, also if it is worse than ours.

## How it gets there

- **16 kHz scan.** The stock firmware needs about 2.75 ms for one pass over the keys. Here a Cortex-M0 at 48 MHz checks
  all keys for a change 16,000 times a second, from RAM, in about 16 µs per check while typing with the lights on. The
  lights and the screen keep running.
- **No debounce delay.** The first change of a contact is reported at once; the bounce afterwards is ignored.
- **The scan itself sends the report** instead of leaving it to the main loop.
- **8 kHz polling.** The USB standard allows a full speed device at most one poll per millisecond, and Linux keeps to it.
  `kmod/f75_poll.c` lowers the interval for this keyboard's two key endpoints only. It is outside the standard and depends
  on your USB controller; it was tested on an Intel 600 series controller.

## Install (Linux)

You need Python 3 and a USB cable. This repository contains no AULA code. The installer takes the stock v1.10 image from
AULA's own Windows updater, checks its sha256 and applies the patch.

1. Set the connection switch to the cable position and plug the keyboard in.

2. Get the updater: `F75MAX-Fixed-Firmware-Fn_Ctrl.exe` from
   [marcoantonio-cyber/AULA-F75-Max-Firmware-Fix---Space-Fn-Ctrl](https://github.com/marcoantonio-cyber/AULA-F75-Max-Firmware-Fix---Space-Fn-Ctrl)
   (the installer undoes that project's two-byte change), or `F75MAX firmware.exe` from AULA support. It is never run,
   only read:

   ```
   sudo python3 installer/quill_install.py --from F75MAX-Fixed-Firmware-Fn_Ctrl.exe
   ```

   The installer asks you to confirm by typing `KABUL EDIYORUM` ("I accept"), flashes, verifies, and puts the stock
   firmware back if you do not press a key on the keyboard within two minutes. Back to stock at any time:
   `sudo python3 installer/quill_install.py --stock`.

3. The 8 kHz module (needs DKMS and the kernel headers, x86-64 only):

   ```
   sudo kmod/install.sh 8000
   sudo kmod/install.sh --remove     # undo, back to 1000 Hz at once
   ```

4. On the keyboard's screen choose **Settings > Scan > 16 kHz**. The keyboard starts at 4 kHz every time it powers up.

5. Optional, for the measurement, the clock and the settings window (Rust is needed):

   ```
   sudo cp udev/60-quill-f75.rules /etc/udev/rules.d/ && sudo udevadm control --reload     # then replug the keyboard
   cd aulad && cargo build --release && install -Dm755 target/release/aulad ~/.local/bin/aulad && cd ..
   install -Dm644 systemd/aulad.service ~/.config/systemd/user/aulad.service && systemctl --user enable --now aulad
   sh quill/install.sh
   ```

## Known limits

- Linux only. The low figure needs the cable, the 16 kHz scan and the kernel module. 2.4 GHz and Bluetooth are slower.
- At 4 and 8 kHz scan, a second key pressed before the PC has taken the last report can wait for the main loop
  (8 to 60 ms in the simulator). This does not happen at 16 kHz.
- This build uses the Inter font and was tested in a simulator. The build that runs on our real keyboard is the same
  except for the font and the default connection setting; the key scan code is byte for byte identical.

## License

MIT ([LICENSE](LICENSE)); the kernel module in `kmod/` is GPL-2.0. The screen font is made from
[Inter](https://rsms.me/inter) (SIL Open Font License 1.1). AULA is a trademark of AULA. This project is not affiliated
with or approved by AULA, and AULA's firmware is not part of this repository.
