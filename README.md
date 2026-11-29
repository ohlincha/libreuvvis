# LibreLambda

Open software for the PerkinElmer **Lambda 750** UV/Vis/NIR spectrophotometer (and very likely the Lambda 900,
whose firmware it shares), to replace the vendor software over the instrument's RS-232 port.

**Status: protocol only.** There is no program yet. What is known so far, worked out by listening to the vendor
software with a passive serial tap and [LibreTap](https://github.com/ohlincha/libretap), is in
**[PROTOCOL.md](PROTOCOL.md)**: link settings, message format, status polling, settings, scanning, wavelength
calibration.

Next steps:
- record a sample scan and match it with the vendor software's saved file, to find out what the data values are;
- record deliberate setting changes;
- then a first read-only program that polls the status.

Nothing in this repository sends anything to an instrument yet. When it does, it will only use commands that the
vendor software has been seen to send.

Not affiliated with PerkinElmer. "Lambda" and "UV WinLab" are PerkinElmer's names, used here only to say which
instrument this is for. No vendor software or files are included.

License: MIT.
