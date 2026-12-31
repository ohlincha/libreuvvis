# VWR UV-3100PC: serial link

A single-beam UV/Vis spectrophotometer, 190 to 1100 nm, with a USB port that is a USB-serial converter inside
(CP210x). LibreUVVis has a driver (`src/core/vwr.cpp`) and a simulator (`src/core/vwrsim.cpp`).

**Worked out from the vendor program's code, then checked on two instruments (December 2026): link, baseline, scans and
single wavelengths.** What the instruments showed is marked *seen*. No recording of the vendor program talking to the
instrument exists; the driver's allowlist holds the command forms found in the vendor program's code. *Certain* =
read in the code; *likely* = one step of interpretation; *guess* = open.

## 1. Line and framing (certain)

- 38400 baud (set in the vendor program's installed configuration; its serial driver's built-in default is 9600),
  8 data bits, no parity, 1 stop bit, no flow control.
- A frame: `FE addr cmd len data[len] sum`. addr is 01 from the PC and 00 from the instrument. sum is the low byte of
  the sum of all bytes before it. The vendor program's buffer is 64 bytes; its receiver does not visibly check len,
  LibreUVVis drops frames longer than 64.
- Every byte on the wire, FE and sum included, is replaced through a fixed 256-byte table that is its own inverse (the
  same table codes and decodes). The table is built into the driver (`instrumentTable()` in `src/core/vwr.cpp`); a
  test checks that it is its own inverse and that its SHA-256 is the expected one. The simulator uses a table of its
  own.
- Numbers of 2 and 4 bytes and 32-bit floats are sent high byte first. Wavelengths are nm x 10.
- A frame with a wrong address, an unknown code or a wrong sum is dropped without a reply.
- `FF cmd` from the instrument acknowledges a command (used by the vendor program for 17; for the others: guess).
- The vendor program never waits for a reply and has no time-outs of its own; LibreUVVis adds time-outs. No
  acknowledgement is owed for readings, scan points or status frames.

## 2. Link

- `09` with 31 data bytes links the PC to the instrument. **The link data are made from texts in the vendor program's
  key file of your own installation** (`macroeasy.uva.key.uvs.ini`); LibreUVVis keeps no key values. The file is
  found in the vendor program's config folder (`UV-Vis Analyst\config` under Program Files, or
  `C:\UV-Vis Analyst\config`), or chosen in the connect dialog (command line: `connect key_ini=FILE`); it is read
  once when connecting. It has one entry per instrument (`[Instrument N]`: serial number `SN1`, link texts
  `PASS1` to `PASS3`); the entry is the instrument's, chosen by the number written on its front (kept on this
  computer with its serial number) or by its serial number. One entry, one try: the instrument stopped answering
  after about five refused links until switched off and on. The simulator links with texts of its own and never
  reads the key file, unless a test asks for it. Replies, handled whenever they come: `09 01` linked, then the PC sends `0A`, `05`, `07`, `10` (100 ms
  apart) and the scan settings (`30`). The answer can come late, at the end of the instrument's start-up (*seen*: after
  3 s): LibreUVVis waits on while the instrument still sends anything, up to 60 s. `09 00` refused (the only refusal: it does not tell why; an A-102 connected but switched off gives it too); `09 FF` send again,
  as `09` without data. LibreUVVis treats any other answer as an error and does not retry.
- `00` from the instrument asks for the link; the vendor program answers `09` without data (once).
- Without the link the instrument did not answer the questions below (first contact).
- `01` unlinks (at disconnect); the instrument answers `01`. An `01`, `02` or `09 00` from the instrument after
  connecting (it left PC mode) ends the connection: LibreUVVis disconnects and says so.

## 3. Commands LibreUVVis sends (the allowlist)

