# LibreUVVis

Open software for the lab's UV/Vis spectrophotometers, one program for all of them, replacing the vendor
software over their RS-232 ports:

| Instrument | Protocol | Driver |
|---|---|---|
| PerkinElmer **Lambda 750** UV/Vis/NIR (very likely also the Lambda 900, whose firmware it shares) | [protocols/perkinelmer-lambda-750.md](protocols/perkinelmer-lambda-750.md) | status, scan (start, end, data interval, UV/Vis slit, response time, ordinate A / %T / %R / E1 / E2), background and absorbance, auto zero (0 %T), go to wavelength, stop; Advanced settings: sample beam (holder A/B), attenuators, beam mask, NIR slit (servo or fixed), NIR response, detector gains, grating, detector and lamp change, filter table (0.6.27, emulated against the vendor software, untested on the instrument); UV lamp off/on (0.6.28, untested on the instrument) |
| Shimadzu **UV-2101PC** | [protocols/shimadzu-uv-2101pc.md](protocols/shimadzu-uv-2101pc.md) | status, Photometer On if needed, scan (start, end, data interval, slit, speed), stop, the instrument's baseline, auto zero, go to wavelength, lamp state (read only); reads the vendor's `.SPC` files (Abs, %T, %R, Energy) |
| GBC **UV/VIS 920** | [protocols/gbc-920.md](protocols/gbc-920.md) | status, initialise, go to, reading, scan and baseline from 190 to 900 nm (deuterium lamp switched as needed), slit, seven speeds from 9.6 to 1002 nm/min, immediate stop, cell changer (6 cells); opens the saved spectra `.UVD` (absorbance, transmittance) with date, slit and speed |

