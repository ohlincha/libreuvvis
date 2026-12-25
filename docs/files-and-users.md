# Files, users and logs

```
LibreUVVis/                    the data folder (change it in Settings)
  users.json                   the users
  <user>/
    <date>/
      log.csv                  one line per measurement
      blank_water_001.json     the blank
      caffeine_001.csv         the spectrum; also .jdx (JCAMP-DX) and .json (settings, blank, times)
      kin_001_series.csv       a time series, one row per point
      <date>_all_spectra.csv   from "Export all as one sheet"
    methods/                   the user's methods
  methods/                     shared methods
  logs/usage.csv               one row per sign-in
  logs/sessions/               one log per sign-in
```

## Users

- **New user…** adds a name. If a similar name exists, the program asks *Is this you?*.
- The menu with your name (top right) has *My folder*, *Report a problem…* and *Sign out*.
- After 15 minutes without use the program signs you out, with a warning 60 seconds before, never during a measurement. The time is in
  *Settings*.
- There is no administrator: everyone can open *File ▸ Usage log…*.
- With *Sign-in and usage log* off in *Settings*, there is only a box for the name. An `operators.txt` (one name per line) next to the settings
  file gives it a list; *Settings* shows where that is.

## Methods

A method keeps every setting. The box at the top of the left panel lists the defaults, your methods and the shared ones. Every sign-in starts
from the defaults.

## When something goes wrong

*Help ▸ Report a problem…* asks what you were doing and saves one `.zip` with the last logs and the settings. It contains names of users and
samples: send it only to people who may see them.

The program always keeps a troubleshooting log of what was pressed, changed and answered. It is never deleted by itself.
*Instrument ▸ Traffic log* shows what is sent to the instrument and what it answers.
