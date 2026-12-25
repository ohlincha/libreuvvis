# Measuring

## The blank

LibreUVVis asks for the blank at the first *Measure*, and again when the range or the settings change or when it is older than an hour (you
can change the time). *New blank* measures one at any time.

- **Lambda 750**: the blank is a background scan that the program keeps; A = log₁₀(blank / sample). Auto zero (0 %T) runs before each scan.
- **UV-2101PC**: the blank is the instrument's own baseline. Auto zero runs right after it, with the blank still in.

## Single wavelength

The blank is read at that wavelength only. Each sample is read for a set time (3 s; 1 to 60 s) and becomes a row: mean, standard deviation,
number of readings, time, and the concentration if there is a calibration at the same wavelength. Rows can be repeated or deleted.

## Series

- Read at one or more wavelengths, or scan whole spectra, at an interval from 0.5 s or as fast as possible.
- Stop after a time, after a number of points, or by hand. *One wavelength, fastest* sets up the usual kinetics run.
- Each point is saved as it comes in. If the connection drops, the program connects again and goes on; missed points are counted.

## Queue

Type the sample names or paste them from a spreadsheet. The program asks for each cuvette and saves each under its own name.

## Calibration

A Beer–Lambert line with R², the standard errors of slope and intercept, and a plot of the residuals. Each unknown gets its concentration with
the standard error; repeats with the same name are taken together. All of it is in the saved CSV.

## Reflectance with the integrating sphere

Lambda 750: choose *%R* under *Ordinate*. The instrument reports which detector module is fitted.

## λmax

The marker appears only on a real band: well above the noise and the local baseline, and not at the edge of the range.
