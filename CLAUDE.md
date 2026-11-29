# LibreUVVis

One open program for the lab's two UV/Vis spectrophotometers: PerkinElmer Lambda 750 (firmware says Lambda 900;
Windows 7 PC, RS-232 DB-25 → DB-9) and Shimadzu UV-2100 (Windows 2000 PC, RS-232). Protocols only so far, in
`protocols/<instrument>.md`, one file per instrument.

- Design rule from the user: one program per kind of instrument (UV/Vis here; the two Bruker IR benches get one
  program too, LibreIR, see `../ftir/`). Shared UI and data model, one driver per instrument.
- Shared lab facts: `../knowledge/lab/perkinelmer-lambda-750.md`, `../knowledge/lab/shimadzu-uv-2100.md`. Capture
  tools: `../libretap/` (and the capture laptop's `~/tmp/sniffer`).
- `notes/` is gitignored: the original Lambda session write-up (local paths, serial number). Raw recordings stay
  private (niobium `~/LibreTap-from-laptop/`); never publish them or vendor files.
- Protocol files mark what is seen and what is inferred; keep that. Never write code that sends a command the
  vendor software has not been seen to send, and none without the operator's OK.