**Latest release: [0.8.9](https://github.com/ohlincha/libreuvvis/releases/latest)** (23 December 2026): GBC UV/VIS 920: measures from the window, 190 to 900 nm, with its cell changer (choose the cell of the sample and of the blank). All instruments: a blank is used only for measurements it fits (range, slit, speed, cell, detector); else the program says why and asks for a new one; a time series stops for it. 0.8.8: File ▸ Open also opens spectra saved by a GBC UV/VIS 920 (.UVD), with date, slit and speed beside the plot. 0.8.7: One instrument menu at the top left, the same in every program: Files only, the instrument, or the Simulator; choosing never connects (press Connect), and the last choice is selected again next time. 0.8.6: Series: one plot bar (Overlay, Stacked, Heat map, A vs t); A vs t at several wavelengths in one plot; the newest spectrum stays on the plot while the next scan fills in. 0.8.5: Start on the sign-in page takes the highlighted name however it was chosen (mouse, keyboard or assistive tools) and asks for one if none is chosen. 0.8.4: The demo (--demo lambda750 --mode series-heatmap) shows a reaction series overlaid, stacked and as a heat map; a demo never touches your own settings or data. 0.8.3: The simulator runs 10 times faster and a series in it follows a reaction (a band at 420 nm turning into one at 520 nm), to see in Overlay, Stacked or Heat map. 0.8.2: Signed out after a while without input? Sign in again and the settings and the blank are as you left them. 0.8.1: Calibrate asks before switching between Spectrum and Single wavelength (a new calibration; the current one stays saved), and a calibration is never measured two ways. 0.8.0: File ▸ Open opens everything the program saves (opened files are never changed); Help ▸ Instructions and Methods and references. Installers for Windows (also Windows 7), macOS and Linux.

> **Shimadzu UV-2101PC: tested 2026-12-02: cold connect, self-test, one scan** (with 0.6.1). **Lambda 750: tested 2026-12-02: connect, 0 %T, scans** (0.6.5 left a finished scan open on the instrument; fixed in 0.6.7, untested). The protocols were worked out by listening to the vendor software (a passive
> serial tap and [LibreTap](https://github.com/ohlincha/libretap)'s Tick recorder on the instrument PCs); the drivers
> were tested only against simulators that answer as the instruments did in those recordings, and the parsers against
> the recordings themselves. Try it with the operator watching.
>
> **GBC UV/VIS 920: tested 2026-12-23: connect, initialise, readings and scans from 190 to 900 nm, stop, cell changer.** The same
> dye solution scanned by the vendor program and by LibreUVVis agreed within 0.4 % in height (mean difference 0.001 A) with a shift of
> 0.4 nm, corrected in 0.8.9 (the correction itself has run on the simulator only). Not tested: absorbance against a certified
> standard, a series of samples over the cells. Above about 850 nm there is little light: use a wide slit.

**0.7.7:** the Lambda 750 reports which detector module is fitted (the standard detector module or the 60 mm
integrating sphere; both answers seen on the instrument), and the simulator has either (*Instrument → Simulator:
integrating sphere fitted*). Measuring works the same with either module (untested on the instrument with the
standard module).

**0.7.9:** Lambda 750: the lamps' hours (read at connect, in the Lamps tooltip, with a note when the UV lamp is
past the usual 2000 h); the read-only lamp-hour and filter queries are allowed (untested on the instrument).

**0.7.8:** %R with the integrating sphere (the module fitted for all earlier Lambda 750 tests): choose %R under
Ordinate, or the `sphere` preset from the command line (800 → 400 nm, %R), which is refused when the instrument
reports another module.

## Safety

- LibreUVVis sends **only command forms the vendor software was seen to send**, with parameters inside the seen
  forms. (GBC UV/VIS 920: also the few commands that were tried one by one on the instrument, listed in its
  protocol file.) Every outgoing command is checked against an allowlist right before it is written; anything else is refused
  and logged.
- **Lamps**: the UV-2101PC's lamps are switched only when the operator asks
  (click the lamp status, or Instrument → Lamps), with a confirmation before switching one off; their state is read
  only after the photometer is initialised, because the query hangs an uninitialised one. The Lambda's UV (deuterium)
  lamp is switched the same way (0.6.28, untested on the instrument); its tungsten lamp never. The GBC UV/VIS 920's deuterium lamp is lit by itself when a wavelength of 350 nm or less is measured, and stays on until a measurement above it, or until disconnecting (it needs to be steady between blank and sample). No Energy mode (UVPC switches the other lamp off in it). No raw I²C (Lambda `SERV:IICB`), no clock setting, no changes to the Lambda's grating,
  detector, filter, gain or attenuator tables.
- The program **asks the operator before the first byte** goes to an instrument (headless use needs an explicit
  `yes`). **Dry run** (command line only) shows what would be sent, with a simulator answering. If the connection drops during a time
  series or a queue, the program connects again to the same port by itself; that reuses the operator's approval for
  that port in the same session (nothing else is sent than at the first connect).
- The time series, the queue and the blank handling only string together the jobs above (scan, baseline, auto zero,
  go to wavelength and read); they add no command.
- **Reflectance (%R) with the Lambda's integrating sphere is not supported** until the vendor software has been
  recorded doing it (the range chip shows "%R (sphere): not yet recorded").

## What it does

Made for drive-by users: walk up, choose who you are, type a sample name, press **Measure**. No method files, no
logging by hand.

- **Measure**: the sample name shows the next number (`caffeine` → `caffeine_004`); a range chip (Vis 400–800,
  UV–Vis 200–800, or Custom… for start, end, data interval, slit, response time); the plot shows the
  spectrum in amber with the previous one faint behind it, a λmax marker, and the visible spectrum under the axis.
- **Blank**: asked for on the first Measure (put the blank in, press Enter; then the sample, press Enter). It is
  reused until the range or settings change, or it is older than an hour (configurable); then it is asked for again.
  "New blank" any time. Lambda 750: the blank is a background scan kept by the program (A = log10(blank/sample)) and
  auto zero (0 %T) runs before each scan, as the vendor software does. UV-2101PC: the blank is the instrument's own
  baseline, and auto zero (which zeroes whatever is in the beam) runs right after it, with the blank in.
- **Everything is saved and logged automatically** (below), and listed under **Today**; click an entry to show it
  again. "Export all as one sheet" writes one CSV with a wavelength column and one column per spectrum.
- **Single wavelength** (samples): set the wavelength; the blank is read at that wavelength only (a few seconds, no
  scan; Lambda 750: A = log10(E blank / E sample) at the wavelength; UV-2101PC: auto zero there). Measure (or Enter)
  reads for a set time (3 s, 1–60 s) and adds a row: sample (dye_001, dye_002 …), mean A, SD, n readings, time; with a
  calibration at the same wavelength also the concentration ± SE. Rows can be repeated or deleted; the table is saved
  as one CSV (`samples_NNN.csv`) and each sample in the day log; Export CSV.
- **Series** (anything over time): A at one or more wavelengths, or whole spectra; every n s/min/h (from 0.5 s) or
  as fast as possible; for a time, N points, or until Stop ("One wavelength, fastest" sets up the usual kinetics
  run). Progress with the achieved rate (points per s), A(t) live (time axis in s, min or h); each point is saved as
  it comes in. A dropped connection is reported, the program connects again and goes on; missed points are counted.
  As fast as possible, one wavelength: each reading is one `DIAG:IDLE:DATA?` (Lambda 750) or `R` (UV-2101PC) round
  trip, the wavelength set once; about 7 and 9 readings/s on the simulators (not yet measured on the instruments).
- **Queue**: a list of sample names (type or paste from a spreadsheet); the program asks for each cuvette in turn
  ("insert cuvette, press Enter") and saves each under its own name.
- **Header**: the instrument menu at the top left (Files only at the start; an instrument, then Connect; or the
  Simulator, a Lambda 750, ready at once), the instrument's state (ready/busy), the warm-up state the instrument reports (UV-2101PC self-test after power-on), the blank
  and its age, where files go, and who is measuring.
- The traffic log (Instrument → Traffic log) still shows every byte both ways. Dark theme; fonts Inter and
  JetBrains Mono are bundled (SIL Open Font License, `resources/fonts/`).
- **Command line for people and AI agents** (`LibreUVVisCLI`): every action and every piece of state as JSON
  (including measure, blank, series, queue, the day log and the export); it can also attach to the running GUI over a
  local socket, so an agent drives and observes the same session the operator sees. See [AGENTS.md](AGENTS.md).
- **Simulators** for both instruments (`--port sim`, or `LibreUVVisCLI simulate` behind a pseudo-terminal); in the
  window, *Simulator* in the instrument menu (a Lambda 750). The window never needs scrolling (checked at 1536×864):
  set-up for a series or a calibration is behind its own button.
- **Calibration**: Beer–Lambert line with R², s(y/x), the standard errors of slope and intercept, a residuals plot,
  and each unknown's concentration ± its standard error (replicates of the same name pooled), all in the saved CSV.
- **λmax** is marked only on a real band (well above the noise and the local baseline, not at the window edge).
- **Traffic logs** in the LibreTap session format; `LibreUVVisCLI check-recording` checks any LibreTap/Tick
  recording of the vendor software with the same parsers and allowlists.

## Where the data goes

```
~/LibreUVVis/                          (Settings → Data folder)
  users.json                           the users (sign-in page)
  anna-berg/                           one folder per user
    2026-12-01/
      log.csv                          one line per measurement, appended automatically
      blank_water_001.json             the blank (Lambda: also .csv/.jdx, the background scan)
      caffeine_001.csv  .jdx  .json    spectrum (CSV, JCAMP-DX) and a JSON sidecar: settings, instrument,
      caffeine_002.csv  ...            operator, the blank used, timestamps, software version
      kin_001_series.csv  kin_001.json a time series (one row per point)
      2026-12-01_all_spectra.csv       "export all as one sheet"
    methods/                           the user's methods (JSON)
  methods/                             shared methods
  logs/usage.csv                       the usage log: one row per sign-in
  logs/sessions/                       one log per sign-in
  2026-12-01/guest/                    the layout before 0.6.26: still read, never moved
```

Files are never overwritten: the number continues from the files already in the folder.

**Users (0.6.26, as in LibreIR, no password and no administrator):** the program starts at "Who is measuring?":
pick your name (type to search) and press Start, or New user… (names that look like one already in the list are
offered first: "Is this you?"). The user chip at the top right has My folder, Report a problem… (the note also goes
into the usage log and is shown to the next user) and Sign out. After the idle time set in Settings (default
15 min, or off) the program signs out by itself, never during a measurement, after a 60 s warning with "Stay
signed in". **File → Usage log…** (everyone) lists every sign-in with its duration and a traffic light (green
normal, orange warnings, red errors), a filter with the total time, and Export CSV; a row opens that session's log
(the troubleshooting log and the instrument traffic for that time, merged; a filter and First error). Settings →
"Sign-in and usage log" off: no sign-in page, the "Who is measuring" box as before, no usage log (the
troubleshooting log stays on). The first start with sign-in on turns the old "Who is measuring" names
(settings and `operators.txt`) into users once.

**Methods:** the method box at the top of the left panel lists Defaults, your methods, then the shared ones; its
… button (and the File menu) has Load… and Save as… (Your methods / Shared methods, or any file). The range
buttons (Vis, UV-Vis, …) stay as shortcuts. A method keeps every setting as JSON (scan parameters, the
instrument settings, the modes' set-up); settings missing from an older method take their default. Defaults are
the instrument's defaults, and every sign-in and sign-out starts from them; changed instrument settings are sent
before the next measurement. Sign-in off: your methods are in `<data>/methods-<operator>/`.

**Who is measuring (sign-in off):** the list lives in the program's settings file (Settings shows where; e.g.
`~/.config/LibreUVVis/LibreUVVis/settings.ini` on Linux) and is edited in Settings. It starts with "Guest" only.
To give a lab its list without typing it on each PC, put an `operators.txt` (one name per line, `#` for comments)
next to that settings file.

**Troubleshooting log (always on, nothing deleted automatically):** every button, menu entry and shortcut,
every dialog (title, text, answer), every setting change (old → new), status messages, commands, job durations,
replies that timed out, Qt warnings and crashes, each with a timestamp, as JSON lines. Each connection's
`events.jsonl` (with the traffic, in the program's local data folder, `logs/`) starts with the context: version
and git commit, OS, Qt, screens and scaling, the settings file, operator, folders, the port and its USB adapter
(VID:PID, serial), then the instrument's identity. Outside sessions: `<data folder>/logs/app-YYYY-MM-DD.jsonl`
(start, exit, simulator marked). After a crash the next start says so once. **Help → Report a problem…** asks what
you were doing and saves one `.zip` on the Desktop (or a chosen folder): the last two session logs, today's
program log and day log, the settings and the note, with a README.txt. It contains operator and sample names, so
keep it within the lab.

What is not known yet (per instrument) is listed in the program (`LibreUVVisCLI instruments`) and in the protocol
files.

## Install

On Debian 13 and Ubuntu 24.04 the simplest way is the APT repository, which also brings updates with
`sudo apt upgrade`:

```
sudo apt install -y curl
sudo install -d -m 0755 /etc/apt/keyrings
sudo curl -fsSL https://ohlincha.github.io/apt/ohlincha.gpg -o /etc/apt/keyrings/ohlincha.gpg
echo "deb [signed-by=/etc/apt/keyrings/ohlincha.gpg] https://ohlincha.github.io/apt trixie main" \
  | sudo tee /etc/apt/sources.list.d/ohlincha.list
sudo apt update && sudo apt install libreuvvis
```

On Ubuntu 24.04 write `noble` instead of `trixie`.

Installers for Windows, macOS and Linux (.deb) are on the [releases page](https://github.com/ohlincha/libreuvvis/releases).
They are meant to work straight away: the instruments are plain RS-232 devices, so there is no instrument driver to
install, only access to the serial port.

A separate Windows 7 SP1 (64-bit) installer, `LibreUVVis-<version>-Windows7-x64-Setup.exe`, is built with the
community-patched Qt 6 from [crystalidea/qt6windows7](https://github.com/crystalidea/qt6windows7) (LGPL-3.0, like Qt);
Windows 7 is not supported upstream by Qt, and this build is untested on a real Windows 7 PC. It needs the Platform
Update (KB2670838).

- **Linux (.deb):** the package installs `/usr/lib/udev/rules.d/70-libreuvvis.rules`, which gives the person logged in
  at the desktop (`uaccess`) access to USB-to-serial adapters and the PC's own serial ports, and keeps ModemManager off
  the usual adapter chips. No group change and no logging out. Installing from source instead: copy
  `packaging/linux/70-libreuvvis.rules` to `/etc/udev/rules.d` and run
  `sudo udevadm control --reload && sudo udevadm trigger --action=change --subsystem-match=tty`. On a system without
  `uaccess`, `sudo usermod -aG dialout $USER` and log out and in works too.
- **Windows:** nothing to install for the instrument. A USB-to-serial adapter needs its own chip driver (FTDI, Prolific,
  Silicon Labs, CH340); Windows fetches it by itself when the PC is online, and the adapter then shows up under
  *Ports (COM & LPT)* in Device Manager. A real COM port on the PC needs nothing.
- **macOS:** nothing to install; USB-to-serial adapters appear as `/dev/cu.*`.

If a port will not open, the program says what to do.

## Build

C++17, Qt 6.2+ (Core, Gui, Widgets, SerialPort, Network, Test), CMake 3.21+.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Screenshots with a simulator, without a display: `QT_QPA_PLATFORM=offscreen LIBREUVVIS_SHOT=single.png,12
LibreUVVis --demo uv2101pc --mode single --settings /tmp/s.ini --data-root /tmp/data` (modes: single, series, queue).

`tools/make_fixtures.py BUILD_DIR` regenerates the synthetic test fixtures. Real recordings and vendor files are
never committed (they belong to the lab and its users).

Not affiliated with PerkinElmer or Shimadzu; their product names are used only to say which instruments this is
for. No vendor software or files are included.

Author: C. André Ohlin, Umeå University.

License: MIT. The bundled fonts (Inter, JetBrains Mono) are under the SIL Open Font License 1.1.

Not affiliated with or endorsed by any instrument manufacturer; product names are used only to state compatibility.
