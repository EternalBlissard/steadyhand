# Sample data

`replay_p18.emg` is the replay file for the demo: 20 s of surface EMG, 8 channels at 2048 Hz,
which `emg-resmgr` serves at `/dev/emg` and loops. It is derived from the GRABMyo dataset
(CC BY 4.0, see [NOTICE](../../NOTICE)).

| file | what it is |
|---|---|
| `replay_p18.emg` | the samples, in the format of `ml/emg_format.py` |
| `replay_p18.joins` | sample offsets where two trials meet (`emg-resmgr -j`) |
| `replay_p18.json` | where every segment came from: source trial, start in the converted recording, start in the replay, length |

## What is in it

Four whole 5 s trials of participant 18, session 2, laid end to end. No trial is used twice.

| replay samples | GRABMyo gesture, trial | label |
|---|---|---|
| 0 – 10239 | 17, trial 1 | rest |
| 10240 – 20479 | 15, trial 1 | hand open |
| 20480 – 30719 | 16, trial 1 | hand close |
| 30720 – 40959 | 17, trial 2 | rest |

## What it is not

- It is a curated demo sequence, not naturally continuous EMG, and not evidence of it. The
  joins at 10240, 20480 and 30720 and the wrap from the end back to sample 0 are
  discontinuities. `emg-resmgr` marks the first hop after each one, and windows that would
  cross one must be excluded.
- It is separate from the untouched accuracy evaluation and is not part of it.
- Participant 18 was chosen because its session 1 → session 2 accuracy was the highest (0.992).
  The file shows the pipeline on a recording picked for accuracy, not typical performance.
- The model is trained on session 1; these trials are from session 2. Session 3 is never read.

## Rebuilding it

```
python ml/make_replay.py --source data/processed/emg/s2_p18 --out data/sample/replay_p18 \
    --sequence 17:1,15:1,16:1,17:2 --selection "<the selection sentence above>"
```

`data/processed/emg/s2_p18.emg` and `.json` come from `ml/convert.py` on the session 2
recording of participant 18.

## The second file: `replay_p18_wrist`

`replay_p18_wrist.emg`, `.joins` and `.json` are a second replay file, 25 s, for one target
scenario only (`launch-wrist-respawn` in `fixtures/scenario.cpp`). The demo, `make run`, model
parity and every other scenario play `replay_p18.emg`, which is unchanged; the demo plays the
second file only when it is named (`make run EMG=data/sample/replay_p18_wrist.emg`). The second file is
the first one with a wrist-extension trial put in after hand close, so that the pipeline in the
guest scores wrist-extension windows while a grip is held.

Five whole 5 s trials of participant 18, session 2. No trial is used twice.

| replay samples | GRABMyo gesture, trial | label |
|---|---|---|
| 0 – 10239 | 17, trial 1 | rest |
| 10240 – 20479 | 15, trial 1 | hand open |
| 20480 – 30719 | 16, trial 1 | hand close |
| 30720 – 40959 | 11, trial 1 | wrist extension |
| 40960 – 51199 | 17, trial 2 | rest |

Joins at 10240, 20480, 30720 and 40960; 485 windows, 97 per trial. Everything under "What it
is not" above holds for this file too.

Selection of the wrist trial: the lowest trial number of gesture 11 in session 2 of
participant 18 for which the exported model's Python reference
(`check_model_parity.reference_scores()` on `features.window_features()`) gives class 5 (wrist
extension) for at least 90 of the trial's 97 windows. That is trial 1, with 97 of 97. The
trial was picked by the model's own result on it, so the file shows the pipeline on wrist
windows the model gets right; it says nothing about how often it does. Counts of class 5 for
the seven trials of session 2, in order: 97, 95, 97, 97, 97, 97, 91.

```
python ml/make_replay.py --source data/processed/emg/s2_p18 --out data/sample/replay_p18_wrist \
    --sequence 17:1,15:1,16:1,11:1,17:2 --selection "<the selection sentence of replay_p18_wrist.json>"
```
