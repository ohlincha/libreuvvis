# Versions

Newest first.

## 0.8.21 (2 January 2027)

- A CSV with several data columns opens as several spectra in the same window, each named after its column heading.
  SD, error, n and similar columns are left out, with a note. Before, only the first data column was opened.
- A data column without a unit is asked about: absorbance, %T or raw signal, with raw signal preselected for Intensity,
  Counts or Signal. One question for all files opened together. Before, it was read as absorbance without a word.
- A CSV without a header whose first line reads two ways ("400,5,0,25": decimal commas or four columns) is asked about,
  with both readings shown. Before, it was read as 400 and 5.
- Command line and remote: `open` and `convert` take `--unit absorbance|transmittance|raw`, `--decimal-comma` and
  `--comma-separated`; without them the preselected unit is used with a note, and an ambiguous first line is refused
  with the reason. `open` from outside shows the spectra in the window.
- The first column is the current spectrum, in the window and for `open` from outside. One plot shows one unit: %T and
  %R columns are converted to absorbance when the first is absorbance (A = 2 − log10 %T; points at %T ≤ 0 or without a finite
  value are left out and counted, empty points stay empty), absorbance to %T or %R when the first is one of these.
  Raw signal and other units (a file's own unit by its name) are listed under Spectra, not shown, as is a column with
  no point left after the conversion, with that reason; with a raw first column nothing is converted. The reply of `open` has the window's message
  ("Opened 3 spectra from f.csv, 2 shown.", `message`), notes, `converted`, `left_out_points`, `listed` and the number
  read (`read`). `convert` still writes the first column only, and says so.
- Spectra (above the plot, Spectrum mode): show or hide each spectrum since Clear; ticking one in another unit shows it
  on its own; with none ticked nothing is shown, as after Clear. From outside: `main.spectrum-N on|off` (1 = the newest).
- `open` and `convert` from outside know the program's own all-spectra sheet as File > Open does (its names and units,
  nothing asked, nothing left out), and refuse a time series, single-wavelength table or calibration with its kind.
- A units row of "%" (or "%T", "% T") under a name is %T, no longer absorbance. "Sample 1 (AU)", "[A.U.]" and "(a.u.)"
  are absorbance, except after Intensity, Counts or Signal (raw signal). A tab inside a quoted cell no longer splits it.
- %T chosen for a column without a unit is read as percent, as the values are. Quoted headings with commas, two header
  lines (names, then units: SD and n in the units row are left out) and "Abs (A.U.)"-style headings are read as such;
  a line without a header that has more columns than the ones before keeps them (said in a note).
- A "wavelength_nm,..." table of another program is read like any other CSV. The all-spectra sheet now starts with a
  marker line, by which File > Open knows it (older sheets: by their name).
- Settings > Appearance: "Same as the desktop" (was "Follow the desktop").
- Units in headings (A, Abs, %T, T, ...) and the program's own files are read as before; a heading "T" alone is now %T.

## 0.8.20 (2 January 2027)

- The usage log (logs/usage.csv) saved again by a spreadsheet is read: semicolons or tabs between the columns,
  Windows-1252 text, dates written back as "2027-01-02 09:00". Before, such a log was read as empty and the next
  sign-in replaced it with one row: the earlier sessions were lost.
- A usage log that can't be read for certain (a column the program does not write, a row of another width, a quote
  left open, a date that can't be read) is never changed: it is kept as it is, and the reason is given at sign-in and
  in the usage window. Export CSV says so, too.

## 0.8.19 (2 January 2027)

- Files are read in any common text encoding (UTF-8 with or without BOM, UTF-16 with or without BOM, Latin-1) and with
  any line end (also CR only). A UTF-8 BOM no longer costs the first point of a CSV; a CR-only CSV was read as one
  point.
- CSV from other programs: tab-separated files with decimal commas are read; decimal commas with commas between the
  columns are refused with the reason (they were read as wrong numbers); a first column in cm-1 or µm is turned into
  nm, one in eV is refused; "T%" and "T (%)" are %T (were A), "Energy" is energy; a transmittance or reflectance column
  that does not say percent and holds only fractions is read as a fraction, with a note (as JCAMP-DX); text after the
  data no longer changes the unit.
