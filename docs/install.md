# Serial ports and installing

If a port does not open, the program says what to do.

- **Windows**: a built-in COM port needs nothing. A USB-to-serial adapter needs the driver of its chip (FTDI, Prolific, Silicon Labs, CH340).
  Windows fetches it when the PC is online. The adapter then stands under *Ports (COM & LPT)* in Device Manager.
- **Windows 7**: needs the Platform Update (KB2670838). This version uses the community-patched Qt 6 from
  [crystalidea/qt6windows7](https://github.com/crystalidea/qt6windows7) (LGPL-3.0, like Qt).
- **macOS**: adapters appear as `/dev/cu.*`.
- **Linux, from the `.deb`**: the package gives the person at the desktop access to the serial ports.
- **Linux, from source**: copy `packaging/linux/70-libreuvvis.rules` to `/etc/udev/rules.d` and run
  `sudo udevadm control --reload && sudo udevadm trigger --action=change --subsystem-match=tty`. If that does not help, run
  `sudo usermod -aG dialout $USER`, then log out and in.
