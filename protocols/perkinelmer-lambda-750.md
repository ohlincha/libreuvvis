# PerkinElmer Lambda 750 / 900: serial protocol

What the vendor software (UV WinLab, through its server process that owns the port) and a PerkinElmer Lambda 750
UV/Vis/NIR spectrophotometer say to each other over RS-232. It was worked out by listening only: a passive tap in the
serial cable and [LibreTap](https://github.com/ohlincha/libretap) (29 November 2026: initialisation, a power cycle,
the UV/Vis and NIR wavelength calibrations), and on 30 November a cold start, setting changes and sample scans,
recorded both with the tap and with Tick on the instrument PC (Tick records the vendor program's own serial calls
and the screen). Nothing was sent to the instrument by anything else.

The 750's firmware calls itself **Lambda 900** (version 1.61.00), so the Lambda 900 very likely speaks the same
protocol. Only a 750 has been recorded so far.

**Status.** *Seen* means it appears in the recordings. *Inferred* means it was concluded from the traffic or the
screen and has not been confirmed by trying it. LibreUVVis implements this protocol (`src/core/lambda.cpp`) but is
was **first used on the real instrument on 2026-12-02** (LibreUVVis 0.6.5: connect, 0 %T, scans). That run
showed that a scan must be read on to ERROR 110 "End of data" before anything else, as the vendor software does:
0.6.5 parked the monochromator after the last point, the instrument kept the scan as running, and every later
REG:SCAN:RUN answered ERROR 140 "Scan already running" (REG:SCAN:DATA? then went unanswered). 0.6.7 drains to
ERROR 110, stops with the vendor's full sequence (SYST:STOP, OK: SYST, ERROR 111, SYST:STOP, OK: SYST, ERROR 110),
and skips late replies; untested on the instrument.

## 1. Physical link (seen)

- RS-232, **9600 baud, 8N1**. The vendor program sets RTS on, DTR on, and XON/XOFF flow control (0x11/0x13); neither
  0x11 nor 0x13 ever appeared, so it is configured but never used.
- The instrument has a DB-25 port; the PC side uses a DB-25 to DB-9 cable.
- The sample compartment (photographed on Banshee, 2026-12-02) is one box with two cell holders one behind the other,
  each with its own pair of beam windows in the side walls: one holder for the sample, one for the blank/reference
  (double beam). There is no second sample compartment.
- The lab calls the two holders **A** (nearer the front of the instrument) and **B** (the interior one). A is in the sample beam,
  **B in the reference beam** (Banshee 2026-12-03: dye in A gives a positive
  band at 431 nm, dye in B the mirror image; blank with both holders empty).
- With the vendor start-up block sent at connect (0.6.13+), the 511–557 nm step seen earlier is gone (largest
  point-to-point jump 0.0035 A); the flat scan of 2026-12-02 (0.6.7) was taken with the compartment state unset.
- All printable ASCII, measurement data included. Every message ends in LF (0x0A); **no CR** anywhere.

## 2. Identity (seen)

| Query | Answer |
|---|---|
| `SYST:ID?` | `Lambda 900 UV/VIS/NIR` |
| `SYST:VERS?` | `1.61.00 Lambda 900` |
| `SERV:INST:SERN?` | serial number, beginning `750L` on a 750 |
| `DIAG:ACC:NAM?` | fitted accessories; the third item names the detector module: `RBeamAtt,SBeamAtt,60mm sphere` (sphere) or `RBeamAtt,SBeamAtt,uv/vis/nir detector` (standard 2D module) |
| `SERV:UVLA:LIFET?` | deuterium lamp hours, e.g. `2704.1` |
| `SERV:VISLA:LIFET?` | tungsten lamp hours, e.g. `4111.1` |

`SYST:ID?` cannot tell a 750 from a 900; the serial number's prefix can, as far as is known.

## 3. Message shape (seen)

Strict request/response, one line each, and the PC always starts, with one exception: errors can arrive
unasked (section 8). No checksums, framing bytes or length fields.

