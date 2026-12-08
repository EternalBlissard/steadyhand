# Gesture classifier: per-person evaluation on GRABMyo sessions 1 and 2

Measured 2026-11-26 with `modal run ml/modal_train.py::per_person` on Modal (one 8-CPU container,
no GPU). Sessions 1 and 2 only. Session 3 was not read; it stays the untouched final test.

## What was trained

- **Gestures**, in model class order, with their GRABMyo gesture numbers: rest (17), hand open
  (15), hand close (16), pinch (4), point (9), wrist extension (11). This is `GESTURES` in
  `ml/train.py`. Wrist extension has class index 5, the slot the key grip had before.
- **Data**: the 43 GRABMyo participants, features already extracted to the Volume
  (`features/s<session>_p<n>.npz`, 40 features per window, see `ml/features.py`).
- **Model**: 40 features → 64 → 32 → 6, ReLU; confidence is the largest softmax probability.
  Preprocessing and training loop are those of `ml/train.py`. Training runs a fixed number of
  epochs with no checkpoint selection, so no evaluation set influences a model.
- **One model per person**: trained only on that person's own windows, 150 epochs, seed = the
  participant number. 43 models per evaluation; the figures below pool their predictions.
- **Pooled comparison**: one model for all participants, 20 epochs, seed 0.

Nothing was tuned for this report. It describes the fixed configuration.

## Results

| Evaluation | Windows | Accuracy | Per person: min | p25 | median | max | Share of windows at confidence ≥ 0.6 | Accuracy there | Wrong and confident (share of all windows) |
|---|---|---|---|---|---|---|---|---|---|
| Per person, train session 1 → evaluate session 2 | 175,182 | 0.828 | 0.504 | 0.784 | 0.836 | 0.992 | 0.951 | 0.850 | 0.143 |
| Per person, train session 2 → evaluate session 1 | 175,182 | 0.784 | 0.488 | 0.682 | 0.811 | 0.973 | 0.949 | 0.805 | 0.185 |
| Per person, within session 1 (trials 1–5 → trials 6–7) | 50,052 | 0.901 | 0.634 | 0.864 | 0.930 | 0.992 | 0.957 | 0.924 | 0.073 |
| Pooled model, session 1 → session 2 | 175,182 | 0.816 | 0.529 | 0.765 | 0.825 | 0.964 | 0.899 | 0.856 | 0.129 |

What the table says:

- Across days, a per-person model is about one point more accurate than the pooled model
  (0.828 against 0.816, session 1 → 2). The gain is small.
- The per-person models are more confident: 95% of windows are at confidence ≥ 0.6 against 90%
  for the pooled model, and the share of windows that are wrong and still confident is higher
  (0.143 against 0.129). A confidence floor of 0.6 removes few of the per-person errors.
- The direction matters: session 2 → 1 is four points lower than session 1 → 2.
- The spread between people is wide. The weakest participant is near 0.5 in both cross-day
  directions.

### Session 1 → session 2, per person: recall by class

| rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|
| 0.854 | 0.808 | 0.881 | 0.689 | 0.790 | 0.947 |

Wrist extension is the best separated class. Pinch is the weakest; its largest error is being
taken for hand open (5,516 windows).

### Session 1 → session 2, per person: confusion matrix

Rows are the true gesture, columns the predicted one, counts are windows.

| true \ predicted | rest | hand open | hand close | pinch | point | wrist extension |
|---|---|---|---|---|---|---|
| rest | 24944 | 1121 | 491 | 676 | 1710 | 255 |
| hand open | 843 | 23593 | 467 | 2906 | 551 | 837 |
| hand close | 257 | 493 | 25737 | 841 | 1836 | 33 |
| pinch | 195 | 5516 | 1356 | 20110 | 1623 | 397 |
| point | 653 | 1649 | 2778 | 1038 | 23058 | 21 |
| wrist extension | 168 | 745 | 37 | 516 | 73 | 27658 |

### Participants below 0.8 (session 1 → session 2, per person)

14 of 43, by GRABMyo participant number:

| Participant | 8 | 9 | 11 | 14 | 15 | 17 | 23 | 29 | 31 | 32 | 37 | 39 | 40 | 42 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Accuracy | 0.706 | 0.789 | 0.792 | 0.751 | 0.654 | 0.504 | 0.778 | 0.706 | 0.703 | 0.747 | 0.662 | 0.726 | 0.799 | 0.760 |

## Limits

All participants are able-bodied; nothing here says how the model behaves for an amputee or
with electrodes on a residual limb. The figures are for offline windows cut from recorded trials
of a held gesture, not for a live stream with transitions between gestures. The within-session
figure is optimistic, because training and evaluation windows come from the same sitting with
the same electrode placement; the cross-day figures are the ones to read. One seed per model
was run, so differences of a point or so between rows may not hold on a repeat. Session 3 was
not read, so there is no final test figure yet. No figure here is a hardware or real-time
figure: nothing was measured on the QNX target, and no latency is reported.

## Where the numbers are

The run's report is `reports/per_person.json` on the Modal Volume `steadyhand`. It also holds
the accuracy of every participant for each of the four evaluations. It is not in this repository.
