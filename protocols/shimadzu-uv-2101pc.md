# Shimadzu UV-2101PC: serial protocol

What the vendor program and a Shimadzu **UV-2101PC** UV/Vis spectrophotometer say to each other over RS-232. It was
worked out from one session (30 November 2026, 8 min 42 s) recorded on the instrument PC with Tick (the LibreTap
recorder for old Windows PCs), which records the vendor program's own serial calls and the screen. Nothing was sent
to the instrument by anything other than the vendor program.

The instrument was earlier thought to be a standalone UV-2100; the vendor program's window title says
`UV-2101PC - Rev.A(7D 4F)`: the PC-controlled model. The vendor program is a 16-bit DOS program (running under
NTVDM on Windows 2000); its serial I/O goes through NTVDM, which is what Tick listened to.

**Status.** *Seen* means it appears in the recording. *Inferred* means it was concluded from the traffic, the screen
or the vendor's saved files and has not been confirmed by trying it. LibreUVVis implements this protocol
(`src/core/shimadzu.cpp`) but is **untested on the real instrument**.

## 1. Physical link (seen)

- RS-232 on COM1: **9600 baud, 7 data bits, odd parity, 1 stop bit**, RTS on, DTR on, no flow control (from the
  vendor program's own `SetCommState` call).
- Received bytes may carry the parity bit in bit 7; strip it.
- A plain passive tap on DB-9 pins 2/3/5 heard nothing at all on this instrument (no bytes at any baud rate): the
  cable is a model-specific Shimadzu part and its pinout is probably not the standard one. Recording on the PC
  (Tick) worked.

## 2. Framing (seen, 586 of 586 frames)

```
PC -> instrument:   ENQ                      instrument: ACK
PC -> instrument:   <payload> <checksum> NUL instrument: ACK
then either
  instrument:  ENQ                (PC: ACK)
  instrument:  <payload> <checksum> NUL   (PC: ACK)     one or more frames
  instrument:  EOT                (PC: ACK)
or, for a command without an answer,
  instrument:  EOT                (PC: ACK)  when the action is done (seconds later for a move or a scan)
```

`ENQ` = 0x05, `ACK` = 0x06, `EOT` = 0x04, `NUL` = 0x00, `ESC` = 0x1B. Payloads are printable ASCII.

**Checksum:** `(sum of the payload bytes & 0x3F) | 0x40`, one byte in 0x40–0x7F. It verified on all 303 PC frames
and 283 instrument frames. A one-character payload therefore has itself as checksum (`YY`, `RR`), and:

| payload | sum | checksum |
|---|---|---|
| `Y` | 0x59 | `Y` |
| `V2` | 0x88 | `H` (0x48) |
| `W1f40` | 0x152 | `R` (0x52) |
| `?` | 0x3F | DEL (0x7F) |
| `L1F400FA04` | | `B` |

Other details (seen):
- The PC sends **ESC immediately before the ENQ** of the first command of an action (before `J1` ahead of a scan or
  a baseline, before `X`), and once when the program exits.
- The PC ACKs every frame, every ENQ and every EOT from the instrument; ACK is by far the most common byte.
- During the power-on self-test the instrument sends frames **without ENQ** (section 4); the PC ACKs them.
- The PC writes some payloads in lower case (`W1f40`, `H0e10`, `K206c`) and others in upper case (`L1F400FA04`,
  `M1F400FA0`); the instrument answers in upper case.

## 3. Numbers (seen)

- **Wavelengths:** 4 hex digits in tenths of a nanometre. `1F40` = 8000 = 800.0 nm, `0FA0` = 400.0 nm.
- **Photometric values:** 6 hex digits, **signed 24-bit** (two's complement). **value / 65536 = absorbance.**
  `0000DD` = 221 → 0.00337 A; `FFFF23` = −221 → −0.00337 A.
  - For scan data (`L` frames) this is exact: the 801 values of the recorded scan, divided by 65536, equal the 801
    float32 values of the file the vendor program saved from that scan (difference 0.0).
  - For the live reading (`R`): the same scale matches the screen's readout at 800.0 nm (−0.003 to −0.005 A against
    R/65536 between −0.0035 and −0.0047). Inferred from the screen.

## 4. Start-up (seen, meanings from the screen)

After the photometer is switched on (vendor program: System Utilities ▸ Photometer On), the instrument runs a
12-step self-test lasting about 270 s. Each step reports as an unsolicited frame **without ENQ**:
`I<step><result>`, steps `B` to `M`, result `0` = passed (all twelve passed in the recording). The steps in the
order the screen lists them (the mapping letter → step is inferred from that order):

| frame | step |
|---|---|
| `IB0` | LSI initialization |
| `IC0` | ROM check |
| `ID0` | RAM check |
| `IE0` | filter motor |
| `IF0` | slit motor |
| `IG0` | light source motor |
| `IH0` | scan motor |
| `II0` | WI (tungsten) lamp energy |
| `IJ0` | WI maximum position |
| `IK0` | D2 lamp energy |
| `IL0` | D2 maximum position |
| `IM0` | wavelength origin search |

Right after `IM0` the PC sends the handshake, then its setup:

```
Y  -> Y1           handshake
Z  -> Z1
V2                 (no answer)          meaning unknown
J1                 (no answer)          meaning unknown; sent before every action
S5                 (EOT after 3.5 s)    inferred: slit 1.0 nm (section 6)
W1f40              (EOT after 3 s)      go to 800.0 nm
W  -> W1F40        wavelength query
V  -> V2
J1
H0e10              light source change wavelength 360.0 nm (inferred)
K206c              detector change wavelength 830.0 nm (inferred)
(0                 unknown
#01                unknown
&0                 unknown
W, V, J1           (twice)
```

then the idle loop.

## 5. Commands (seen from the PC, whole session)

| count | payload | answer | meaning |
|---|---|---|---|
| 154 | `R` | `R` + 6 hex | live photometric value (absorbance × 65536); seen |
| 113 | `?` | `?0` | status; `0` throughout, while idle (inferred: ready) |
| 9 | `J1` | – | before each action; unknown |
| 6 | `W` | `W` + 4 hex | current wavelength; seen |
| 6 | `V` | `V2` | unknown |
| 2 | `W1f40` | – (EOT when there) | go to 800.0 nm; seen |
| 1 | `Y`, `Z` | `Y1`, `Z1` | handshake |
| 1 | `V2` | – | unknown |
| 1 | `S5`, `H0e10`, `K206c`, `(0`, `#01`, `&0` | – | setup (section 6) |
| 1 | `L1F400FA04` | `L` frames | **sample scan 800.0 → 400.0 nm** (section 7) |
| 1 | `X` | – (EOT after 2.4 s) | **auto zero** (section 8; from the screen and the R values) |
| 1 | `M1F400FA0` | `M` frames | **baseline scan** 800.0 → 400.0 nm (section 8) |
| 1 | `U` | `U4000` | sent after the baseline; ends it (inferred) |

**Idle loop (seen):** `?` → `?0`, then `R` → `R…`, about every 0.5 s. `W`, `V`, `J1` before actions.

## 6. Settings

Seen on the screen in this session:
- *Spectrum Parameters:* ordinate Abs, scale 0.000–2.500, 800.0 → 400.0 nm, scan speed **Fast**, slit **1.0 nm**,
  sampling interval **Auto**.
- *Instrument Parameters:* light source change **360.0 nm**, detector change **830.0 nm**, S/R exchange Normal,
  detector lock PM.

Inferred mapping:
- `H0e10`: 0x0E10 = 3600 → light source change at **360.0 nm**.
- `K206c`: 0x206C = 8300 → detector change at **830.0 nm**.
- `S5`: slit **1.0 nm**, probably the index into the slit list 0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0, 5.0, (02), (05)
  (index from 0). Only `S5` was seen.
- `(0`, `#01`, `&0`: probably S/R exchange, detector lock and one more instrument parameter. Unknown.
- The trailing `4` of `L1F400FA04`: scan speed or sampling interval (unknown). With "Auto" sampling, 800 → 400 nm gave
  801 points (0.5 nm).
- `V2`, `J1`: unknown.

## 7. Sample scan (seen)

```
PC:  ESC ENQ  J1                         (EOT)
PC:  ENQ  L1F400FA04                     L <start 4 hex> <end 4 hex> 4
instrument: ACK, then 0.55 s later ENQ, then 801 frames L<6 hex>, one about every 38 ms, each ACKed, then EOT
PC:  W1f40                               back to the start wavelength (EOT after 11 s)
```

- Values are absorbance × 65536 (section 3), from the start wavelength downward. The instrument sends no
  wavelengths: point *i* of *n* is at `start + (end − start)·i/(n − 1)`; here 0.5 nm apart.
- 400 nm at "Fast" took 31 s.
- No `?`/`R` polling during the scan. No stop was used, so no stop command is known.

## 8. Auto zero and baseline

```
PC:  ESC ENQ  X                          (EOT 2.4 s later)
...  W, V, J1, ?/R polling
PC:  ESC ENQ  J1
PC:  ENQ  M1F400FA0                      M <start> <end>
instrument: ENQ, then M<4 hex> positions every ~0.23 s, 1.6 nm apart: M1F50 (801.6 nm) ... M0F90 (399.2 nm);
            EOT 11.5 s after the last one
PC:  U  ->  U4000
```

- `M` is the **baseline** scan: the screen shows the Baseline button pressed and the position display counting down
  while the `M` frames arrive. The instrument reports only positions and keeps the baseline itself; the `R` values
  afterwards sit around zero. `U` → `U4000` follows the baseline (meaning of `U4000` unknown). Inferred from the
  screen.
- `X` is **auto zero** (from the screen and the traffic): the mouse pointer is on the Auto Zero button at 377.9 s,
  `X` goes out at 378.2 s, and the instrument's own `R` value drops right after it from `0000B3` (+0.0027 A) to −39
  (−0.0006 A), the display from 0.004 A to −0.001 A. The zeroing happens in the instrument, not in the PC. Baseline is
  a separate button pressed about 6 s later (display: "Slewing - Stand By", then the position reports).

## 9. The vendor's files (.SPC)

The vendor program saves spectra as `NAME.SPC` (eight files checked: 801 and 1151 points, from 2007 and 2026).
Little-endian. Seen in all eight; meanings of the starred fields inferred:

| offset | type | value | meaning |
|---|---|---|---|
| 0x00 | uint16 ×4 | 1, 2, 1 or 2, 5 | unknown (word 3 was 1 in 2026, 2 in 2007) |
| 0x0A | float32 | 800.0 | start wavelength (nm) |
| 0x0E | float32 | 400.0 / 225.0 | end wavelength (nm) |
| 0x12 | float32 | 2.5 | ordinate scale top* |
| 0x16 | float32 | 0.0 | ordinate scale bottom* |
| 0x1A | uint16 | 2 | unknown |
| 0x25 | byte | 5 | unknown |
| 0x27 | char[] | `test` or empty | comment entered when saving*, NUL-terminated |
| 0x64 | char[] | `13:48\0` `29\0` `11/30/26\0` | time HH:MM, seconds, date MM/DD/YY |
| 0x76 | uint16 | 801 | number of points |
| 0x78 | float32 × n | | absorbance, from start to end |

File size = 0x78 + 4·n exactly. The interval is not stored: (start − end)/(n − 1) (0.5 nm in all eight).

## 10. Not known yet

- A **stop** command during a scan.
- Commands for **slit** (other than `S5`), **scan speed**, **sampling interval** and **ordinate mode**; what
  `(0`, `#01`, `&0`, `V2`, `J1` and the `4` in `L…4` mean.
- Whether `?` ever answers anything but `?0` (busy, error).
- What the instrument does with a bad checksum (NAK? silence?).
- The lamp and photometer on/off commands (System Utilities has WI/D2 lamp check boxes). **Never send lamp or
  photometer commands**; LibreUVVis has none.

## 11. Safety

The instrument has a deuterium (UV) lamp. LibreUVVis sends only the payloads listed in section 5, with wavelengths
only in the seen forms (`W` lower case, `L…4` and `M…` upper case, 190.0–900.0 nm, scans downward), and nothing
until the operator has agreed.
