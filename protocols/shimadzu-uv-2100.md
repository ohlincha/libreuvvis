# Shimadzu UV-2100: serial protocol

Not captured yet. Known so far:

- The instrument is controlled from a Windows 2000 PC over RS-232.
- Not known yet: the vendor software, the baud rate and framing, and the PC's port type (DB-9 or DB-25).

The plan, the same way as the Lambda 750 ([perkinelmer-lambda-750.md](perkinelmer-lambda-750.md)):
1. Put a passive tap in the serial cable and record with [LibreTap](https://github.com/ohlincha/libretap),
   starting **before** the instrument and the software are switched on.
2. Record the start-up, idle polling, one setting change at a time, and a sample scan with the software's saved
   result file.
3. On the Windows 2000 PC, Tick (TickEyes.exe for the screen only) can record the screen at the same time.
