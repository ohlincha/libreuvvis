# LibreUVVis for AI agents

Everything LibreUVVis does can be driven and read as JSON by `LibreUVVisCLI` (installed next to `LibreUVVis`; on
macOS inside `LibreUVVis.app/Contents/MacOS/`). Use it to troubleshoot an instrument together with the operator: see
the status, the traffic (every byte both ways), run scans, compare with the vendor software's traffic.

**Real hardware:** UV-2101PC tested 2026-12-02: cold connect, self-test, one scan (0.6.1). Lambda 750 tested 2026-12-02 (connect, 0 %T, scans; the 0.6.7 scan-end fix untested). GBC UV/VIS 920 tested 2026-12-23
(connect, initialise, readings, scans, stop, cell changer). Treat every other result from a real
instrument as a first test, and say so.

## Rules

1. **Never connect to a real instrument without the operator's OK.** Pressing Connect at the window
   is that OK. From outside, in the window's program, with `serve` or in-process, `connect` to a real port needs
   `yes=true`, which means "the operator has agreed": only pass it after asking them in so many words, and tell them
   what will be sent (`plan action=connect`).
2. Try things with a **simulator** (`port=sim`) or a **dry run** (`dry_run=true`) first. Simulated spectra are marked
   `SIMULATED` in every file (CSV comment, JCAMP `##$SIMULATED`, sidecar) and the GUI shows SIMULATOR.
3. LibreUVVis sends only command forms the vendor software was seen to send; everything else is refused before it
   reaches the port (and logged). Don't try to work around this. Lamps are switched only on the operator's explicit request (`lamp`); never on your own.
4. Before a scan on a real instrument, the operator should confirm the sample compartment is closed and the vendor
   software is not running (it would hold the port).

## Attach to the operator's session (GUI running)

The GUI serves its session on a local socket (`libreuvvis-<user>`; the status bar shows the name). An agent drives
and observes the **same** session the operator sees:

```
LibreUVVisCLI --remote state                       # connection, instrument status, job, progress, parameters
LibreUVVisCLI --remote log --tail 50               # the last 50 traffic entries (both directions + notes)
LibreUVVisCLI --remote log --since 1234            # entries after sequence number 1234 (poll with last_seq)
LibreUVVisCLI --remote set --start 800 --end 400 --step 1
LibreUVVisCLI --remote scan                        # waits until done (add --no-wait, then: wait --timeout 600)
LibreUVVisCLI --remote spectrum --ordinate A       # the points; --points false for a summary
LibreUVVisCLI --remote save --path result.csv      # .csv or .jdx (JCAMP-DX)
LibreUVVisCLI --remote stop
```

**Every button, field, table and menu entry of the window has a command too**, a name with a dot:

```
LibreUVVisCLI --remote commands series             # the commands with "series" in the name: value, unit, limits, choices
LibreUVVisCLI --remote window                      # mode shown, message, simulator, open question
LibreUVVisCLI --remote simulator on                # the instrument menu's Simulator (off: back)
LibreUVVisCLI --remote left.mode-series on         # what is a switch takes on or off; without an argument: its value
LibreUVVisCLI --remote panel.sample-name caffeine
LibreUVVisCLI --remote answer CHOICE               # a dialog that opened: the reply says "question" and its choices
LibreUVVisCLI --remote picture FILE.png            # the window, or the dialog that is open
```

`top.connect` (then `connect.port`, `connect.connect`) follows the rule of `connect`: without `--yes` nothing is sent to a
port that was not approved before; `--yes` on `connect.connect` means the operator has agreed.
A dialog that was filled in from outside keeps a mark until it closes: a hand that presses Connect in it does not connect
either. The question before the
automatic sign-out is answered at the window only. `stop` works also while a question is open.

