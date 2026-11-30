# LibreUVVis

Open software for the lab's UV/Vis spectrophotometers, one program for both instruments, replacing the vendor
software over their RS-232 ports:

| Instrument | Protocol | Driver |
|---|---|---|
| PerkinElmer **Lambda 750** UV/Vis/NIR (very likely also the Lambda 900, whose firmware it shares) | [protocols/perkinelmer-lambda-750.md](protocols/perkinelmer-lambda-750.md) | status, scan (start, end, data interval, UV/Vis slit, response time), background and absorbance, auto zero (0 %T), go to wavelength, stop |
| Shimadzu **UV-2101PC** | [protocols/shimadzu-uv-2101pc.md](protocols/shimadzu-uv-2101pc.md) | status, scan (start, end), the instrument's baseline, auto zero, go to wavelength; reads the vendor's `.SPC` files |

> **Untested on real hardware.** The protocols were worked out by listening to the vendor software (a passive
> serial tap and [LibreTap](https://github.com/ohlincha/libretap)'s Tick recorder on the instrument PCs); the drivers
> were tested only against simulators that answer as the instruments did in those recordings, and the parsers against
> the recordings themselves. Try it with the operator watching.

## Safety

- LibreUVVis sends **only command forms the vendor software was seen to send**, with parameters inside the seen
  forms. Every outgoing command is checked against an allowlist right before it is written; anything else is refused
  and logged.
- **No lamp commands**, no raw I²C (Lambda `SERV:IICB`), no clock setting, no changes to the Lambda's grating,
  detector, filter, gain or attenuator tables.
- The program **asks the operator before the first byte** goes to an instrument (headless use needs an explicit
  `yes`). **Dry run** shows what would be sent, with a simulator answering.

## What it does

- **GUI** (`LibreUVVis`): choose the instrument and port, connect, see the status and the live reading, set the
  parameters, auto zero, baseline, scan with a live plot, absorbance or %T, save CSV or JCAMP-DX, open `.SPC`/CSV,
  and a traffic log with every byte both ways.
- **Command line for people and AI agents** (`LibreUVVisCLI`): every action and every piece of state as JSON; it can
  also attach to the running GUI over a local socket, so an agent drives and observes the same session the operator
  sees. See [AGENTS.md](AGENTS.md).
- **Simulators** for both instruments (`--port sim`, or `LibreUVVisCLI simulate` behind a pseudo-terminal).
- **Traffic logs** in the LibreTap session format; `LibreUVVisCLI check-recording` checks any LibreTap/Tick
  recording of the vendor software with the same parsers and allowlists.

What is not known yet (per instrument) is listed in the program (`LibreUVVisCLI instruments`) and in the protocol
files: e.g. the UV-2101PC's slit, speed and stop commands.

## Install

Installers for Windows, macOS and Linux (.deb) are on the [releases page](https://github.com/ohlincha/libreuvvis/releases).

## Build

C++17, Qt 6.2+ (Core, Gui, Widgets, SerialPort, Network, Test), CMake 3.21+.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

`tools/make_fixtures.py BUILD_DIR` regenerates the synthetic test fixtures. Real recordings and vendor files are
never committed (they belong to the lab and its users).

Not affiliated with PerkinElmer or Shimadzu; their product names are used only to say which instruments this is
for. No vendor software or files are included.

License: MIT.
