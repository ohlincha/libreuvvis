# Versions

Newest first.

## Unreleased

- New instrument: VWR UV-3100PC over USB (scans, single wavelengths, baseline, kinetics). It links with the key file of the vendor
  program. Checked on two instruments.
- VWR UV-3100PC: the vendor program's key file is found by itself in its usual place (UV-Vis Analyst\config under
  Program Files, or C:\UV-Vis Analyst\config). The connect dialog shows which file is used.
- VWR UV-3100PC: with no key file found, the connect dialog offers **Choose key file…**; the instruments are listed at once.
- VWR UV-3100PC: a refused link says what to check (the selected instrument, start-up finished) and how to start
  afresh, instead of blaming the key file. It is not retried.
- VWR UV-3100PC: a reading at one wavelength after a baseline is corrected by that baseline. A blank is used only on
  the instrument it was taken on. An instrument that leaves PC mode is disconnected, with a message.
- VWR UV-3100PC: a key file given with `connect key_ini=…` is kept for the next time. If the key file has changed
  since the instrument was chosen, connect stops and asks to choose it again.
- VWR UV-3100PC: a time series is corrected like a single reading. An auto zero taken after a baseline is used at its
  wavelength. A key file saved with a UTF-8 mark is read.
- VWR UV-3100PC: a lamp reported off does not start the 30 s warm-up. The simulator never uses the key file or an
  instrument's serial number.
- VWR UV-3100PC: the link data from the key file never appear in a log, the command-line output or a file; the log
  shows only that the link was sent, when, its length and the answer.
- VWR UV-3100PC: the serial number the instrument reports is shown beside the one selected, with the front number and
  PROM (hover over the connection state). If they differ, a warning says so; a serial reported late is picked up.
  If they differ, the blanks kept are not used: take a new blank. A reply that is not a serial number (a model name)
  is not compared.
- VWR UV-3100PC: a reading against a named blank uses that blank, and an uncorrected reading uses neither the baseline
  nor the auto zero.
- VWR UV-3100PC: connecting waits up to 60 s for the link while the instrument is still starting up.
- Listen only: `connect … listen=1` (or `listen=SECONDS`) opens the port for reading only and sends nothing;
  everything received is logged with its time. A real port is opened only once the operator agrees, without flow
  control, RTS and DTR left as they are. Ctrl+C in the command line ends it and prints the log. The instrument's
  answer to the link is shown. A value between 0 and 1 is refused (`listen=1` until stopped, or 1 s and more).
- VWR UV-3100PC: a serial mismatch is shown in the status bar also for an instrument whose front number is known; it
  also drops the auto zero taken before.

## 0.8.13 (30 December 2026)

- The window always opens fully on a screen. It could open with its top bar above the screen on some desktops; now it is moved onto the screen it mostly lies on and made smaller if it does not fit.

## 0.8.12 (26 December 2026)

The calculated numbers were checked against calculated data of known truth. The line, its slope and intercept, the
concentrations, absorptivities, absorbances and λmax were right. Corrected:

- The ± of a concentration left out the scatter of the sample's own readings. It was too small, up to several times,
  for replicates or readings that scatter more than the standards do (turbid samples). In calculated examples with up to 6
  standards and 2 to 5 replicates, 91 to 98 % of the 95 % ranges now hold the true value.
- "Absorbance at" and its ratio showed %T (and energy) as absorbance for a file in %T (or an energy scan).
- An energy scan (E1, E2) could enter a calibration as if it were absorbance.
- JCAMP-DX files in percent transmittance or in micrometres, and CSV files with a reflectance column, were read in the
  wrong unit. This includes JCAMP-DX files with "% TRANSMITTANCE", and dark samples (below 10 %T) in percent. A file that does
  not say percent and never exceeds 1.5 is read as a fraction, as the standard has it, and the line under the plot says so.
- From the command line, a path length with a decimal comma was taken as 1 cm, and a concentration that is no number as 0.
- A measured point beside a gap in a spectrum had no value.

New: the ± of the absorptivity, the 95 % confidence range of each concentration (tooltip and file), and one sentence when a
concentration lies outside the standards or A is above 2.

## 0.8.11 (26 December 2026)

Everything the window can do can be done from the command line: every button, field, table and menu entry has a command
(`LibreUVVisCLI --remote commands`), dialogs are answered with `answer`, and `picture` saves the window. A connection to an
instrument needs the operator's consent (`--yes`) there as well; a dialog filled in from the command line cannot be used at
the window to connect: Connect has to be pressed again there.

The simulator is Help > Practice run. The instrument menu lists instruments only.

Clearer texts: a series says "Series running", its rate in points/s and the time to the next point; the time left of a scan
says that it is the scan's; the absorptivity of a calibration names its wavelength and path length. On a low screen the
calibration panel no longer scrolls, and the ticks in tables are readable.

## 0.8.10 (25 December 2026)

The start-up window shows the steps the GBC UV/VIS 920 and the Lambda 750 report, and closing it stops nothing else.

## 0.8.9 (23 December 2026)

GBC UV/VIS 920: a wavelength shift of 0.4 nm is corrected.

## 0.8.8 (22 December 2026)

Files of the GBC UV/VIS 920: %T scale; spectra with units of their own are not mixed in one plot; a damaged wavelength step is refused.

## 0.8.7 (22 December 2026)

One instrument menu at the top left.

## 0.7.9 (7 December 2026)

Lambda 750: the lamps' hours, read at connect and shown in the Lamps tooltip, with a note when the UV lamp is past the usual 2000 h.
The read-only lamp-hour and filter queries are allowed (untested on the instrument).

## 0.7.8 (7 December 2026)

Lambda 750: %R with the integrating sphere. Choose %R under Ordinate, or the `sphere` preset from the command line (800 to 400 nm, %R),
which is refused when the instrument reports another module.

## 0.7.7 (7 December 2026)

The Lambda 750 reports which detector module is fitted (the standard one or the 60 mm integrating sphere), and the simulator has either
(*Instrument ▸ Simulator: integrating sphere fitted*). Measuring works the same with either module (untested on the instrument with the
standard module).

## 0.6.28

Lambda 750: UV lamp off and on (untested on the instrument).

## 0.6.27

Lambda 750: Advanced settings (checked against the original software on an emulated instrument, untested on the instrument).

## 0.6.26

Sign-in page, one folder per user, and the usage log. Files in the older layout, `<date>/<operator>/`, are still read and never moved.

## 0.6.7

Lambda 750: a finished scan is no longer left open on the instrument.
