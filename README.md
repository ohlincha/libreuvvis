# LibreUVVis

Open software for UV/Vis spectrophotometers. One program measures on all supported instruments, in the same way on each, and saves
everything by itself.

![LibreUVVis: the spectrum of a dye, measured on the simulator](docs/libreuvvis.png)

## Install

**[Download the latest release](https://github.com/ohlincha/libreuvvis/releases/latest)**

| System | File |
|---|---|
| Windows (64-bit) | `LibreUVVis-…-Windows-x64-Setup.exe` |
| Windows 7 SP1 (64-bit) | `LibreUVVis-…-Windows7-x64-Setup.exe` |
| macOS | `LibreUVVis-…-macOS-universal.dmg` |
| Debian, Ubuntu | `.deb`, or `sudo apt install libreuvvis` from the [APT repository](https://ohlincha.github.io/apt) |

The instruments need no driver. A USB-to-serial adapter may need its own: see [docs/install.md](docs/install.md).

To try the program without an instrument, choose *Simulator* in the instrument menu at the top left.

## Instruments

All are connected by RS-232 (the UV-3100PC by USB).

| Instrument | Measures | Also |
|---|---|---|
| PerkinElmer Lambda 750 (UV/Vis/NIR) | Scans in A, %T, %R and energy; single wavelengths | Integrating sphere, advanced settings |
| Shimadzu UV-2101PC | Scans, single wavelengths | Opens the original software's `.SPC` files |
| GBC UV/VIS 920 | Scans from 190 to 900 nm, single wavelengths | Cell changer (6 cells); opens `.UVD` files |
| VWR UV-3100PC (USB) | Scans, single wavelengths | Needs the key file of the vendor program (see below) |

The Lambda 900 shares the Lambda 750's firmware and may work; it has not been tried.

The UV-3100PC links only with the key file of the vendor program (UV-Vis Analyst) installed on the same PC,
`macroeasy.uva.key.uvs.ini` in its `config` folder. LibreUVVis looks for it in the usual places under Program Files
and in `C:\UV-Vis Analyst`; if it is elsewhere, choose it in the connect dialog or in Settings. LibreUVVis keeps no
key values of its own.

## Measure

1. **Sign in**: choose your name and press **Start**. There is no password.
2. **Connect**: choose the instrument at the top left and press **Connect**. Close the original software first.
3. Type the sample's name, choose a range (*Vis*, *UV–Vis* or *Custom…*) and press **Measure**.
4. LibreUVVis asks for the blank first, then for the sample.

The blank is used again until the settings change or it is an hour old. The next measurement gets the next number by itself.

| Mode | For |
|---|---|
| Spectrum | A scan over the range |
| Single wavelength | Absorbance of many samples at one wavelength, with mean and standard deviation; with a calibration also the concentration |
| Series | Kinetics: one or more wavelengths, or whole spectra, over time |
| Queue | A list of samples: the program asks for each cuvette in turn |

**Calibration** fits a Beer–Lambert line and gives each concentration with its standard error.

**Instrument ▸ Check instrument…** checks noise and drift (every instrument), the wavelength with the deuterium lamp's
lines (GBC UV/VIS 920, PerkinElmer Lambda 750/900) and the absorbance with potassium dichromate (Ph. Eur. 2.2.25), each with a verdict, what it means
for measurements, and a history. Not yet tried on a real instrument.

Details of each mode: [docs/measuring.md](docs/measuring.md).

## Files

Each spectrum is saved as CSV and JCAMP-DX, with a file that holds the settings and the blank used, in
`LibreUVVis/<user>/<date>/` in your home folder. Files are never overwritten. *Export all as one sheet* puts the day's spectra into one CSV.
Users, methods and logs: [docs/files-and-users.md](docs/files-and-users.md).

## What has been tried

| | On the instrument | Not yet on the instrument |
|---|---|---|
| Lambda 750 | Connect, 0 %T, scans | Advanced settings, switching the UV lamp, lamp hours, the standard detector module |
| UV-2101PC | Connect after power-on, self-test, one scan | Everything else |
| GBC UV/VIS 920 | Connect, readings, scans from 190 to 900 nm, stop, cell changer | A certified absorbance standard, a series of samples over the cells |
| UV-3100PC | Connect, baseline, scans, single wavelengths (two instruments) | Time series, auto zero |

The instrument check has been tried on the simulator only. Above about 850 nm the GBC UV/VIS 920 gives little light: use a wide slit. The Windows 7 version has not been tried on a real Windows 7 PC.

## Safety

- LibreUVVis sends only kinds of commands that the original software was seen to send, and for the GBC UV/VIS 920 a few more that were tried
  one by one. Each command is checked against this list just before it is sent.
- It asks you before it sends the first command to an instrument.
- It switches the lamps of the UV-2101PC and the UV lamp of the Lambda 750 only when you ask. The deuterium lamp of the GBC UV/VIS 920
  goes on by itself for wavelengths of 350 nm and below.

## From the command line

`LibreUVVisCLI` does what the window does and prints JSON. It can also operate the open window while you watch. `--port sim` uses the
simulator, and `LibreUVVisCLI instruments` lists the instruments with what is not known about each. All commands, also for AI assistants: [AGENTS.md](AGENTS.md).

## Build

Qt 6.2 or later (with Qt SerialPort) and CMake 3.21 or later:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build
```

[What is new](CHANGELOG.md) · Protocols: [Lambda 750](protocols/perkinelmer-lambda-750.md),
[UV-2101PC](protocols/shimadzu-uv-2101pc.md), [GBC UV/VIS 920](protocols/gbc-920.md),
[UV-3100PC](protocols/vwr-uv-3100pc.md)

C. André Ohlin, Umeå University. MIT licence. The bundled fonts (Inter, JetBrains Mono) are under the SIL Open Font License 1.1.

Not affiliated with or endorsed by any instrument manufacturer; product names are used only to state compatibility. No vendor software or
files are included.
