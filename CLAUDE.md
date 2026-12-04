# LibreUVVis

One open program for the lab's two UV/Vis spectrophotometers: PerkinElmer Lambda 750 (firmware says Lambda 900;
Windows 7 PC, RS-232 DB-25 → DB-9) and Shimadzu UV-2101PC (Windows 2000 PC, RS-232 9600 7O1; earlier thought to be
a UV-2100). C++17/Qt6 app (0.6.28): `src/core` (drivers, simulators, traffic log, `applog` = always-on troubleshooting log (UI hook: `gui/uilog`), Session, local API; `workflow` = measure/blank/
series/queue/operators/presets as the Session's extension, `datastore` = autosave, day log, export), `src/cli`
(LibreUVVisCLI, JSON), `src/gui` (dark QSS theme in `resources/theme.qss` with {{tokens}}, bundled OFL fonts;
design: drive-by users, one big Measure button). Protocols in `protocols/<instrument>.md`; agent usage in `AGENTS.md`.

- Design rule from the user: one program per kind of instrument (UV/Vis here; the two Bruker IR benches get one
  program too, LibreIR, see `../ftir/`). Shared UI and data model, one driver per instrument.
- Build/test: `source ~/opt/libreraman-env.sh`, `cmake -S . -B ~/opt/build-libreuvvis -G Ninja`,
  `cmake --build ~/opt/build-libreuvvis`, `ctest --test-dir ~/opt/build-libreuvvis`. CI builds .exe/.dmg/.deb on
  `vX.Y.Z` tags (version in CMakeLists.txt).
- Shared lab facts: `../knowledge/lab/perkinelmer-lambda-750.md`, `../knowledge/lab/shimadzu-uv-2100.md`. Capture
  tools: `../libretap/` (and the capture laptop's `~/tmp/sniffer`).
- `notes/` is gitignored: the original Lambda session write-up (local paths, serial number). Raw recordings stay
  private (niobium `~/LibreTap-from-laptop/`); never publish them or vendor files. Tests use synthetic fixtures only
  (`tools/make_fixtures.py`); check parsers against the real recordings locally with
  `LibreUVVisCLI check-recording <session> --instrument … [--compare FILE.SPC]`.
- Screenshots: `QT_QPA_PLATFORM=offscreen LIBREUVVIS_SHOT=x.png,12 LibreUVVis --demo uv2101pc --mode single|series|queue
  --settings S --data-root D` (always pass --settings/--data-root so the user's own are untouched).
- Users (0.6.26, ported from LibreIR without admin/password; keep the two alike): `core/users` (users.json,
  look-alikes), `core/usage` (logs/usage.csv + logs/sessions/<start>-<user>.jsonl; a session's full log is read back
  from the app log and the connections' events.jsonl, not copied), `core/methods` (+ Workflow `method_*`; Defaults at
  every sign-in/out), `gui/loginpage`, `gui/usagewindow`. Files in `<data>/<user>/<date>/` (old `<date>/<operator>`
  still read). Settings `users/sign_in` (default on), `users/auto_signout_min` (15). Screenshots:
  `LIBREUVVIS_SHOT_USER=<folder>` signs in before `--demo`; `LIBREUVVIS_AUTO_SIGNOUT_S` shortens the idle time.
- Don't hard-code real people's names (operators come from settings or `operators.txt`).
- Protocol files mark what is seen and what is inferred; keep that. Never write code that sends a command the
  vendor software has not been seen to send (the allowlists `lambda::checkLine`, `shimadzu::checkPayload` enforce
  it), no lamp on/off command except the Lambda's UV (deuterium) lamp (`REG:UVLA:STAT on|off`, `REG:UVLA:EN`, then the
  lamp table; allowed by the user 2026-12-04, exactly as recorded, only on the operator's command through
  `setLamp`/the lamp menu, as the UV-2101PC's lamps); never the Lambda's tungsten lamp (`VISLA`, not recorded). The
  user approved the Lambda's lamp *changeover* table 2026-12-03. Nothing without the operator's OK. Untested on real hardware: say so in README.md and
  one "Tested with" line in About.
- Design rule: the window never needs scrolling at 1536x864 (secondary set-up behind buttons/dialogs; lists scroll
  inside their own box); see AGENTS.md "Design rules". Both instruments work the same way where practicable.
- Window text is plain, neutral lab language: no vendor software, recordings, protocol codes, nicknames, test
  dates or dev notes (only the traffic log and raw-signal diagnostics are technical).