From the PC:
- `NODE:SUB?` is a query; the answer is the bare value. Some queries take an argument: `REG:FILT:MOD? STA` → `auto`.
- `NODE:SUB <value>` stages a setting; the answer is `OK: <FAMILY>` (`OK: REG`, `OK: SYST`, `OK: SERV`) within ms.
- `NODE:SUB:EN` applies what was staged. **`:EN` answers only when the hardware has arrived**: 9 s for an 800 →
  500 nm move, 17 s for 1000 nm; the PC sends nothing meanwhile. Silence after `:EN` means working, not hung.
- `DEF` resets a field to its default: `REG:FILT:MOD DEF`.

From the instrument: `OK: …`; a bare value (`650.00`, `on`, `FRONT`); `ERROR: <n>, "<text>"`; `<phase>,<activity>`
in answer to `SYST:STAT?`.

```
REG:MONO:POS 500.000000   -> OK: REG   (2 ms)
REG:MONO:EN               -> OK: REG   (9.07 s)
DIAG:MONO:POS?            -> 500.00
```

**`REG:` is what was asked for, `DIAG:` is what the hardware did** (seen): after setting the slit to 2.00 nm,
`DIAG:SLIT:POS?` answered `2.01`.

## 4. Start-up and status (seen)

The vendor program's first bytes on the link are `SYST:STOP` twice (its standard stop, sent defensively; when
nothing is running each gets only `OK: SYST`, seen), then
`SYST:STAT?` about every 150 ms until `Ready`. The answer is `<phase>,<activity>`.

- Phases seen: `Poweron`, `Slit calibration`, `0T calibration`, `Ready`, `Checksum error`.
- Activities during initialisation, in order: Setup parameters, Change grating, Change detector, Change average,
  Change beam mode (sbr), Change lamp, Change filter, Change sample beam attenuator, Change reference beam attenuator,
  Change common beam mask, Change sample beam (front), Goto (650.00), Change multiplier gain (100), Search for slit
  maximum (~21 s), Run slit calibration (~21 s), Ready, 0%T Calibration. Numbers in brackets are plain decimals.
- Then identity (section 2), the accessory probe (`SERV:IICB…`, section 10), lamp hours, the hardware tables
  (section 6), the clock (`SYST:TIME:HOUR|MIN|SEC`, `SYST:DATE:YEAR|MON|DAY`, `…:EN`: the PC sets the instrument's
  clock), and the calibration reports `DIAG:0TCAL?`, `DIAG:SLITCAL?`, `DIAG:UVVISCAL?`, `DIAG:NIRCAL?`.

**Idle loop** (seen), about every 1.2 s: `DIAG:IDLE:DATA?` (a live reading), `DIAG:MONO:POS?`, `DIAG:SLIT:POS?`,
`DIAG:CBM:POS?`. `SYST:STAT?` is polled only during initialisation.

Once, after a power cut while the software was polling, the instrument reported a `Checksum error` phase for about
15 s after power-on, then initialised normally. Cause unknown.

## 5. Command families (seen)

- **`SYST:`** `ID?`, `VERS?`, `STAT?`, `STOP`, the clock.
- **`REG:`** settings and scan control:

| Subsystem | Meaning | Example |
|---|---|---|
| LAMP | lamp selection (table) | `REG:LAMP:MOD auto`, `REG:LAMP:EN` |
| UVLA / VISLA | deuterium / tungsten lamp | `REG:UVLA:STAT? STA` → `on`; `REG:UVLA:EN` |
| GRAT | grating | `REG:GRAT:DEP:POS[2]  UVVIS` |
| DET | detector | `REG:DET:DEP:POS[2]  PMT` (PBS above 860.8 nm) |
| FILT | order-sorting filter | `REG:FILT:MOD DEF` |
| SLIT | slit width (nm) | `REG:SLIT:DEP:POS[2]  2.000000` |
| AVER | response (integration) time (s) | `REG:AVER:DEP:TIME[1]  0.200000` |
| PBS | PbS detector gain | `REG:PBS:MOD fix`, `REG:PBS:GAIN 1` |
| MPLIER | photomultiplier gain | `REG:MPLIER:GAIN 30` |
| BEAM | beam mode | `REG:BEAM:MOD DB` (double beam) |
| CBM | common beam mask (%) | `REG:CBM:MOD fix`, `REG:CBM:POS 100` |
| SAMP | sample position | `REG:SAMP:POS front` |
| SBATT / RBATT | sample / reference beam attenuator (%) | `REG:SBATT:MOD fix`, `REG:SBATT:POS 100` |
| MONO | monochromator | `REG:MONO:POS 500.000000`, `REG:MONO:EN`, `REG:MONO:IN` |
| 0TCAL | 0 %T (auto zero) | `REG:0TCAL:MOD MEASURE`, `REG:0TCAL:EN`, `REG:0TCAL:SAVE` |
| SCAN | scanning | section 7 |
| UVVISCAL | wavelength calibration | section 9 |