`--server NAME` picks another socket name. Without a GUI, start a headless session: `LibreUVVisCLI serve`
(traffic logs go to the program's data folder, `logs/<date>-<instrument>/events.jsonl`).

## One-shot, in-process

```
LibreUVVisCLI ports
LibreUVVisCLI instruments                          # serial settings, what can be set, what is unknown
LibreUVVisCLI scan --instrument uv2101pc --port sim --start 800 --end 400 --out sim.csv
LibreUVVisCLI scan --instrument lambda750 --dry-run --start 800 --end 700 --step 1   # "would_send": every line
LibreUVVisCLI plan --action scan --instrument lambda750 --start 800 --end 400 --step 1
LibreUVVisCLI batch steps.json                     # a JSON array of {"cmd": ...}; jobs are waited for
LibreUVVisCLI spc FILE.SPC                         # read a UV-2101PC file
LibreUVVisCLI convert IN OUT.csv                    # any file it opens (.SPC, GBC .UVD, .jdx, .csv) to .csv or .jdx
LibreUVVisCLI check-recording SESSION --instrument lambda750|uv2101pc [--compare FILE.SPC]
```

`LibreUVVisCLI gbc-test --port /dev/ttyUSB0` tries, one step at a time, what the GBC UV/VIS 920 driver relies on (all
passed on one instrument, 2026-12-23; for another one). Only with a person beside the instrument (both beams empty, compartment closed). Either
one call per step (`... step 4 --go`; results are kept in the `--log` folder), or lines on standard input: `list`,
`status`, `next`, `step 4 go` or `{"cmd":"step","n":4,"go":true}`, `init go`, `rest`, `summary`, `quit`. Without `go` a
step that moves something or lights a lamp only tells what it would do: ask the person, then repeat with `go`. After
anything unexpected it puts the instrument to rest and takes no step until `status` is normal. `summary` lists what passed. Rehearse with
`--port sim:gbc920` (misbehaviour: `sim key=lamp_fails value=true`).

Every command prints one JSON object per line with `"ok": true|false` (and `"error"`), exit code 0 or 1.
`LibreUVVisCLI help` lists the session commands.

## Session commands

| command | arguments | notes |
|---|---|---|
| `state` | | `connected`, `instrument`, `status` (phase, wavelength, live reading, age), `warm_up` (what the instrument reports), `busy`, `job`, `progress`, `last_job`/`last_ok`/`last_error`, `params`, `capabilities` (incl. `notes`: what is unknown), `log_file`, `workflow` |
| `connect` | `instrument` (`lambda750`, `uv2101pc`, `gbc920`), `port` (or `sim`), `dry_run`, `yes`, Lambda simulator: `sim_module` (`2d` standard detector module, default; `sphere` 60 mm integrating sphere) | a job; `state.identity.module` = `2d`, `sphere` or empty |
| `reset` | | clear a scan left on the instrument (Lambda: SYST:STOP until ERROR 110, as the vendor's Stop). `stop` while idle does the same when `state.scan_armed` |
| `initialise` | | GBC UV/VIS 920 (about 3 min; all cells out, compartment closed): `connect` succeeds on one that is not initialised, with a `note` and `state.initialise.needed`; it measures only after `initialise`. UV-2101PC: only when the operator asks: a connect that found the photometer not initialised fails with `not initialised: …` and `state.initialise.needed`; this connects again and runs the vendor's Photometer On (12-step self-test, about 4.5 min). Progress: `state.initialise` (`steps`, `left_s`). `sim_cold=true` on connect simulates it |
| `disconnect` | | |
| `quit` | | `serve` only: disconnects (lamps as at `disconnect`) and ends it; refused while a job runs |
| `set` | `start`, `end`, `step`, `slit`, `integration`, `speed`, `ordinate`; GBC 920: `sample_cell`, `blank_cell` (1 to 6; the changer goes there before each sample or blank) | nm, nm, nm, nm, s, A/%T/%R/E1/E2 (Lambda 750; E1/E2: energy, no blank); `null` = leave as it is. Scans run downward (start > end) |
| `scan` | the same, optional | a job. UV-2101PC: absorbance. Lambda: raw energy, or A if a matching background exists |
| `baseline` | | UV-2101PC: the instrument's own baseline. Lambda: a background scan (blank in the beam), kept for A |
| `autozero` | | a job |
| `goto` | `nm` | a job |
| `calib_set` | `nm`, `path_cm`, `unit` (mM, uM, M, mg/L), `through_zero`, `by` (reading, scan) | the calibration's set-up |
| `calib_standard` | `conc` [`name`] | measure a standard (asks for the blank like `measure`) |
| `calib_unknown` | [`name`] | measure an unknown; concentration from the line |
| `calib_use` / `calib_remove` / `calib_new` / `calib_status` | `index`, `use` / `kind`, `index` | edit, start again, read the fit (slope, intercept, R², absorptivity, `s_yx`, `s_slope`, `s_intercept`; per unknown `conc_sd`, `replicates`, `mean_conc`, `mean_conc_sd`) |
| `instrument` | settings from `state.capabilities.settings` (UV-2101PC: `detector` pm/aux/auto, `detector_change_nm`, `source_change_nm`, `sr_exchange` normal/inverse; Lambda 750: `sample_beam` front/rear, `sample_attenuator`/`reference_attenuator` 100/10/1/0, `beam_mask_pct`, `nir_slit` servo/fixed, `nir_slit_nm`, `nir_response_s`, `pmt_gain`, `nir_gain`, `grating_change_nm`, `detector_change_nm`, `lamp_change_nm`, `filters` default/table — stored, sent at the next Start) | without values: the list and `sent`; with values: a job. Advanced: change only when the operator asks |
| `lamp` | `name` (from `state.capabilities.lamps`: UV-2101PC `wi_lamp`, `d2_lamp`; Lambda 750 `d2_lamp` only), `on` | a job; only when the operator asks. Lambda: the UV lamp off sets the lamp change to 150 nm, on restores it; its state (`identity.d2_lamp`) is the one last set |
| `stop` | | Lambda: SYST:STOP as the vendor's Stop button. UV-2101PC: ESC ENQ in place of the next ACK, as UVPC's Stop. A stopped scan keeps the points so far: saved (marked `stopped`) like a finished one |
| `wait` | `timeout` (s) | until the job is done; its result |
| `spectrum` | `which` (current, background), `ordinate` (A, %T, raw), `points` | |
| `save` / `open` | `path` (`open`: `unit`, `decimal_comma`, `comma_separated`) | save .csv/.jdx; open .SPC/.UVD/.csv/.jdx: every data column of a CSV is a spectrum (`spectra`; SD/error/n in `left_out`), shown in the window, the first as the current; columns in another unit than the first: %T/%R converted to A, or A to the first's %T/%R (`converted`; %T ≤ 0 points left out, `left_out_points`), raw and other units listed, not shown (`listed`; the window's Spectra list, unticked; `main.spectrum-N on|off` shows one); `message`, `notes` and `read` as the window says them; the program's own all-spectra sheet is read as written; `unit` for columns without one (else the preselection, in `notes`); a headerless "400,5,0,25" is refused unless a comma option says which |
| `log` | `tail` or `since`, `max` | `entries`: `seq`, `time`, `kind` (out, in, note, error), `hex`, `text` (control bytes as `<ENQ>`, `<ACK>`, `\n`) |
| `log_file` | `path` | also append the log there (LibreTap session format) |
| `plan` | `action` (connect, scan), `instrument` | what would be sent |
| `sim` | `key` (`sample`, `time_scale`, `kinetics` (τ, s), `concentration`, `unplugged` (a pulled cable), `adapter_unplugged` (the USB adapter pulled out), UV-2101PC: `power_on`, Lambda: `module` (read at the next connect)), `value` | simulator only |
| `read_at` | `nm` (a number or a list), `blank`, `zero`, `for_s` | a job: go to each wavelength (not again if already there), read; result in `readings`. `blank=true`: keep the readings as the blank for A (Lambda: energy; UV-2101PC: `zero=true` auto zeroes first at one wavelength). `for_s`: repeated readings at one wavelength for that long |
| `poll` | `interval_ms` | idle status polling (default 1500; 0 = off) |
| `line_scan` | `from`, `to`, `step` (0.1) | a job: the deuterium lamp's light alone, both beams empty (only where `capabilities.lines`: GBC UV/VIS 920) |

## Design rules (GUI)

Shared principles (one control per action, key buttons fixed, short direct
text). Project-specific:

- **The window never needs scrolling** at the smallest supported screen (1536×864, 125 % scaling). Measurement
  buttons and immediate settings stay on the permanent panels; secondary set-up goes behind a button or a small
  dialog ("Set up series…", calibration "Set up…"); long lists and logs may scroll inside their own box. The colour
  wheel (then the mode's description) is left out when the left panel is short; the right panel is always whole.
  Check every mode on both instruments at 1536×864 (`QT_QPA_PLATFORM=offscreen:configfile=screen.json` with a
  1536×864 screen) after any panel change.
- **No instructional text** for scientists: labels, units and safety text only (no mode descriptions, no
  how-to tooltips).
- **Same behaviour on every instrument** as far as practicable: one control per user-level action, the
  instrument-specific mechanics inside it (New blank zeroes and measures the blank as each instrument needs).

## Measuring (the workflow the operator uses)

These are what the GUI's buttons send; an agent can use them too (on the operator's session, they show up on screen).
Every measurement is autosaved to `<data root>/<user>/<yyyy-mm-dd>/<name>_NNN.csv` (+ `.jdx`, `.json` sidecar) and
appended to that folder's `log.csv`. Two-word commands can be typed as two words (`series start`) or with `_`.

```
LibreUVVisCLI --remote preset set --name vis           # vis 800→400, uvvis 800→200, custom --start --end
LibreUVVisCLI --remote operator set --name "Guest"
LibreUVVisCLI --remote blank --name water              # the blank is in the beam: measure it now
LibreUVVisCLI --remote measure --name caffeine         # waits until scanned and saved: caffeine_001
LibreUVVisCLI --remote read --nm 260,280               # A at single wavelengths (+ ratio), saved too
LibreUVVisCLI --remote log today                       # today's log (this operator; --all true for everyone)
LibreUVVisCLI --remote export day                      # one CSV: wavelength + a column per spectrum
LibreUVVisCLI --remote series start --every 30s --for 2h --wavelengths 273,350 [--start 15:30]
LibreUVVisCLI --remote series status                   # progress, next_in_s, data; series stop
LibreUVVisCLI --remote queue set --text "a,b,c"        # then: queue run, and queue next after each cuvette
LibreUVVisCLI --remote workflow                        # all of it: blank (age, needed, reason), prompt, series, queue
```

| command | arguments | notes |
|---|---|---|
| `measure` | `name`, `prompt` (true), `skip_blank` | No blank, or a stale one: answers `waiting: "blank"` with a `prompt`; the operator puts the blank in, then `continue` measures it and stops (idle); `measure` again measures the sample. `prompt=false`: an error instead. `skip_blank=true`: scan without a blank (only if the operator wants that) |
| `blank` | `name` (water), `prompt` (false), `nm` | measures the blank now (Lambda: background scan; UV-2101PC: baseline, then auto zero with the blank in). `nm=520` (or a list): read at those wavelengths only, no scan (UV-2101PC: auto zero at one wavelength) |
| `sample_read` | `nm`, `seconds` (3; 1–60), `name`, `repeat` (row number), `prompt` (true) | Single wavelength: reads for that long, adds a row (mean A, SD, n) to the samples table; asks for a blank read at `nm` when there is none for it |
| `samples` / `samples_delete` / `samples_new` / `samples_export` | `index` / – / `path` | the table (`rows`, `file`), delete a row, start a new table (the old file stays), write the CSV elsewhere |
| `skip_blank` | | at the blank prompt before a scan: scan without a blank. The files record `blank_skipped` |
| `continue` (`next`, `queue_next`) | `blank` (its name) | answers the current prompt: the operator pressed Enter. Only after the operator has done what the prompt says |
| `cancel` | | drops the prompt; stops a waiting queue |
| `read` | `nm` (260,280), `name`, `save` (true) | goes to each wavelength and reads (`read_at`); A (Lambda: from the blank) |
| `sample` | `name` | the next file's name |
| `series_start` | `every`, `for` or `count`, `wavelengths` or `scan=true`, `start`, `name`, `until_stop`; `every=fast` (or `continuous=true`): each point as soon as the last is done (until `series_stop` unless `for`/`count`); `state.series.rate_per_s` | runs in the session; a blank for wavelengths is read at them (no scan); points at missed times are skipped and counted; a dropped connection is retried (reconnect) |
| `series_stop` / `series_status` | `data` (true) | |
| `queue_set` / `queue_run` / `queue_skip` / `queue_status` | `names` or `text`, `fresh` | unchanged names keep their status |
| `log_today` | `date`, `all`, `operator` | the day log, newest first |
| `export_day` | `date`, `operator` | writes `<date>_all_spectra.csv` in the folder |
| `operator_set` / `operators` | `name` | a new name is added to the list |
| `preset_set` / `presets` | `name`, `start`, `end`, `step` | `sphere`: 800 → 400 nm, %R (Lambda 750; refused when `state.identity.module` is not `sphere`) |
| `settings` | `data_root`, `blank_max_age_min`, `autozero_each`, `nickname_lambda750`, `nickname_uv2101pc`, `operators`, `sign_in`, `auto_signout_min` | `sign_in`: the sign-in page and usage log (GUI) |
| `methods` | | `mine`, `shared`, `dir`, `shared_dir`, `loaded` |
| `method_save` | `name`, `note`, `shared` or `path`, `replace` | every setting as JSON |
| `method_load` / `method_defaults` | `path` or `name` | settings missing from the file take their default; instrument settings go out when connected and idle |
| `reconnect` | | connects as last time; a real port only if the operator approved it in this session |
| `check` | | the instrument check: `available` (per check: "" or why not here), `phase` (measuring, waiting, done, failed), `result`, `last` (the last result of each check on this instrument), `noise_limits` |
| `check_noise` | `nm` (500), `minutes` (10; 1–60) | the blank in the beam: noise (RMS, peak to peak, first minute) and drift (A/h); verdict, `meaning`, `advice` |
| `check_wavelength` | | both beams empty: the deuterium lines at 486.00 and 656.10 nm; centres, errors against Ph. Eur. ±3 nm, shift since the last check |
| `check_dichromate` | `mass_mg`, `volume_ml` (1000), `path_cm` (1) | 57.0–63.0 mg per 1000 mL; reads the acid (the blank) at 235, 257, 313, 350 nm, then waits (`phase` waiting, a prompt): the operator puts the solution in, then `continue`. Don't `continue` on your own |
| `check_history` | `n` (10), `all` | the last results, newest first (files in `<data root>/instrument-checks`) |

Don't `continue` a prompt on your own: it means "the operator has put the cuvette in". Ask them, or let them press
Enter. In-process (`LibreUVVisCLI measure ...` without `--remote`) uses a fresh session, so use `batch` for a blank and
a measurement together; `--settings FILE --data-root DIR` keep it away from the operator's settings and data.

## Troubleshooting recipes

- **No answer at all:** `log --tail 30`. Only `out` entries → wrong port, cable, or settings
  (Lambda 9600 8N1; UV-2101PC 9600 **7O1**: the driver sets this), or the instrument is off / still self-testing
  (UV-2101PC: `I…` frames take ~270 s after Photometer On; the driver waits). The vendor program must be closed.
- **UV-2101PC frames:** `<ENQ>` `payload` checksum `<NUL>`; a "bad checksum" note means line noise or wrong
  parity. `protocols/shimadzu-uv-2101pc.md` has the whole conversation.
- **Lambda:** `:EN` lines can take 20 s without an answer: normal. `ERROR: 110` while polling data is normal.
  Values ≤ 0 in a scan: no light or a saturated detector (the result says so in `meta.warning`).
- **Compare with the vendor software:** record it with LibreTap/Tick, then `check-recording` lists every command it
  sent (and whether LibreUVVis may send that form) and the scans it ran; `--compare FILE.SPC` checks a scan against
  the vendor's file.
- Our own logs are LibreTap sessions too: `check-recording <log folder> --instrument …` works on them.

## Files

- CSV: `#` comment lines (instrument, time, settings), then `wavelength_nm,absorbance|transmittance_percent|raw_signal`.
- JCAMP-DX 4.24, `##XYPOINTS=(XY..XY)`.
- The traffic log: `events.jsonl`, one JSON per line: `{"t": epoch s, "kind": "data", "dir": "out"|"in", "hex": …}`
  or `{"kind": "status"|"error", "text": …}`.