- Own files opened again: %R and energy spectra come back as %R and energy (they came back as raw signal, CSV and
  JCAMP-DX); a %T JCAMP-DX with many points above 150 % is no longer taken for a fraction; own JCAMP-DX keeps the
  measured order, as CSV does. The day's all-spectra sheet marks a unit other than A after the name ("name (%T)") and
  reads it back (all columns were taken as A); sheets with only A are written as before. The sheet also opens after a
  spreadsheet saved it again (BOM, semicolons, decimal commas).
- JCAMP-DX ##XYDATA from other programs: numbers separated by their signs ("400-0.1-0.2") and "?" were read as 0; now
  read, as are exponents with a sign. Reflectance (##YUNITS=REFLECTANCE) is %R (was raw signal).

## 0.8.18 (1 January 2027)

- The wavelength check (deuterium lines 486.00 and 656.10 nm) now runs on the PerkinElmer Lambda 750/900 too. For each
  line the lamp change is moved to 700 nm, so the deuterium lamp lights the sample there; the lamp change and every
  other setting the check changed are put back right after, also after Stop or a failure. The result says so. If the
  connection drops meanwhile, the check says the lamp change was not put back; it goes back with the next measurement
  or when the instrument is connected again; until then a reading at one wavelength or an auto zero puts it back
  first, or is refused. If only another setting could not be put back, the check names it and says the lamp change is
  back. The check needs the UV lamp on, also when the instrument reports it off at connect.
- Not yet tried on a real Lambda: whether the instrument takes a lamp change at 700 nm is not known.

## 0.8.17 (1 January 2027)

- **Instrument ▸ Check instrument…**: noise and drift at one wavelength, wavelength accuracy with the deuterium lines at
  486.00 and 656.10 nm (GBC UV/VIS 920), and absorbance with potassium dichromate at 235, 257, 313 and 350 nm
  (Ph. Eur. 2.2.25). Each gives Pass, Borderline or Fail, what it means and what to do; results are kept in
  `instrument-checks` in the data folder and listed as the last checks. The simulator can practise all three.
- Command line: `check`, `check_noise`, `check_wavelength`, `check_dichromate`, `check_history`.
- Not yet tried on a real instrument.

## 0.8.16 (1 January 2027)

- The simulator, disconnected during a time series or queue, is now left as soon as that ends, on every system.

## 0.8.15 (31 December 2026)

- The instrument menu has **Simulator** again, as its last entry; Help > Practice run is gone. The panel at the left chooses
  the instrument it plays. The simulator is never chosen by itself at the start, also when it was used last.
- Switching is refused while something measures, with the reason. Quit asks while something runs and says when it is
  simulated. Command line: `simulator on` and `simulator off` replace `practice`; `window` says `simulator`.
- Nothing of the simulator reaches the instrument's work: its calibration, single wavelength table, queue statuses and
  blank name are kept apart, and the instrument's come back after it. Leaving the simulator also forgets its
  connection (Reconnect no longer goes back to it). Simulated tables and calibrations stay marked SIMULATED in their files.
- No other instrument can be connected under a running time series or queue, also from outside. A series that did not
  start no longer counts as running. Quit during a series ends it as Stop does.

## 0.8.14 (31 December 2026)

- New instrument: VWR UV-3100PC over USB: scans, single wavelengths, baseline, auto zero and time series. Checked on
  two instruments.
- It links with the key file of the vendor program, found by itself in its usual place (UV-Vis Analyst\config) or
  chosen in the connect dialog (**Choose key file…**). The link data from the key file never appear in a log, the
  command-line output or a file.
- A refused link says what to check (the selected instrument, start-up finished, an A-102 unit) and is not retried.
  Connecting waits up to 60 s while the instrument is still starting up.
- The serial number the instrument reports is shown beside the one selected, with the front number and PROM (hover
  over the connection state). If they differ, a warning says so and the blanks kept are not used.
- A blank is used only on the instrument it was taken on; a reading against a named blank uses that blank.
- Command line: `connect … listen=1` (or a number of seconds) only listens: nothing is sent, and every frame, gap and
  the line settings in use are logged. On a real port it needs the same approval as a connect.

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
