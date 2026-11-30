# Instrument settings: what LibreUVVis should offer (plan)

LibreUVVis 0.2.0 lets the operator set only start, end, interval, slit and response time. The vendor programs show
a full settings overview, and only a few of those were changed during the captures; everything else sat at whatever
the vendor software loaded at connect. To replace the vendor program, LibreUVVis has to own all of them.

Layout rule (user, 30 November 2026): the main window keeps the few settings a drive-by user touches; everything
else goes behind **Advanced**, including the wavelengths at which the instrument swaps lamp, detector and grating.

Source: the Tick screen frames of the 30 November Lambda session (Tick records the screen as well as the serial
traffic), i.e. UV WinLab's own **Task → Data Collection / Program / Corrections** pages, read off the recording.
Values below are the ones the method had that morning.

## Lambda 750/900 (UV WinLab)

### Data Collection page, as the operators see it

| Panel | Field | Value seen | Wire (protocols/perkinelmer-lambda-750.md) |
|---|---|---|---|
| Method Settings | From / To | 800,00 / 250,00 nm | `REG:SCAN:STA` / `REG:SCAN:END` |
| Method Settings | Data Interval | 1,00 nm | `REG:SCAN:INT` |
| Method Settings | Ordinate Mode | A | PC-side (A = log10(E_bg/E_sample)) |
| Method Settings | Scan Speed | 266,75 nm/min (read-only) | derived from interval and response time |
| Cycles | Number of cycles; As fast as possible / every *n* seconds | 1; 1 second | PC-side repeat |
| D2 Lamp / Tungsten Lamp | on/off tick | both on | `REG:UVLA:EN`, `REG:VISLA:EN` - **never sent by LibreUVVis** |
| External Lamps | (empty) | - | not seen |
| **Lamp Change** | wavelength | **319,20 nm** | `REG:LAMP:DEP` table |
| **Monochromator** | changeover wavelength | **860,80 nm** | `REG:GRAT:DEP` table |
| **Detector Change** | wavelength + PMT/PbS picture | **860,80 nm** | `REG:DET:DEP` table |
| Filter | "Settings..." + tick | off | `REG:FILT:DEP` (10 thresholds), `REG:FILT:MOD` |
| Slits | PMT: Fixed, 2,00 nm; PbS: Servo | | `REG:SLIT:DEP` (`POS[2]` = PMT nm, `POS[1]` = `servo`) |
| Detector Settings | PMT Gain (Auto), PbS Gain 1 | | `REG:MPLIER:GAIN`, `REG:PBS:MOD`/`GAIN` |
| Detector Settings | PMT / PbS Response | 0,20 s each | `REG:AVER:DEP:TIME[2]` / `[1]` |
| CBM | 100 %, Fixed | | `REG:CBM:MOD`, `REG:CBM:POS` |
| Attenuators | sample 100 %, reference 100 % | | `REG:SBATT`, `REG:RBATT` |
| Beam Selection / CBD | double beam, CBD off | | `REG:BEAM:MOD`, (CBD not identified on the wire) |
| Pol/Depol, Sample Compartment | accessory slots | empty | `REG:SAMP:POS`, `DIAG:ACC:NAM?` |
| header strip | live wavelength, A, slit width | | `DIAG:IDLE:DATA?`, `DIAG:MONO:POS?`, `DIAG:SLIT:POS?` |
| toolbar | Start, Stop, Set λ, Autozero, Align | | `REG:SCAN:RUN`, `SYST:STOP`, `REG:MONO:POS`+`:EN`, `REG:0TCAL:…` |

### Program page

A table of **Wavelength / Type / Settings** rows - the `DEP` tables again, in the operators' words:
3350,0 NIR Slit Width 2,00 nm · NIR Detector Response 0,20 s · NIR PbS Detector Gain 1,00 · Reference Beam
Attenuator 100% · Sample Beam Attenuator 100% · 860,8 UV/Vis Slit Width 2,00 nm · UV/Vis Detector Response 0,20 s.
Each row has a tick (active or not). So the vendor program presents the tables as a per-wavelength program, and
LibreUVVis's Advanced page can do the same.

### Corrections page

- Baseline Determination: *Always at task start* (other choices behind "...").
- 100%T / 0A Baseline (Autozero) ticked; 0%T / Blocked Beam Baseline not.
- "Do not invalidate baselines with respect to instrument settings" (unticked: changing a setting voids the blank).
- **Expire Corrections: In 8 hours** - the vendor's own blank-expiry, which LibreUVVis already imitates
  (`blankStaleReason`); 8 hours is the vendor default to match.

Other pages in the task tree: Accessory (default accessories), Sample Info, Processing, Results, Output.

Safety stays as it is: lamp **on/off** is not offered even when the changeover wavelength is; `SERV:IICB:` never.
Everything above is an existing `REG:` form, so no new command shapes - the allowlist widens one setting at a time,
each checked on the instrument.

## Shimadzu UV-2101PC

Less is known (`protocols/shimadzu-uv-2101pc.md`): slit `S5` (1.0 nm, inferred), the light-source and detector
changeover wavelengths `H0e10` / `K206c` (360.0 / 830.0 nm) - the same Advanced category as the Lambda's tables -
auto zero `X`, baseline `M`. Scan speed and ordinate were not isolated. Plan: one setting at a time on the
instrument with Tick recording, then add it here.

## How to capture the rest

The vendor software sends nothing when a value is typed: it stages the method and applies it at the start of a run
(seen for the slit, 30 November 09:29). So each setting to be identified needs a change **followed by a short scan**
(a few nm is enough), not just an edit. Budget a minute per setting.

## Still to pull out of the recordings

- The Filter "Settings..." dialog, the Accessory page and the Processing/Results/Output pages were never opened
  during the capture, so their contents are unknown.
- Which of these the vendor only applies PC-side (ordinate mode, cycles, corrections) rather than sending.
