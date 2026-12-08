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
