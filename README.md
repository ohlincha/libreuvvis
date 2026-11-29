# LibreUVVis

Open software for the lab's UV/Vis spectrophotometers, one program for both instruments, replacing the vendor
software over their RS-232 ports:

| Instrument | Protocol | Status |
|---|---|---|
| PerkinElmer **Lambda 750** UV/Vis/NIR (very likely also the Lambda 900, whose firmware it shares) | [protocols/perkinelmer-lambda-750.md](protocols/perkinelmer-lambda-750.md) | worked out from a first capture: link, messages, status, settings, scanning, calibration |
| Shimadzu **UV-2100** | [protocols/shimadzu-uv-2100.md](protocols/shimadzu-uv-2100.md) | not captured yet |

**Status: protocols only.** There is no program yet. The protocols were worked out by listening to the vendor
software with a passive serial tap and [LibreTap](https://github.com/ohlincha/libretap); nothing was sent to the
instruments.

## The plan

- **One program, one way of working:** set the wavelength range, step, slit and integration time, take a baseline,
  scan, see absorbance or %T, save. Instrument-specific parts live in one driver per instrument.
- **Next for the Lambda 750:**
  - record a sample scan and match it with the vendor software's saved file, to find out what the data values are;
  - record deliberate setting changes, one at a time.
- **Next for the UV-2100:** a first capture.
- **Then:** a first read-only version, which connects and shows the instrument's status.

Nothing in this repository sends anything to an instrument yet. When it does, it will only use commands that the
vendor software has been seen to send.

Not affiliated with PerkinElmer or Shimadzu; their product names are used only to say which instruments this is
for. No vendor software or files are included.

License: MIT.
