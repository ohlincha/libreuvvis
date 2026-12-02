# Shimadzu UV-2101PC: serial protocol

What the vendor program and a Shimadzu **UV-2101PC** UV/Vis spectrophotometer say to each other over RS-232. It was
worked out from one session (30 November 2026, 8 min 42 s) recorded on the instrument PC with Tick (the LibreTap
recorder for old Windows PCs), which records the vendor program's own serial calls and the screen, and from two
passive-tap recordings on 1 December 2026 (a cold Photometer On, 9 min; and 55 min with 31 marked operator actions:
scans at every speed and interval, every slit, auto zero, baseline, stop, ordinates, go to, lamp status). Section 12
has what the second day added; it overrides the older sections where they differ.

The instrument was earlier thought to be a standalone UV-2100; the vendor program's window title says
`UV-2101PC - Rev.A(7D 4F)`: the PC-controlled model. The vendor program is a 16-bit DOS program (running under
NTVDM on Windows 2000); its serial I/O goes through NTVDM, which is what Tick listened to.

**Status.** *Seen* means it appears in the recording. *Inferred* means it was concluded from the traffic, the screen
or the vendor's saved files and has not been confirmed by trying it. LibreUVVis implements this protocol
(`src/core/shimadzu.cpp`) and was **tested 2026-12-02: cold connect, self-test, one scan** (LibreUVVis 0.6.1 on Frankie: ESC EOT -> NAK, Photometer On, all
12 self-test steps passed in 275.5 s, then a scan). Everything else is untested on the real instrument.

## 1. Physical link (seen)

- RS-232 on COM1: **9600 baud, 7 data bits, odd parity, 1 stop bit**, RTS on, DTR on, no flow control (from the
  vendor program's own `SetCommState` call).
- Received bytes may carry the parity bit in bit 7; strip it.
- A passive tap on pins 2/3/5 works between the PC and the PC end of Shimadzu's cable 220-92134-01 (seen
  2026-12-01, both directions). The tap on 2026-11-30 heard nothing; where it sat that day is the likely reason.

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

Right after `IM0` the PC reads the lamp state, then sends its setup:

