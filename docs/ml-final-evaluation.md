# Gesture classifier: final evaluation on GRABMyo session 3

Session 3 is the test set that no code of this project read for training, tuning or evaluation
before this task (T3e). This file has two parts. The protocol was written and committed first.
The results are added by a later commit, after the one run.

## Protocol (fixed before session 3 was read)

Written 2026-12-10, from the owner's decision of the same day. **The commit order is the
evidence**: the commit that adds this section contains this file and nothing else, and it comes
before every commit that adds code able to read session 3 and before the run. `git log` on this
file and on `ml/` shows the order.

### What is evaluated

- **Participants**: all 43 of GRABMyo v1.1.0. No participant is left out. If a session 3
  recording of any participant cannot be read, the job stops before any metric is computed and
  that is reported; nobody is dropped silently.
- **One model per person**, trained only on that person's own windows, evaluated only on that
  person's own session 3 windows. 43 models per row; the figures pool their predictions.
- **Headline row**: trained on session 1, evaluated on session 3.
- **Second row, marked "more data"**: trained on sessions 1 and 2 together (that person's
  session 1 rows followed by their session 2 rows, one normaliser fitted on both), evaluated on
  session 3.
- **Everything else is that of `docs/ml-evaluation.md`**, unchanged:
  - gestures and class order: `GESTURES` in `ml/train.py` (rest 17, hand open 15, hand close 16,
    pinch 4, point 9, wrist extension 11; GRABMyo gesture numbers);
  - channels F1 to F8, converted to `.emg` by `ml/convert.py` at 0.5 µV per count;
  - window schedule of `ml/features.py` (hop 50 ms, window 4 hops, restarted at every segment
    start through `ml/dataset.py`), all 7 trials of the evaluation session, every complete
    window;
  - 40 features per window (`ml/features.py`), preprocessing of `ml/train.py` with mean and
    standard deviation taken from the training rows only;
  - model 40 → 64 → 32 → 6, ReLU; Adam, learning rate 1e-3, batch 512;
  - 150 epochs (`PER_USER_EPOCHS`), no checkpoint selection, in both rows (the "more data" row
    therefore takes about twice as many gradient steps; the epoch count is not adjusted);
  - seed = the participant number, one seed per model, in both rows;
  - software: numpy 2.1.3 and torch 2.5.1 (CPU build), Python 3.12, the image of
    `ml/modal_train.py`.
- **Expected count**: 43 participants × 6 gestures × 7 trials × 97 windows = 175,182 windows
  per row. A different count is reported as found, not corrected.

### What is reported

For each of the two rows:

- windows counted;
- accuracy (pooled over all windows);
- balanced accuracy (mean of the six class recalls, pooled windows);
- recall by class;
- per-person accuracy: min, p25, median, max;
- the remaining columns of `docs/ml-evaluation.md`, for comparison: share of windows at
  confidence ≥ 0.6, accuracy there, share of all windows that are wrong and confident;
- the confusion matrix;
- participant 18 by name (the person whose session 1 model is the exported one): windows,
  accuracy, balanced accuracy, recall by class;
- accuracy of every participant, and the list of those below 0.8, as in
  `docs/ml-evaluation.md`.

No interpretation beyond the numbers. The session 1 → 2 row of `docs/ml-evaluation.md` is
quoted next to the new rows for comparison only.

### Run once, nothing tuned afterwards

- The session 3 evaluation is run **once**. If the job fails for a technical reason before it
  has produced any session 3 metric, it may be restarted, and the restart is recorded. Once any
  session 3 metric has been seen, nothing is changed and nothing is rerun.
- Nothing is tuned afterwards: not the gestures, features, model, epochs, seeds or confidence
  floor. The exported model (`common/model.h`), `classifier/` and everything the guest runs
  stay as they are whatever the result.
- The job refuses to start when its report already exists on the Volume.

### Dry run first, on session 2 in place of session 3

Before session 3 is touched, the same code runs with session 2 as the evaluation session:

- it extracts the session 2 features again into a separate folder and compares them with the
  stored ones (`features/s2_p<n>.npz`); they must be equal, array for array;
- it trains on session 1 and evaluates on session 2. This must reproduce the first row of
  `docs/ml-evaluation.md`: **175,182 windows, accuracy 0.828** to three decimals;
- for information, not a condition: participant 18 should come out at the figure recorded in
  `common/model.h` (0.9921 on 4,074 windows);
- the "more data" code path is exercised too, with sessions 1 and 2 as training and session 2
  as evaluation. That figure is contaminated by construction (the evaluation session is in the
  training set); it is a code-path check only and is not reported as a result.

If the dry run does not reproduce the count and the accuracy, or the features differ, the task
stops there and session 3 is not read.

### Where session 3 is read, and where not

- The raw GRABMyo files of all three sessions were converted to `.emg` on 2026-11 by
  `ml/modal_convert.py` (a mechanical conversion with a read-back check). So the session 3
  recordings already lie on the Volume as `emg/s3_p<n>.emg`. No features were extracted from
  them and no model saw them. Their conversion summary (peak amplitude, flat channels) was
  written then.
- Only the new entry point `ml/modal_final_eval.py::final` may read session 3. Every other
  path keeps its guard: `dataset.require_session` still refuses session 3,
  `ml/modal_train.py`, `ml/export_model.py` and `ml/make_replay.py` are not changed.
- Session 3 features go to their own folder on the Volume (`final_eval/features/`), not to
  `features/`, so no existing job can pick them up.

### Commands

From the repository root, in this order:

```
make check-host
modal run ml/modal_final_eval.py::dry_run --save build/ml/final_eval_dry_run.json
modal run ml/modal_final_eval.py::final --confirm session-3-once --save build/ml/final_evaluation.json
```

Modal, CPU only: feature extraction in containers of 1 CPU and 2 GB (at most 10 at once),
training and evaluation in one container of 8 CPUs and 8 GB, as for `docs/ml-evaluation.md`.
No GPU. Job ids, start and end times and container sizes are recorded with the results. The
report of the run is `reports/final_evaluation.json` on the Modal Volume `steadyhand`; it is not
in this repository.

`make check` (the QNX guest part) is not run for this task: nothing the guest runs is changed.