- **`DIAG:`** the actual hardware state: `DIAG:MONO:POS?`, `DIAG:SLIT:POS?`, `DIAG:CBM:POS?`, `DIAG:SAMP:POS?`,
  `DIAG:IDLE:DATA?`, and calibration reports `DIAG:0TCAL?`, `DIAG:SLITCAL?`, `DIAG:UVVISCAL?`, `DIAG:NIRCAL?`.
- **`SERV:`** service: `SERV:INST:SERN?`, lamp hours, and `SERV:IICB:…` (section 10).

## 6. Wavelength tables (DEP)

With `MOD auto`, a subsystem switches by itself at wavelength thresholds from a table: `NUM`, then `WAV[i]` and
`POS[i]` (or `TIME[i]`) pairs in **descending** wavelength, then `:EN`. Entry *i* applies from `WAV[i]` down to
`WAV[i+1]`. Note the **two spaces** before the value in the indexed form (seen). The PC loads the tables at connect;
the instrument then changes grating, detector, lamp and filter during a scan **with no command from the PC** (seen:
a scan across 860.8 nm and one across 319.2 nm carried no commands at all).

| table | NUM | entries (seen) |
|---|---|---|
| `REG:SLIT:DEP` | 2 | 3350 → `servo` (the PbS/NIR slit) · 860.8 → `2.000000` (the PMT/UV-Vis slit, nm) |
| `REG:GRAT:DEP` | 2 | 3350 → `NIR` · 860.8 → `UVVIS` |
| `REG:DET:DEP` | 2 | 3350 → `PBS` · 860.8 → `PMT` |
| `REG:AVER:DEP` | 2 | 3350 → `TIME 0.200000` · 860.8 → `TIME 0.200000` (s) |
| `REG:LAMP:DEP` | 3 | 3350 → `vis` · 319.2 → `uv` · 150 → `vis` |
| `REG:FILT:DEP` | 10 | 3350, 2680.8, 1670.4, 1190.4, 810.4, 690.4, 562.4, 379.2, 319.2, 150 → 10 … 1 (set with `DEF`) |

```
REG:SLIT:MOD auto
REG:SLIT:DEP:NUM 2
REG:SLIT:DEP:WAV[1]  3350.000000
REG:SLIT:DEP:POS[1]  servo
REG:SLIT:DEP:WAV[2]  860.800000
REG:SLIT:DEP:POS[2]  2.000000
REG:SLIT:EN
```

- **Slit (seen):** the operator changed 2.00 → 1.9 nm; the two slit blocks differed only in `POS[2]`, and
  `DIAG:SLIT:POS?` then read `1.90`. Above 860.8 nm the servo slit reads 12.94–20.00 (it opens for constant energy).
- Read back: `REG:FILT:DEP:WAV? STA` → the whole list, comma-separated.
- The vendor's result files echo the same tables (`3350/servo 860,8/5`), which independently confirms them.

## 7. Scanning and data (seen)

```
REG:0TCAL:MOD MEASURE, REG:0TCAL:EN, REG:0TCAL:SAVE      auto zero before the scans
REG:SCAN:MODE MONO
REG:SCAN:STA 800.000000      start (nm)
REG:SCAN:INT 1.000000        data interval (nm)
REG:SCAN:END 250.000000      end wavelength (a parameter, not "stop")
REG:SCAN:EN                  blocking: drives to the start
REG:SCAN:RUN                 go
REG:SCAN:DATA?               polled; one or more values per answer
...                          ERROR: 110, "End of data"
REG:MONO:POS 800.000000, REG:MONO:EN      park at the start again
```

