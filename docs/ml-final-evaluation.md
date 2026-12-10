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

## Results

Run once on 2026-12-10 with the commands above, at commit 37c4bf1 (the protocol is b4906b0,
before it). Nothing was changed between the dry run and the run, and nothing after it.

| Evaluation | Windows | Accuracy | Balanced accuracy | Per person: min | p25 | median | max | Share of windows at confidence ≥ 0.6 | Accuracy there | Wrong and confident (share of all windows) |
|---|---|---|---|---|---|---|---|---|---|---|
| **Headline**: per person, train session 1 → evaluate session 3 | 175,182 | 0.774 | 0.774 | 0.495 | 0.730 | 0.806 | 0.964 | 0.942 | 0.798 | 0.191 |
| **More data**: per person, train sessions 1 and 2 → evaluate session 3 | 175,182 | 0.843 | 0.843 | 0.629 | 0.791 | 0.859 | 0.976 | 0.958 | 0.863 | 0.132 |
| For comparison, `docs/ml-evaluation.md`: train session 1 → evaluate session 2 | 175,182 | 0.828 | 0.828 | 0.504 | 0.784 | 0.836 | 0.992 | 0.951 | 0.850 | 0.143 |

Every class has the same number of windows (29,197), so balanced accuracy and accuracy are the
same figure. The window count is the expected one in both rows: 4,074 per participant.

### Recall by class

| Row | rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|---|
| Headline (1 → 3) | 0.791 | 0.758 | 0.815 | 0.674 | 0.732 | 0.873 |
| More data (1 and 2 → 3) | 0.831 | 0.774 | 0.901 | 0.802 | 0.808 | 0.942 |
| For comparison (1 → 2) | 0.854 | 0.808 | 0.881 | 0.689 | 0.790 | 0.947 |

### Participant 18

The person whose session 1 model is the exported one (`common/model.h`). The headline row's
model for this person is trained by the same recipe (session 1, seed 18, 150 epochs); it is a
new training run, not the exported weights (see Limits).

| Row | Windows | Accuracy | Balanced accuracy | rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|---|---|---|---|
| Headline (1 → 3) | 4,074 | 0.837 | 0.837 | 1.000 | 0.825 | 0.872 | 0.523 | 0.907 | 0.892 |
| More data (1 and 2 → 3) | 4,074 | 0.869 | 0.869 | 1.000 | 0.773 | 0.884 | 0.791 | 0.882 | 0.885 |
| Dry run (1 → 2) | 4,074 | 0.992 | 0.992 | 1.000 | 1.000 | 0.985 | 0.978 | 1.000 | 0.988 |

### Confusion matrices

Rows are the true gesture, columns the predicted one, counts are windows.

Headline (session 1 → session 3):

| true \ predicted | rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|---|
| rest | 23098 | 1089 | 774 | 492 | 2775 | 969 |
| hand open | 721 | 22144 | 593 | 3677 | 1310 | 752 |
| hand close | 531 | 811 | 23789 | 1179 | 2526 | 361 |
| pinch | 722 | 4069 | 929 | 19676 | 2380 | 1421 |
| point | 1348 | 991 | 3328 | 2055 | 21383 | 92 |
| wrist extension | 319 | 1749 | 34 | 1445 | 155 | 25495 |

More data (sessions 1 and 2 → session 3):

| true \ predicted | rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|---|
| rest | 24256 | 1278 | 869 | 562 | 1657 | 575 |
| hand open | 744 | 22593 | 285 | 3907 | 1267 | 401 |
| hand close | 424 | 355 | 26312 | 500 | 1579 | 27 |
| pinch | 467 | 2483 | 504 | 23414 | 1640 | 689 |
| point | 1374 | 399 | 2383 | 1311 | 23597 | 133 |
| wrist extension | 328 | 513 | 10 | 786 | 45 | 27515 |

### Accuracy of every participant

| Participant | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 | 19 | 20 | 21 | 22 | 23 | 24 | 25 | 26 | 27 | 28 | 29 | 30 | 31 | 32 | 33 | 34 | 35 | 36 | 37 | 38 | 39 | 40 | 41 | 42 | 43 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Headline | 0.849 | 0.770 | 0.734 | 0.805 | 0.521 | 0.825 | 0.941 | 0.656 | 0.811 | 0.845 | 0.767 | 0.806 | 0.827 | 0.726 | 0.606 | 0.725 | 0.771 | 0.837 | 0.933 | 0.567 | 0.852 | 0.495 | 0.803 | 0.742 | 0.840 | 0.845 | 0.783 | 0.960 | 0.834 | 0.854 | 0.829 | 0.563 | 0.864 | 0.914 | 0.874 | 0.964 | 0.745 | 0.561 | 0.917 | 0.541 | 0.821 | 0.594 | 0.764 |
| More data | 0.860 | 0.772 | 0.773 | 0.897 | 0.659 | 0.864 | 0.907 | 0.813 | 0.774 | 0.790 | 0.678 | 0.809 | 0.915 | 0.802 | 0.784 | 0.921 | 0.838 | 0.869 | 0.976 | 0.860 | 0.838 | 0.710 | 0.945 | 0.848 | 0.876 | 0.958 | 0.910 | 0.944 | 0.928 | 0.871 | 0.878 | 0.782 | 0.861 | 0.976 | 0.944 | 0.931 | 0.859 | 0.717 | 0.828 | 0.629 | 0.838 | 0.792 | 0.826 |

