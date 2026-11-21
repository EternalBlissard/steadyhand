# Noise floor of GRABMyo and the cost of the `.emg` conversion

Measured 2026-11-21 with `ml/noise_floor.py` on Modal (CPU, read-only access to the source files).

## Why this was measured

GRABMyo stores every signal of every file with its own gain and baseline, so the stored 16-bit
counts are not comparable between channels or files. `ml/convert.py` therefore converts to
millivolts and re-quantises with one fixed step of 0.5 µV per count. That makes the `.emg` files
match the source to within half a count (0.25 µV) instead of bit for bit. This note checks
whether that loss matters.

## Method

- Input: all 903 rest trials (gesture 17, 7 trials in each of 129 recordings), read from the
  original WFDB files and converted to millivolts with the gain and baseline in each header.
- Channels: F1 to F8 (the forearm ring used by the classifier) and U1 to U4 (the four inputs the
  dataset documentation lists as unused).
- For each trial and channel: RMS of the whole 5 s trial with the mean removed, and the RMS of
  the quietest 200 ms window (410 samples, mean removed per window).
- Converter error: RMS difference between the re-quantised value and the source value on the
  same trials.
- No filtering.

## Results

All values in microvolts RMS.

| Signal | p5 | Median | p95 | Minimum |
|---|---|---|---|---|
| U1–U4, quietest 200 ms window | 4.16 | 4.64 | 7.07 | 3.66 |
| U1–U4, whole rest trial | 4.74 | 5.21 | 8.07 | 4.17 |
| F1–F8, quietest 200 ms window | 4.16 | 9.31 | 20.27 | 2.55 |
| F1–F8, whole rest trial | 5.54 | 12.45 | 29.69 | 3.00 |
| Converter error, F1–F8 | 0.14 | 0.14 | 0.15 | 0.14 |

Median of the quietest window per channel: F1 8.68, F2 8.21, F3 8.47, F4 8.63, F5 9.22, F6 11.52,
F7 11.14, F8 9.72, U1 4.66, U2 4.60, U3 4.63, U4 4.64.

## Reading

- The unused inputs sit at about 4.6 µV RMS with a narrow spread and the same value on all four.
  This is taken as the amplifier noise floor.
- The forearm channels at rest sit at about 9 µV RMS (median of the quietest window).
- The converter adds 0.14 µV RMS, which is the expected value for a 0.5 µV step (0.5 / √12 = 0.144).
- The converter error is about 32 times below the amplifier floor and about 65 times below the
  resting signal. In power it adds roughly 0.1% to the noise already present.

## Limits

- "Unused" comes from the dataset documentation. How those four inputs were terminated is not
  documented, so 4.6 µV is the floor of that condition and may differ from the electrode channels.
- A few forearm rest trials fall below the unused-input floor (minimum 2.55 µV), so the channels
  are not identical in gain or bandwidth.
- No band-pass or notch filter was applied. A band-limited floor would be lower.
- This says nothing about classification accuracy.
