# LibreUVVis for AI agents

Everything LibreUVVis does can be driven and read as JSON by `LibreUVVisCLI` (installed next to `LibreUVVis`; on
macOS inside `LibreUVVis.app/Contents/MacOS/`). Use it to troubleshoot an instrument together with the operator: see
the status, the traffic (every byte both ways), run scans, compare with the vendor software's traffic.

**LibreUVVis is untested on real hardware.** Treat every result from a real instrument as a first test, and say so.

## Rules

1. **Never connect to a real instrument without the operator's OK.** In the GUI, the operator is asked before the
   first byte is sent; you can't bypass that. Headless (`serve`, or the CLI in-process), `connect` to a real port needs
   `yes=true`, which means "the operator has agreed": only pass it after asking them in so many words, and tell them
   what will be sent (`plan action=connect`).
2. Try things with a **simulator** (`port=sim`) or a **dry run** (`dry_run=true`) first.
3. LibreUVVis sends only command forms the vendor software was seen to send; everything else is refused before it
   reaches the port (and logged). Don't try to work around this. It has **no lamp commands**; don't look for any.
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
LibreUVVisCLI check-recording SESSION --instrument lambda750|uv2101pc [--compare FILE.SPC]
```

Every command prints one JSON object per line with `"ok": true|false` (and `"error"`), exit code 0 or 1.
`LibreUVVisCLI help` lists the session commands.

## Session commands

| command | arguments | notes |
|---|---|---|
| `state` | | `connected`, `instrument`, `status` (phase, wavelength, live reading, age), `busy`, `job`, `progress`, `last_job`/`last_ok`/`last_error`, `params`, `capabilities` (incl. `notes`: what is unknown), `log_file` |
| `connect` | `instrument` (`lambda750`, `uv2101pc`), `port` (or `sim`), `dry_run`, `yes` | a job |
| `disconnect` | | |
| `set` | `start`, `end`, `step`, `slit`, `integration` | nm, nm, nm, nm, s; `null` = leave as it is. Scans run downward (start > end) |
| `scan` | the same, optional | a job. UV-2101PC: absorbance. Lambda: raw energy, or A if a matching background exists |
| `baseline` | | UV-2101PC: the instrument's own baseline. Lambda: a background scan (blank in the beam), kept for A |
| `autozero` | | a job |
| `goto` | `nm` | a job |
| `stop` | | Lambda: SYST:STOP as the vendor's Stop button. UV-2101PC: no known command; the scan runs out |
| `wait` | `timeout` (s) | until the job is done; its result |
| `spectrum` | `which` (current, background), `ordinate` (A, %T, raw), `points` | |
| `save` / `open` | `path` | save .csv/.jdx; open .SPC/.csv |
| `log` | `tail` or `since`, `max` | `entries`: `seq`, `time`, `kind` (out, in, note, error), `hex`, `text` (control bytes as `<ENQ>`, `<ACK>`, `\n`) |
| `log_file` | `path` | also append the log there (LibreTap session format) |
| `plan` | `action` (connect, scan), `instrument` | what would be sent |
| `sim` | `key` (`sample`, `time_scale`, UV-2101PC: `power_on`), `value` | simulator only |
| `poll` | `interval_ms` | idle status polling (default 1500; 0 = off) |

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