Below 0.8, headline: 19 of 43 (participants 2, 3, 5, 8, 11, 14, 15, 16, 17, 20, 22, 24, 27, 32,
37, 38, 40, 42, 43). Below 0.8, more data: 12 of 43 (participants 2, 3, 5, 9, 10, 11, 15, 22,
32, 38, 40, 42).

### Dry run (session 2 in place of session 3)

Passed before session 3 was read: 175,182 windows, accuracy 0.8283 (0.828 required), and the
same confusion matrix, recalls, per-person figures and list of participants below 0.8 as
`docs/ml-evaluation.md`. The session 2 features extracted again were equal to the stored ones
for all 43 participants. Participant 18 came out at 0.9919 (4,041 of 4,074 windows);
`common/model.h` records 0.9921 (4,042 windows) for the exported model. That is one window
apart; the cause was not examined (the export trained in a container of 2 CPUs, this job in one
of 8). The "more data" code-path check ran (0.993, contaminated by construction, not a result).

### The jobs

All times UTC, 2026-12-10. Modal, CPU only, no GPU. Minutes are the run time of the functions
as they measured it themselves; container start-up and idle time are not in them, and they are
not billing figures.

| Job | Modal app | Started | Ended | Feature extraction (43 calls, 1 CPU, 2 GB, 10 containers) | Training and evaluation (one container, 8 CPUs, 8 GB) |
|---|---|---|---|---|---|
| Dry run | `ap-1N7Q5OYwTRVqjtxLvZHnq5` | 10:03:31 | 10:08:09 | 10:03:35 to 10:03:51, 2.2 container-minutes | 10:03:59 to 10:08:07, 4.1 container-minutes, task `ta-01M9FPHM8PF98EV48RDP2GGWFR` |
| Session 3 | `ap-mjfOWVi7X1BklxdXyQJ5Cf` | 10:08:24 | 10:13:13 | 10:08:28 to 10:08:49, 3.1 container-minutes | 10:09:02 to 10:13:09, 4.1 container-minutes, task `ta-01M9FPTWM77M8RPHTM3FPQDTPR` |

The session 3 job ran once and was not restarted. Software in the container: torch 2.5.1+cpu,
numpy 2.1.3. Reports on the Modal Volume `steadyhand`: `reports/final_evaluation.json` and
`reports/final_eval_dry_run.json` (every participant's recalls are in them); the session 3
features are in `final_eval/features/`. None of this is in the repository. The entry point now
refuses a second run because the report exists.

## Limits

- One run, one seed per model. A difference of a point or so between rows, or of several points
  for a single participant, may not hold on a repeat. No confidence interval was computed.
- The windows of one row are not independent: 97 overlapping windows come from each 5 s trial,
  and 42 trials from each person. 175,182 windows are far fewer independent observations.
- "More data" differs from the headline in two things at once: twice the training rows from a
  second day, and about twice the gradient steps (same 150 epochs). The run does not separate
  them.
- The session 2 → 3 direction and a pooled model on session 3 were not run; the protocol did
  not name them.
- Participant 18's figures are for models trained in this job. The exported weights in
  `common/model.h` were not evaluated on session 3: the export job's output is not kept in the
  repository, and the dry run shows that a retraining can differ from it by one window on
  session 2. Nothing here was measured on the QNX target or through the C++ classifier.
- Session 3 was converted from the raw files on 2026-11-21 together with sessions 1 and 2
  (mechanical conversion; its summary of peak amplitudes and flat channels was written then).
  That the "never read" rule held before this task rests on the code guards and the project's
  history, not on a technical lock on the Volume.
- The order "protocol first" is shown by commit order and commit times in this repository, and
  by the job times above. The commits were not signed or time-stamped by a third party.
- The run-once rule is enforced by the report's presence on the Volume; removing that file
  would allow another run. That refusal was not exercised.
- As in `docs/ml-evaluation.md`: all participants are able-bodied; the figures are for offline
  windows cut from recorded trials of a held gesture, not for a live stream with transitions;
  no figure is a hardware or real-time figure, and no latency is reported.
- Checks for this task: `make check-host` only (host tests). `make check` with the QNX guest
  was not run; nothing the guest runs was changed.
