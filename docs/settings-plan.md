# Instrument settings: what LibreUVVis should offer (plan)

LibreUVVis 0.2.0 lets the operator set only start, end, interval, slit and response time. The vendor programs show
a full settings overview, and only a few of those were changed during the captures; everything else sat at whatever
the vendor software loaded at connect. For LibreUVVis to replace the vendor program it has to own all of them.

Layout rule (user, 30 November 2026): the main window keeps the few settings a drive-by user touches; everything
else goes behind **Advanced**, including the wavelengths at which the instrument swaps lamp, detector and grating.

## Lambda 750/900

Everything here is a `REG:` subsystem already seen on the wire (`protocols/perkinelmer-lambda-750.md`, sections 5-6),
so no new command forms are needed - only the existing allowlist widened, one setting at a time, each verified
against the instrument.

**Main**: wavelength range, data interval, ordinate (A / %T), slit width (nm), response time (s), sample name,
number of cycles.

**Advanced**
- *Changeovers* - the `DEP` wavelength tables, which is where the lamp switchover lives:
  `REG:LAMP:DEP` (vis above 3350, uv from 319.2, vis from 150: the D2/tungsten changeover at **319.2 nm**),
  `REG:DET:DEP` and `REG:GRAT:DEP` (PMT/UV-Vis below **860.8 nm**, PbS/NIR above), `REG:SLIT:DEP` (servo slit in the
  NIR), `REG:AVER:DEP` (response time per range), `REG:FILT:DEP` (10 order-sorting filter thresholds).
- *Detectors and gain*: `REG:PBS:MOD` + `REG:PBS:GAIN`, `REG:MPLIER:GAIN`.
- *Beam*: `REG:BEAM:MOD` (double/single), `REG:CBM:MOD|POS` (common beam mask %), `REG:SBATT`/`REG:RBATT`
  (sample/reference attenuators %), `REG:SAMP:POS` (front/rear).
- *Zero and calibration*: `REG:0TCAL:…` (already used), `REG:UVVISCAL:…` and the NIR calibration, with their reports.
- *Read-only*: lamp hours, fitted accessories, firmware, the last calibration reports (`DIAG:…`).

Safety stays as it is: lamp **on/off** commands (`REG:UVLA:EN`, `REG:VISLA:EN`, `REG:LAMP:MOD`) are not offered even
when the changeover table is; `SERV:IICB:` (raw I2C) never.

## Shimadzu UV-2101PC

Less is known (`protocols/shimadzu-uv-2101pc.md`): slit `S5` (1.0 nm, inferred), the light-source and detector
changeover wavelengths `H0e10` / `K206c` (360.0 / 830.0 nm) - the same "advanced" category as the Lambda's tables -
auto zero `X`, baseline `M`. Scan speed and ordinate were not isolated. Plan: one setting at a time on the
instrument with Tick recording, then add it here.

## Open

The settings overview screenshots from the Lambda session are not stored on this machine (they were in the chat).
Needed to finish this list: the UV WinLab settings page, to match the names the operators see and to catch any
setting that was never sent over the wire because it only affects the PC's own processing.
