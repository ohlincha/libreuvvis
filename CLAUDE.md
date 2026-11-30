# LibreUVVis

One open program for the lab's two UV/Vis spectrophotometers: PerkinElmer Lambda 750 (firmware says Lambda 900;
Windows 7 PC, RS-232 DB-25 → DB-9) and Shimadzu UV-2101PC (Windows 2000 PC, RS-232 9600 7O1; earlier thought to be
a UV-2100). C++17/Qt6 app (0.1.0): `src/core` (drivers, simulators, traffic log, Session, local API), `src/cli`
(LibreUVVisCLI, JSON), `src/gui`. Protocols in `protocols/<instrument>.md`; agent usage in `AGENTS.md`.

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
- Protocol files mark what is seen and what is inferred; keep that. Never write code that sends a command the
  vendor software has not been seen to send (the allowlists `lambda::checkLine`, `shimadzu::checkPayload` enforce
  it), never a lamp command, and none without the operator's OK. Untested on real hardware: say so.
