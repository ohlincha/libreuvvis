# PerkinElmer Lambda 750 / 900: serial protocol

What the vendor software (UV WinLab) and a PerkinElmer Lambda 750 UV/Vis/NIR spectrophotometer say to each other
over RS-232. It was worked out by listening only: a passive tap in the serial cable and
[LibreTap](https://github.com/ohlincha/libretap), during initialisation, a power cycle, and the UV/Vis and NIR
wavelength calibrations (one instrument, 29 November 2026). Nothing was sent to the instrument.

The 750's firmware calls itself **Lambda 900** (version 1.61.00), so the Lambda 900 very likely speaks the same
protocol. Only a 750 has been recorded so far.

**Status.** *Seen* means it appears in the recordings. *Inferred* means it was concluded from the traffic and has
not been confirmed by trying it. No command here has been sent to an instrument by anything other than the vendor
software.

## 1. Physical link

- RS-232, 9600 baud, 8N1, no handshake seen. The instrument has a DB-25 port; the PC side uses a DB-25 to DB-9 cable.
- All printable ASCII, measurement data included.
- Line-oriented: every message ends in `\n` (0x0A).

## 2. Identity

| Query | Answer (seen) |
|---|---|
| `SYST:ID?` | `Lambda 900 UV/VIS/NIR` |
| `SYST:VERS?` | `1.61.00 Lambda 900` |
| `SERV:INST:SERN?` | serial number, e.g. `750L…` on a 750 |
| `DIAG:ACC:NAM?` | fitted accessories, e.g. `RBeamAtt,SBeamAtt,60mm sphere` |
| `SERV:UVLA:LIFET?` | deuterium lamp hours, e.g. `2704.0` |
| `SERV:VISLA:LIFET?` | tungsten lamp hours, e.g. `4111.1` |

`SYST:ID?` cannot tell a 750 from a 900. The serial number's prefix (`750L`) can, as far as is known.

## 3. Message shape

Strict request/response, one line each, and the PC always starts. No checksums, framing bytes or length fields.

From the PC:
- `NODE:SUB?` is a query. The answer is the bare value.
- `NODE:SUB <value>` is a set. The answer is `OK: <FAMILY>`, e.g. `OK: REG`.
- `NODE:SUB:EN` applies the values staged so far.

From the instrument:
- `OK: REG` / `OK: SYST`;
- a bare value: `650.00`, `on`, `auto`, `FRONT`;
- `ERROR: <n>, "<text>"`, e.g. `ERROR: 110, "End of data"`;
- `<phase>,<activity>` in answer to `SYST:STAT?`.

**Set, then commit.** A setting takes effect only with its `:EN`:

```
REG:LAMP:MOD fix
REG:LAMP:POS UV
REG:LAMP:EN
```

`MOD` is `fix` (an explicit value) or `auto` (from a wavelength table, section 6). `DEF` resets a field to its
default. The query form takes ` STA`: `REG:FILT:MOD? STA` → `auto`.

## 4. Status polling

The software sends `SYST:STAT?` about every 150 ms. The answer is `<phase>,<activity>`.

- Phases seen: `Poweron`, `Slit calibration`, `0T calibration`, `Ready`, `Checksum error`.
- Activities during initialisation, in this order:
  1. Setup parameters, then Change grating, Change detector, Change average, Change beam mode (sbr).
  2. Change lamp, Change filter, Change sample beam attenuator, Change reference beam attenuator.
  3. Change common beam mask, Change sample beam (front).
  4. Goto (650.00), Change multiplier gain (100).
  5. Search for slit maximum (about 21 s), then Run slit calibration (about 21 s).
  6. Ready, then 0%T Calibration.
- Numbers in brackets are plain decimals: `Goto (650.00)` is 650.00 nm.

At power-on the instrument and the software go through this once. A recording started after power-on misses it.

## 5. Command families

- **`SYST:`** identity and housekeeping.
  - `ID?`, `VERS?`, `STAT?`, `STOP`.
  - The clock: `SYST:DATE:DAY|MON|YEAR` and `SYST:TIME:HOUR|MIN|SEC`, applied with `SYST:DATE:EN` / `SYST:TIME:EN`.
    The software sets the instrument's clock from the PC.
- **`REG:`** all settings and scan control (table below).
- **`DIAG:`** the actual hardware state.
  - Positions: `DIAG:MONO:POS?`, `DIAG:SLIT:POS?`, `DIAG:CBM:POS?`, `DIAG:SAMP:POS?`.
  - One reading when idle: `DIAG:IDLE:DATA?`.
  - Calibration validity: `DIAG:0TCAL?`, `DIAG:SLITCAL?`, `DIAG:UVVISCAL?`, `DIAG:NIRCAL?`.
- **`SERV:`** service data: `SERV:INST:SERN?`, `SERV:UVLA:LIFET?`, `SERV:VISLA:LIFET?`.

`REG:` subsystems (all seen):

| Subsystem | Meaning | Example |
|---|---|---|
| LAMP | lamp select | `REG:LAMP:POS UV` |
| UVLA / VISLA | deuterium / tungsten lamp on/off | `REG:UVLA:STAT on`, `REG:UVLA:EN` |
| GRAT | grating | `REG:GRAT:POS UVVIS` (or `NIR`) |
| DET | detector | `REG:DET:POS PMT` |
| FILT | order-sorting filter | `REG:FILT:POS 2` |
| SLIT | slit width (nm) | `REG:SLIT:POS 0.150000` |
| AVER | integration time (s) | `REG:AVER:TIME 0.040000` |
| PBS | PbS detector gain | `REG:PBS:GAIN 1` |
| MPLIER | photomultiplier gain | `REG:MPLIER:GAIN 111` |
| BEAM | beam mode | `REG:BEAM:MOD DB` (double beam) / `SBR` (single beam, reference) |
| CBM | common beam mask (%) | `REG:CBM:POS 100` |
| SAMP | sample position | `REG:SAMP:POS front` |
| SBATT / RBATT | sample / reference beam attenuator (%) | `REG:SBATT:POS 100` |
| MONO | monochromator | `REG:MONO:POS 1352.000000`, `REG:MONO:EN` |
| SCAN | scanning | section 7 |
| UVVISCAL | UV/Vis wavelength calibration | section 8 |

## 6. Wavelength tables (DEP)

With `MOD auto`, a subsystem switches at wavelength thresholds from an indexed table: `NUM` entries, numbered from
1. Note the **two spaces** before the value in the indexed form. The tables the software loaded:

```
REG:GRAT:DEP:NUM 2
REG:GRAT:DEP:WAV[1]  3350.000000   REG:GRAT:DEP:POS[1]  NIR
REG:GRAT:DEP:WAV[2]  860.800000    REG:GRAT:DEP:POS[2]  UVVIS
REG:LAMP:DEP:NUM 3
REG:LAMP:DEP:WAV[1]  3350.000000   REG:LAMP:DEP:POS[1]  vis
REG:LAMP:DEP:WAV[2]  319.200000    REG:LAMP:DEP:POS[2]  uv
REG:LAMP:DEP:WAV[3]  150.000000    REG:LAMP:DEP:POS[3]  vis
REG:SLIT:DEP:NUM 2
REG:SLIT:DEP:WAV[1]  3350.000000   REG:SLIT:DEP:POS[1]  servo
REG:SLIT:DEP:WAV[2]  860.800000    REG:SLIT:DEP:POS[2]  2.000000
REG:AVER:DEP:NUM 2
REG:AVER:DEP:WAV[1]  3350.000000   REG:AVER:DEP:TIME[1]  0.200000
REG:AVER:DEP:WAV[2]  860.800000    REG:AVER:DEP:TIME[2]  0.200000
```

This reads as follows (inferred):
- range 150 to 3350 nm;
- the grating changes between UV/Vis and NIR at 860.8 nm;
- the lamp changes between deuterium (UV) and tungsten (Vis) at 319.2 nm.

## 7. Scanning and data

```
REG:SCAN:MODE MONO
REG:SCAN:STA  676.000000     start (nm)
REG:SCAN:INT    0.100000     step (nm)
REG:SCAN:END  636.000000     end (nm)
REG:SCAN:RUN                 (REG:SCAN:EN was also seen in the same place)
REG:SCAN:DATA?               polled repeatedly
```

- **Data:** `REG:SCAN:DATA?` returns comma-separated ASCII decimals in batches of varying size (1 to 18 values
  seen), e.g. `0.002874,0.000181,0.000699,0.000194,-0.000362`. The scan ends with `ERROR: 110, "End of data"`.
- **Number of points:** (STA − END) / INT + 1, e.g. 676 → 636 nm at 0.1 nm gives 401. The scans seen ran downward.
- **Idle:** `DIAG:IDLE:DATA?` gives one reading when idle.
- **Unknown:** what the values are (absorbance, %T or raw signal). That needs a sample scan next to the vendor
  software's saved result file.

## 8. Wavelength calibration

**UV/Vis**, started when the software reports the wavelength out of range:

```
REG:UVVISCAL:MOD?
REG:UVVISCAL:OFF 0.000000        reset the offset
REG:UVVISCAL:MOD SEARCH2PEAKS
REG:UVVISCAL:EN
```

- **Two scans** around the deuterium line at 656.1 nm: coarse, 676.00 → 636.00 nm at 0.10 nm (401 points); fine,
  657.10 → 655.79 nm at 0.01 nm (132 points).
- **Results:** `REG:UVVISCAL:OFF` holds the fitted offset. `REG:UVVISCAL:SAVE` stores a finished calibration in the
  instrument.
- **Report:** `DIAG:UVVISCAL?` answers semicolon-separated:

```
Date: 2026/11/29 15:38:57;Factor: 0.00995176;Offset: -1857;D2-Peak 656.1 Pass 1: pass(Peak:656.30nm,Energy:0.569E,Slit:1.00nm,Gain:91);D2-Peak 656.1 Pass 2: pass(Peak:656.43nm,Energy:0.639E,Slit:0.10nm,Gain:155);Peak 0.0 Pass 1: pass(Peak:0.33nm,Energy:0.303E,Slit:1.00nm,Gain:39);Peak 0.0 Pass 2: pass(Peak:0.33nm,Energy:0.534E,Slit:0.10nm,Gain:65);
```

**NIR** (the recording ends before `DIAG:NIRCAL?`):

```
REG:MONO:POS 1352.000000
REG:MONO:EN
DIAG:MONO:POS?
REG:MONO:POS 1313.600000
REG:SCAN:STA 1313.600000
REG:SCAN:INT    0.040000
REG:SCAN:END 1311.760000
REG:SCAN:EN
```

That is 47 points around 1312.2 nm = 2 × 656.1 nm, the second order of the same deuterium line (inferred).

## 9. Notes for software

- Poll `SYST:STAT?` and wait for `Ready` before scanning. Initialisation takes about a minute.
- Every set needs its `:EN`; check each `OK: …`.
- Treat `ERROR: 110, "End of data"` as the normal end of `REG:SCAN:DATA?`, not as a failure.
- Once, after a power cut while the software was polling, the instrument reported a `Checksum error` phase for
  about 15 s after power-on, then initialised normally. This happened once and the cause is not known.

## 10. Not yet known

- Sample scans, and what the data values mean (section 7).
- Deliberate setting changes, one at a time, to confirm the value formats and ranges of each `REG:` field.
- The full NIR calibration and its `DIAG:NIRCAL?` report.
- Whether a Lambda 900 answers identically (very likely, from the firmware name).
- **Safety:** the tungsten and deuterium lamps (`REG:VISLA`, `REG:UVLA`) are inside the instrument. Moving parts
  (monochromator, grating, filters, attenuators, sample position) are driven by `REG:` commands. Don't send anything
  while the sample compartment is open, and send nothing that the vendor software has not been seen to send.

## Recording notes

For anyone repeating the capture with a two-adapter tap:
- Start recording **before** switching the instrument and the software on; the handshake happens once.
- Work out which adapter carries which side from the traffic: the side that sends `SYST:STAT?` is the PC.
- After a serial port is reopened, some USB-serial adapters replay their last received line thousands of times
  (about 1 MB within 2 s, impossible at 9600 baud). That is not instrument traffic. LibreTap 0.1.6 and later set
  such bytes aside and say so.