```
Y  -> Y1           WI lamp state (section 12; not a handshake)
Z  -> Z1           D2 lamp state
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
| 1 | `Y`, `Z` | `Y1`, `Z1` | WI and D2 lamp state (section 12) |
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
| 0x00 | uint16 ×4 | 1, 2, 1–4, 5 | 1; ordinate (2 Abs, section 12); scan speed 1–4; 5 (slit S5?) |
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

- What `U4000` means, and what the slits "(02)"/"(05)" (`S8`/`S9`) are physically (section 13 has the rest).
- `S` (bare, before every PopUp Scan) and `Q` (CPS cell changer query, before Time Course): what they answer. `@`
  (probably a CPS cell move). Frankie has no CPS (confirmed 2026-12-01), so these do not matter there.
- Whether `?` ever answers anything but `?0` (busy, error).
- What the instrument does with a bad checksum (NAK? silence?).
- Lamp commands are now known (section 12) but **LibreUVVis never switches a lamp**; it only reads their state.

## 11. Safety

The instrument has a deuterium (UV) lamp. LibreUVVis sends only payloads the vendor program was seen to send
(`shimadzu::checkPayload`): the queries, `C`, the Photometer On frames, `J1`–`J4`, `S0`–`S7`, `V1`/`V2`, `X`, `U`,
the instrument-parameter block (`H`/`K` within UVPC's ranges, `(0`/`(1`, `#00`/`#01`, `&0`/`&1`; only on the
operator's "Instrument settings" command), `W`/`L…[1-6]`/`M…` with wavelengths 190.0–900.0 nm (scans downward), and
nothing until the operator has agreed. Never: `Y0`/`Y1`/`Z0`/`Z1` (lamps), `V3` and `P0 G0 %0` (Energy mode, which
switches D2 off), `S8`/`S9`, `#80` (bench lock), `T` (sipper), `Q`/`@` (CPS). `Y` and `Z` (lamp state queries) only after the photometer is initialised: **`Y` sent
to an uninitialised instrument hangs it until it is switched off** (seen twice, 2026-12-01).

## 12. What 1 December 2026 added (tap, both directions; V = seen for a marked operator action)

**Control bytes.** NAK = 0x15 also occurs (below). The instrument answers a set without an action with `ACK EOT`
in one packet; with an action (move, slit, lamp, auto zero) the `EOT` comes when it is done. (V)

**Connect.** (V)
```
cold (photometer off):   PC ESC EOT -> NAK;  C -> C1 (sent twice);  AHello Out There! -> the same echoed;
                         B -> B1;  I -> ACK, then without ENQ: IA0 (+0.8 s), I@Rev.A(7D 4F) (+3 s), IB0 .. IM0
                         over about 4.5 min (section 4);  then Y, Z;  then the settings block
warm (initialised):      PC ESC EOT -> ACK;  C -> C1;  Y -> Y1;  Z -> Z0 or Z1;  then idle polling
```
The vendor program sends nothing before Photometer On, nothing for Photometer Off, and a bare `ESC` when it exits.
For the first seconds after power-on the instrument does not ACK an ENQ.

**Lamps.** `Y`/`Z` are **not** a handshake: `Y` = WI (tungsten) lamp state, `Y0`/`Y1` off/on; `Z` = D2 lamp,
`Z0`/`Z1` off/on (`Z1`: EOT after 5.0 s, ignition). Once D2 reported off about 40 s after `Z1` with no `Z0` sent. (V)

**Settings block** (sent on every OK in Spectrum Parameters): `V2`, `J1`, `S5`, `W1f40`, then `W`, `V`, `J1`; on a
later OK also `H0e10`, `K206c`, `(0`, `#01`, `&0`, then `W`, `V`, `J1`. (V)
- `V<n>` ordinate: `V1` %T (also %R: identical on the wire), `V2` Abs, `V3` Energy (followed by `P0`, `G0`, `Z0`,
  `Y1`, `%0`; `Z0` switches D2 off). With `V1` the values are T as a fraction × 65536. (V)
- `J<n>` scan speed: `J1` fast, `J2` medium, `J3` slow, `J4` very slow (all four seen). (V)
- `S<n>` slit: `S0`..`S9` = 0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0, 5.0, "(02)", "(05)" nm (all ten; EOT after
  0.4–3.5 s). (V)
- `W<4 hex>`: go to; written lower case (`W1f40`) and upper case (`W1388`) by the vendor program. (V)

**Scan.** `ESC ENQ J<speed>`, then `L <start 4 hex> <end 4 hex> <interval digit>`: interval `1`..`6` = 0.05, 0.1,
0.2, 0.5, 1.0, 2.0 nm (all six; exact point counts, e.g. 201/101/51/21/11/6 for 10 nm). n = (start − end)/interval
+ 1. The vendor's "Auto" interval picks one from the range (0.5 nm for 400 nm). Afterwards `W<start>`. (V)

**Stop.** The PC answers a data frame with `ESC ENQ` instead of `ACK`; the instrument ACKs and the stream stops; the
PC sends `W<start>` (EOT after 2.6 s). The vendor program saved the stopped scan with all 801 points; only 153 came
from the instrument. (V)

**Baseline.** `ESC ENQ J1`, then `M<start><end>`: `M` progress frames 1.6 nm apart every 0.233 s, EOT, then
`U` -> `U4000`. Scans afterwards come out corrected in the instrument (sloped 0.009–0.028 A became flat). (V)

**.SPC.** Word at 0x02 = ordinate (2 Abs, 1 %T, 4 %R, 3 Energy), word at 0x04 = speed 1–4, word at 0x06 = 5 in all
files (slit S5?). Abs files hold wire/65536 exactly; %T/%R/Energy files hold wire/65536 × 100. Energy files have 8
zero bytes inserted at 0x64: time at 0x6C, count at 0x7E, data at 0x80 (file size − 4·count works for both). (V)

## 13. Meanings from the vendor program in emulation (2026-12-01)

UVPC 3.9 (Frankie's copy, Win16) was run in a Windows XP VM against `LibreUVVisCLI emulate --instrument uv2101pc`
and each setting was changed on its own while the commands were logged. **E** = seen from UVPC in emulation only
(the meaning is certain from the dialog; how the instrument reacts is not yet seen). Photometer On and the
connect sequence in emulation were byte-for-byte the real recording's, which checks the emulator.

| Command | Meaning | Source |
|---|---|---|
| `Y0` / `Y1` | WI (tungsten) lamp off / on (System Utilities, Lamp Status) | E |
| `Z0` / `Z1` | D2 lamp off / on | E |
| `H%04x` | light-source change wavelength, tenths of nm (`H0e10` = 360.0, `H0d48` = 340.0; range 282–393 nm) | E |
| `K%04x` | detector change wavelength (`K206c` = 830.0, `K1f40` = 800.0; range 750–895 nm) | E |
| `(0` / `(1` | S/R exchange normal / inverse | E |
| `#01 &0` / `#01 &1` / `#00` | detector lock PM / AUX / Auto (`#01` = locked, `&` = which detector; `#00` = automatic change at the `K` wavelength). Frankie's vendor setting is PM (`#01 &0`, also in the real recording) | E |
| `#80` | **System Lock: locks the optical bench for transport.** UVPC then demands Photometer Off. Never send. | E |
| `V1` | T% **and** R% (same command; R% differs only in the file, word@2 = 4) | E |
| `V2` / `V3` | Abs / Energy | seen + E |
| `S8` / `S9` | slit "(02)" / "(05)" | E |
| `P%d` | AUX detector gain 0–3 (Energy mode) | E |
| `G%d` | PM gain 0–7 (Energy mode) | E |
| `Z0 Y1 %0` / `Y0 Z1 %1` / `Y0 Z0` | Energy-mode lamp WI / D2 / OFF: **UVPC switches the other lamp off** | seen (WI) + E |
| `V3 %0 Y1 W0000` | Set Zero Order Light (energy mode, grating to 0 nm; UVPC warns to protect the detectors) | E |
| `T<speed><time>` | sipper: speed 1–3 (fast/medium/slow), time as a signed byte in hex (`T104` = fast 4 s, `T2FB` = medium −5 s, i.e. purge direction) | E |
| `L…5` with `J1` | PopUp Scan "Rapid" = Fast at 1.0 nm sampling (there is no faster speed command) | E |

Order on leaving Energy mode: UVPC sends `V2` etc. but **does not switch the lamps back on**, so a lamp switched off
for Energy mode stays off. Photometer Off sends nothing (UVPC just stops talking). Energy settings are sent when the
Parameters dialog closes (`V3 J1 S5 W… W V J1 P G <lamp set> W V J1`), not at scan start.