- **Answers:** `REG:SCAN:DATA?` returns **one or more comma-separated values** (whatever is buffered, 1 to 18 seen),
  or `ERROR: 110, "End of data"`, which means **either nothing ready yet or finished**: count the values. Counted
  that way every scan is exact: 800 → 250 nm at 1 nm gives 551 values; 1000 → 700 nm gives 301; a stopped one gave
  421 of 551. About one point per 0.2–0.25 s (response time 0.2 s).
- **The instrument sends no wavelengths.** The axis is `STA − i·INT`, i = 0 … (STA − END)/INT; the PC does not poll
  the monochromator during a scan. All scans seen ran downward.
- **The values are a linear, transmission-like energy, not absorbance.** The PC computes
  **A = log10(E_background / E_sample)** from a background scan and a sample scan. Verified against the operator's
  cursor readings on a water sample: 972.5 nm → 0.246 A on screen, 0.2462 from the wire; 820.77 nm → 0.050353 on
  screen, 0.050420 from the wire; the computed band peaks at 970.0 nm (A = 0.2480), the water overtone band. A
  background shown as 100 %T read 0.225 → 0.089 on the wire.
- **Settings are not reliably kept:** the vendor sent `SCAN:STA` and `SCAN:END` again before scans and `SCAN:INT` only
  once; set all three before every scan.
- **Nothing is sent when the operator types a value** (seen): the slit was edited in UV WinLab's Table Builder at
  09:29:12-14 and the link stayed silent; the whole `REG:SLIT:DEP` block went out at 09:29:43.9-45.2, inside the
  start-of-run sequence (autozero, `SCAN:END`, `SCAN:EN`, the changed setting, then `SCAN:RUN` at 09:29:56). So the
  vendor stages settings in the method and applies them when a run starts. To see what a setting sends, change it
  **and start a scan**.
- **Saturation is silent:** with the detector saturated below 300 nm there was no error, no status change and no
  gain change; the values just fell to about 0 and slightly below (min −7.2e-05). Software must flag it.
- `DIAG:IDLE:DATA?` gives one reading of the same kind when idle; turning it into the displayed live A needs the
  stored background (the PC holds it).

## 8. Stop and errors (seen)

| code | text | meaning |
|---|---|---|
| `110` | End of data | no data ready / finished; also after an abort |
| `111` | Manual stop | a run or a blocking `:EN` was stopped |
| `-241` | Hardware missing | nothing at the probed accessory address (section 10) |