| cmd | data | meaning | reply |
|---|---|---|---|
| 09 | 31 bytes, or none | link | `09 r` |
| 0A | - | the instrument's serial number | 10 characters as on the rear label (letters, then digits), then a zero byte; seen on four instruments. LibreUVVis compares it with the serial of the key entry chosen only when it looks like one |
| 05 | - | what is fitted | 4 bytes: low nibble of byte 2 = channels (1 or 2); the whole as "PROM version" |
| 07 | - | text (date or version) | text |
| 10 | - | status | `10 item value` frames (section 5) |
| 11 | `00 x` / `01 x` | deuterium / tungsten lamp, x = 1 on, 0 off | `11 lamp x` |
| 17 | u32 nm x 10 | go to a wavelength | `17` frames with the position (data bytes 2-3; 20000 and up = searching), then `FF 17` |
| 16 | - | zero: the PC first arms "take the next live reading", then sends 16 (section 6) | none read |
| 30 | 13 bytes: high end u32, low end u32, step u16, step u16 again, filter u8 | scan settings, after the link and before each scan; filter 5, 10, 30, 50 = fast to very slow | `30` (not used) |
| 33 | - | start an absorbance scan | `33` started, `3F` points from the high end down, `38` end |
| 04 | - | stop | (not awaited) |
| F2 | - | "No" to a start-up question (section 4); `F1` is "Yes" (both read in the vendor program's machine code) | - |

Never sent by LibreUVVis, though the vendor program has them: 02 (reset), 13 and 29 (lamp change point, dark
calibration), 2B, 2D (dark current, wavelength calibration), 1B (slit), 15 (cell changer), 19 (gain), 03, 21, 36, 37,
80 to 83 (files stored in the instrument), F1 ("Yes" to recalibrating or initialising the file system).

## 4. Start-up

`06 n` reports the start-up steps: 0 starting, 1 started, 2 lamp energy, 3 wavelength, 4 filters, 5 cells, 6
converter, 8 warming up, 9 slits, 10 lamp, 11 printer, 12 system, 13 baseline, 15 background. Two are questions:
**7 "Recalibrate system?"** and **14 "File system error. Initialise the file system?"**. The vendor program answers
`F1` (yes) or `F2` (no). LibreUVVis never answers yes. It answers no only when the operator chooses it, once, and only
to the question that was shown (window: the question with a No button; command line: `connect ... answer_no=7` or
`answer_no=14`); another question, or the same one again, needs a new choice. After the No the instrument must report
a further step, or the answer fails. The steps are shown as information only ("Instrument: ..." in the status while
the last is less than 5 s old); none of them means "finished" (13 and 15 are calibrations in progress). As in the
vendor program, the instrument counts as ready when it is linked, no question is open, the deuterium lamp's 30 s are
over and nothing runs; connecting does not wait for the start-up. A question that comes after connecting stops the
status and every action with the same question (window: the same No/Cancel question; command line: `answer_no
question=7|14`), and the No is sent at once, without connecting again. After the command that switches the deuterium
lamp on, measuring waits 30 s, as in the vendor program, also if the instrument does not answer (switching it off
ends the wait); the lamp's answer
must name the lamp and the state asked for.

## 5. Status items (`10 item value`)

0 number of cells, 1 present cell, 2 colour filter, 3 wavelength drive, 4 converters, 5 deuterium lamp energy, 6
tungsten lamp energy, 7 wavelength calibration, 8 auto sipper, 9 power or memory backup (2-4, 6, 7, 9: likely).
0A = wavelength out of range (restart the instrument); 0B = deuterium lamp energy too low, which also clears item 5.
0A and 0B are events: the item number counts, whatever the value; both are kept if both come.

## 6. Readings

- `22` live readings come unasked and continuously; the PC never asks for one. Going to a wavelength, zeroing and time
  series all take "the next 22". Rate: guess (the simulator sends 10 per second).
- `3F` is a scan point, in the same layout.
- One channel: len 8 or 10, `S float, R u16, 2 bytes, [nm u16]`, T = S / R. Two channels: len 12 or 14,
  `S float, R float, g1 u16, g2 u16, [nm u16]`: live readings T = S x g2 / (R x g1), scan points T = S / R (the
  vendor program leaves the gains out for scan points). Factors outside 1 to 55000 count as 1.
  A = 2 - log10(100 T); T = 0 gives A = 5. Without the nm field the last reported position counts.
- Zero: a stored offset in the PC, subtracted from live readings. The PC arms "take the next live reading", sends
  `16`, and that reading becomes the offset; if 16 cannot be sent the old zero stays. Scans use the baseline instead;
  so do readings at one wavelength inside the baseline's range when that baseline is the blank they name (LibreUVVis).
  A live reading older than 3 s is not shown as the present one.
- Go to: done on `FF 17` together with a position at the target (a `17`/`18` frame, or a reading with its
  wavelength, within 0.1 nm). A position of 20000 or more means "searching", not a position.
- Scan: the instrument starts a scan only from the high end (*seen*: from below it ignored `33`), so the PC first
  goes there (`17`), then sends `30`, waits 0.5 s, and sends `33`; the drive to the start can take several seconds
  (*seen*: 8 s from 400 to 700 nm). Points come from the high end down and count only after `33`; `38` ends it, and so does a
  point after the last one. Nothing counts after `38`; after the last point the PC still takes the `38` before the
  next command. Points without a wavelength get it from the grid. If the range is not a whole number of steps, the low
  end moves down to the next step. The baseline is a scan kept in the PC and subtracted there.
- Time series: a timer of the chosen step takes the latest live reading at each tick; the instrument does not know a
  time series is running.

## 7. Open

Which commands get `FF`; the rate of `22` and whether it runs before the link; what `16` does in the instrument (a
zero bundled into the baseline failed after a scan on the instrument, so the baseline is the scan alone); when `00`,
`1F`, `2F`, `20` are sent. A recording of the vendor program (connect, zero, a short time series, a short scan, a lamp
off and on, disconnect) would settle these.