**Start-up setup** (seen once at the vendor's cold start, 2026-11-30; LibreUVVis 0.6.13 sends it at connect):
`REG:DET:MOD auto`/`:EN`, `REG:BEAM:MOD DB`/`:EN`, `REG:MPLIER:GAIN 30`/`:EN`, `REG:CBM:MOD fix`, `:POS 100`/`:EN`,
`REG:SAMP:POS front`/`:EN`, `REG:RBATT:MOD fix`, `:POS 100`/`:EN`, `REG:SBATT:MOD fix`, `:POS 100`/`:EN`,
`REG:PBS:MOD fix`, `:GAIN 1`/`:EN` (plus lamp commands and `REG:MONO:IN`, which LibreUVVis does not send).
Seen again in a normal start (2026-12-03), in this order: DET auto/EN, BEAM DB, MPLIER 30, CBM, RBATT, SBATT, then
the detector changeover table (`REG:DET:MOD auto`, `REG:DET:DEP:NUM 2`, `REG:DET:DEP:WAV[1]  3350.000000`,
`REG:DET:DEP:POS[1]  PBS`, `REG:DET:DEP:WAV[2]  860.800000`, `REG:DET:DEP:POS[2]  PMT`, `REG:DET:EN`; two spaces
before the values), PBS fix/1/EN, and `REG:SAMP:POS front`/`:EN` last. The vendor program sends `MPLIER:GAIN 30`
even with "PMT gain: Auto" on screen. LibreUVVis 0.6.18 sends this whole block in this order at connect.
Without it (0.6.7 on Banshee, 2026-12-02, after a power cycle) a scan showed a 0.01 A step at 511–557 nm and the
sample gave a flat line; with it (0.6.14, 2026-12-03) both are gone and raw values match the vendor program's
(blank at 525 nm: 0.02545 vs 0.02564).
The vendor program runs `REG:0TCAL:MOD MEASURE`/`:EN`/`:SAVE` before every scan, background and sample (2026-12-03); its "Autozero" button is that plus the background scan. LibreUVVis 0.6.22 does the same and has no separate Auto zero for the Lambda.
`E1` and `E2` (energy, sample/reference beam) are `REG:BEAM:MOD SBS` / `SBR` + `:EN`; back to A is `DB` + `:EN`.
At connect the vendor program reads the lamps' state with `REG:UVLA:STAT? STA` and `REG:VISLA:STAT? STA` (answer `on`, seen 2026-12-03); LibreUVVis 0.6.29 does the same, read only, to show the state.
`DIAG:IDLE:DATA?` once answered `100001.000000` (2026-12-03): treated as "no reading".
At method load the vendor program also sends the lamp (source) and grating changeover tables (2026-12-03):
`REG:LAMP:MOD auto`, `REG:LAMP:DEP:NUM 3`, `WAV[1]  3350.000000`/`POS[1]  vis`, `WAV[2]  319.200000`/`POS[2]  uv`,
`WAV[3]  150.000000`/`POS[3]  vis`, `REG:LAMP:EN`; `REG:GRAT:MOD auto`, `REG:GRAT:DEP:NUM 2`, `WAV[1]  3350.000000`/
`POS[1]  NIR`, `WAV[2]  860.800000`/`POS[2]  UVVIS`, `REG:GRAT:EN` (two spaces before values). 319.2 nm is the
method's "Lamp change at"; the guide says the change wavelength is selectable "within a defined range" (range not
found; LibreUVVis allows 250–400 nm and the instrument's answer decides). The tables choose which lamp lights the
sample at each wavelength; they do not switch a lamp on or off. LibreUVVis 0.6.21 sends both at connect and when
the lamp change is set (Instrument settings), with the user's approval (2026-12-03).

**Stop** (the vendor's Stop button):

```
SYST:STOP -> OK: SYST -> ERROR: 111, "Manual stop" (unasked) -> SYST:STOP -> OK: SYST -> ERROR: 110, "End of data"
```

Errors are pushed **unasked**; a program that only reads answers to its own queries will misread them.
`REG:0TCAL:EN` stopped this way answered `ERROR: 111`, then `OK: REG` when sent again.

## 9. Wavelength calibration (seen)

**UV/Vis**, started when the software reports the wavelength out of range:

```
REG:UVVISCAL:MOD?
REG:UVVISCAL:OFF 0.000000        reset the offset
REG:UVVISCAL:MOD SEARCH2PEAKS
REG:UVVISCAL:EN
```

Two scans around the deuterium line at 656.1 nm: coarse 676.00 → 636.00 nm at 0.10 nm (401 points), fine 657.10 →
655.79 nm at 0.01 nm (132 points). `REG:UVVISCAL:SAVE` stores the result. `DIAG:UVVISCAL?` answers
semicolon-separated:

```
Date: 2026/11/29 15:38:57;Factor: 0.00995176;Offset: -1857;D2-Peak 656.1 Pass 1: pass(Peak:656.30nm,Energy:0.569E,Slit:1.00nm,Gain:91);D2-Peak 656.1 Pass 2: pass(...);Peak 0.0 Pass 1: pass(...);Peak 0.0 Pass 2: pass(...);
```

**NIR:** `REG:MONO:POS 1352.000000`, `REG:MONO:EN`, then a scan 1313.60 → 1311.76 nm at 0.04 nm (47 points)
around 1312.2 nm = 2 × 656.1 nm, the second order of the same line (inferred). The report:
`Date: …;Factor: …;Offset: …;Old Peak One: …;New Peak One: …;Old Peak Two: 1310.92;New Peak Two: 1312.20;`.

Other reports: `DIAG:0TCAL?` → `Date: …;0T sample 1979,1978,…;0T reference 1978,…`; `DIAG:SLITCAL?` →
`Date: …;Calibration: pass;Gain 44;Energy 0.553E;Steps 127`.

## 10. Hazards

- **The lamps can be switched over the link.** The vendor software sends `REG:UVLA:EN`, `REG:VISLA:EN` and
  `REG:LAMP:MOD …` + `REG:LAMP:EN` at connect, although its user interface has no lamp button. The deuterium lamp is a
  UV source (eye injury through an open sample compartment; ozone). LibreUVVis sends the lamp table and, only on
  the operator's command (approved by the user 2026-12-04), the UV lamp off/on below; never `VISLA` and no lamp
  status queries.
- **`SERV:IICB:…` writes raw bytes to an internal I²C bus** (`SERV:IICB:TERM DEFAULT`, `BASEADDR 3`, `SUBADDR 0`,
  `DATA 36` → `ERROR: -241, "Hardware missing"`: the vendor's accessory probe). Off limits.
- Moving parts (monochromator, slits, filter wheel, detector and grating changeover, attenuators, beam mask, sample
  position) all move on `:EN`. Not dangerous to a person, but don't send anything with the compartment open.

## 11. What LibreUVVis sends

Only these forms, checked line by line before writing (`lambda::checkLine`):
`SYST:STAT?`, `SYST:ID?`, `SYST:VERS?`, `SYST:STOP`, `SERV:INST:SERN?`, the `DIAG:` queries of sections 4 and 9,
`REG:SCAN:MODE MONO|STA|INT|END|EN|RUN|DATA?`, `REG:MONO:POS|EN`, `REG:0TCAL:MOD MEASURE|EN|SAVE`, the start-up
setup of section 8 at connect, and at Start the settings of section 14 in the forms the vendor program sent, within
its ranges and choices: UV/Vis slit 0.05–5 nm, NIR slit servo or 0.2–20 nm, response 0.04–10 s, grating and
detector change 700–900 nm, lamp change 300–350 nm, PMT gain 1–99 (E1/E2 only; otherwise 30), PbS gain 0–10,
beam mask 0–100 %, attenuators 0/1/10/100 %, sample beam front/rear, beam mode DB/SBS/SBR, filters default or the
table. Wavelengths 175–3300 nm, data interval 0.01–5 nm. As the vendor program (0.6.27): only the subsystems whose
lines differ from what was last sent go out, a changed table whole, after `REG:SCAN:EN`. The UV lamp off/on of
section 14 (0.6.28), only on the operator's command. For the wavelength check only (Unreleased, after 0.8.17;
decided 2027-01-01): the same LAMP table with `REG:LAMP:DEP:WAV[2]  700.000000`, an E1 scan of each deuterium line,
then every changed subsystem back to the lines last sent before it (the lamp table first; no query for the table is
known). The value 700 was never seen from the vendor program; untested on the instrument. Not: the tungsten lamp (`VISLA`), lamp status queries, the automatic attenuator, Programmed / Sample Table modes, I²C, the clock.

## 12. Not known yet

- A saved vendor result file from a recorded scan, to tie the wire values to the file's ordinates directly.
- The real answers to `DIAG:TEMP:OPT?` and `REG:DET:NAM? STA`; the choice logic of the automatic sample-beam
  attenuator; what the instrument does with each setting (section 14 is the PC's side only).
- What `REG:FILT:…DEF` selects, `REG:MONO:IN`, and the meaning of `-241` beyond "nothing there".
- Whether the instrument keeps the tables over a power cycle (if not, a scan after power-on without the vendor
  software may run with defaults).
- `REG:SAMP:POS front` = holder A (front) as the sample beam is inferred from the vendor's "Sample Beam Front" and the A/B test.
- Whether a Lambda 900 answers identically (very likely, from the firmware name).

## 13. UV WinLab 6.0.4 against the simulator (emulated)

UV WinLab 6.0.4 was installed in a Windows 10 VM and connected to `LibreUVVisCLI emulate --instrument lambda750`
(no instrument involved). *Emulated* below means "what UV WinLab sends to the simulator"; the instrument's answers
there are the simulator's, so only the PC's side counts as evidence.

- **Instrument type.** UV WinLab installs the 750 as "Lambda 750" only if `SYST:ID?` answers
  `Lambda 900 UV/VIS/NIR`; it also requires firmware (`SYST:VERS?`) 1.61.00 or later. The install probe is
  `SYST:STOP`, `SYST:STOP`, `SYST:STAT?`, `SYST:ID?`, `SERV:INST:SERN?`, `DIAG:ACC:NAM?`, `SYST:VERS?` (emulated).
  For a 750 it offers no common-beam-depolarizer or internal-attenuator options.
- **Connect (opening a method)** sends the same start-up as Banshee's cold start (section 4 and the start-up setup
  in section 8), in the same order, plus two queries not in the Banshee recording: `DIAG:TEMP:OPT?` right after
  `SYST:VERS?`, then `REG:DET:NAM? STA` twice, before the accessory probe (emulated; real answers unknown, the
  simulator's -113 for the first was tolerated).
- **Beam Selection** (Data Collection page, "front"/"rear" sample beam): changing it sends nothing; at the next run
  start UV WinLab sends `REG:SAMP:POS rear` (or `front`) and `REG:SAMP:EN`, after `REG:SCAN:EN` and before
  `REG:FILT:MOD DEF` … `REG:FILT:EN` (emulated). The run start order was: `REG:0TCAL:MOD MEASURE`, `:EN`, `:SAVE`,
  `REG:SCAN:MODE MONO`, `STA`, `INT`, `END`, `REG:SCAN:EN`, `REG:SAMP:POS …`, `REG:SAMP:EN`, the `FILT … DEF` block,
  then the operator prompt for the autozero. Cancelling at that prompt sent nothing.
- **Accessory page**: opening it sends nothing; it lists the driver-installed accessories (autosampler, cell
  changer, Peltier, sipper, URA, three-detector module). The 60 mm sphere is not among them; it is a detector
  module (cf. `REG:DET:NAM? STA`).
- **Filter positions** (from the vendor's documentation, for `REG:FILT:DEP`): positions 1 to 10 are the
  order-sorting filters in the order of the table in section 6 (1 below 319.2 nm is a glass filter, 2 is open);
  a further position blocks the beam (0 %T).

## 14. Each setting of UV WinLab 6.0.4, one at a time (emulated, 2026-12-04)

Method "Scan – Lambda 750", Data Collection page; each setting changed, then Start, then Cancel at the autozero
prompt. Editing sends nothing; at Start UV WinLab sends `REG:0TCAL:MOD MEASURE`, `:EN`, `:SAVE`, the scan parameters
that changed (`REG:SCAN:STA|INT|END x.xxxxxx`), `REG:SCAN:EN`, and then **only the subsystems whose settings changed**,
a table whole (two spaces before indexed values). Order seen: SLIT, GRAT, AVER, DET, LAMP, BEAM, MPLIER, SBATT, RBATT,
SAMP, FILT.

| Setting (UI) | Choices / range | Lines |
|---|---|---|
| From, To, Data interval | nm | `REG:SCAN:STA`, `REG:SCAN:END`, `REG:SCAN:INT` |
| Ordinate | A, %T, E1, E2, %R | `REG:BEAM:MOD DB` (A, %T, %R) / `SBS` (E1) / `SBR` (E2), `REG:BEAM:EN`; resent on every ordinate change |
| PMT slit | Fixed (0.05–5), Programmed, Sample Table | `REG:SLIT:DEP:POS[2]  x` in the SLIT table |
| PbS slit | Fixed (0.2–20), Servo, Programmed, Sample Table | `REG:SLIT:DEP:POS[1]  servo` or `  x` |
| PMT / PbS response | 0.04–10 s | `REG:AVER:DEP:TIME[2]` / `TIME[1]` in the AVER table |
| PMT gain | "Auto" for A/%T/%R; a number for E1/E2 | `REG:MPLIER:GAIN n`, `REG:MPLIER:EN` (A: 30) |
| PbS gain | number | `REG:PBS:MOD fix`, `REG:PBS:GAIN n`, `REG:PBS:EN` |
| Monochromator (grating) change | nm (700–900 documented) | `WAV[2]` of the SLIT, GRAT, AVER and DET tables (the detector change follows) |
| Detector change | nm | `WAV[2]` of the AVER and DET tables |
| Lamp change | nm (300–350 advised) | `REG:LAMP:DEP:WAV[2]` in the LAMP table (LibreUVVis's wavelength check: 700 for the line scans, then back) |
| D2 lamp box | on/off | off: `REG:UVLA:STAT off`, `REG:UVLA:EN`, then the LAMP table with the change at 150: `REG:LAMP:MOD auto`, `NUM 3`, `WAV[1]  3350.000000`, `POS[1]  vis`, `WAV[2]  150.000000`, `POS[2]  uv`, `WAV[3]  150.000000`, `POS[3]  vis`, `REG:LAMP:EN` (seen, 2026-12-04). On: `REG:UVLA:STAT on`, `REG:UVLA:EN`; LibreUVVis then resends the LAMP table with the set lamp change (0.6.28, inferred: the UV lamp lights the sample below it again). Lines end in LF only. LibreUVVis: only on the operator's command; the state shown is the one last set (no `STAT?` query) |
| Filter box | on/off | on: `REG:FILT:MOD auto`, `NUM 10`, `WAV[i]  …`, `POS[i]  10…1`, `EN`, twice (the first copy has 2620.8 nm for entry 2, the second 2680.8); off: the `DEF` block |
| CBM | % (Fixed, Sample Table) | `REG:CBM:MOD fix`, `REG:CBM:POS n`, `REG:CBM:EN` |
| Attenuators | rear (reference) and front (sample): 0, 1, 10, 100 %, Sample Table; front also Automatic | `REG:RBATT:…` / `REG:SBATT:MOD fix`, `POS n`, `EN` |
| Beam Selection | front / rear | `REG:SAMP:POS front|rear`, `REG:SAMP:EN` |
| 0 %T / blocked-beam baseline | box | uses `REG:SBATT:POS 0` during the corrections |
| Cycles, scan speed (read-only), CBD | | nothing sent |

**Seen on Banshee (30 Nov, 4 scans):** after `REG:SCAN:RUN` → `OK: REG`, the first `REG:SCAN:DATA?` is not
answered until the first point exists (about 4.8 s); the simulator does the same since 0.6.27.

## 15. Standard 2D detector module (tap capture, 2026-12-07)

All captures from 2026-11-29 to 2026-12-03 were made with the 60 mm sphere fitted; this one has the standard
2D detector module.
- `DIAG:ACC:NAM?` → `RBeamAtt,SBeamAtt,uv/vis/nir detector`: the module can be told from the answer.
- The method tables (DET/GRAT/SLIT/AVER changes at 860.8 nm, LAMP 3350/319.2/150, gains, attenuators) are the
  same as with the sphere: they come from the method, not the module.
- UV WinLab connects only when a method is opened. Its first `REG:LAMP:EN` got `ERROR 111` ("Manual stop") and
  was simply sent again.
- Also seen: `DIAG:0TCAL?`, `DIAG:SLITCAL?`, `DIAG:UVVISCAL?`, `DIAG:NIRCAL?` (calibration records),
  `REG:AVER:DEP` (0.2 s), `REG:FILT:DEP:*?` (a 10-point filter table), `SYST:TIME`/`SYST:DATE` (UV WinLab sets the
  instrument's clock).
- Tick recorded the same session on the PE PC (Windows 7; MSLambdaServer.exe on COM1, 9600 8N1, XON/XOFF; attached after the connect). Checked line by line
  against LibreUVVis's allow-list: every measurement command passes. Refused, as intended: the clock
  (`SYST:TIME:*`, `SYST:DATE:*`), raw I2C (`SERV:IICB:*`) and `REG:VISLA:EN`. Not on the list but read-only:
  `SERV:UVLA:LIFET?`, `SERV:VISLA:LIFET?`, `REG:FILT:*? STA` (allowed since 0.7.9; LibreUVVis reads the lamp
  hours at connect); and `REG:MONO:IN` (meaning not known).
- The accessories (variable-angle solid holder, thermostatted cell holder, fibre coupler, dip probe) are passive.

## Recording notes

- Start recording **before** switching the instrument and the software on; the handshake happens once.
- Work out which tap line is which from the content: the side that sends `SYST:STAT?` and `REG:` lines is the PC.
  A timing heuristic (who answers quickly) gets it backwards here, because the PC polls again ~4 ms after each
  answer while the instrument takes ~250 ms.
- After a serial port is reopened, some USB-serial adapters replay their last received line thousands of times
  (about 1 MB within 2 s, impossible at 9600 baud). That is not instrument traffic.
- `LibreUVVisCLI check-recording <session> --instrument lambda750` reads a LibreTap or Tick session, lists the PC's
  commands (and which of them LibreUVVis may send) and reconstructs the scans.
