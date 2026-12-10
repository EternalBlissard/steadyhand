# steadyhand

An sEMG prosthetic hand controller on **QNX 8.0**: an untrusted gesture
classifier supervised by a small hard-real-time safety supervisor whose state
machine is proved safe in Lean 4.

> Status: early development for the QNX Global Hackathon (Robotics & Medical).
> Nothing here runs yet.

## Idea

A prosthetic hand driven by a machine-learning model must stay safe when the
model crashes, hangs, or guesses wrong. Here the model is one unprivileged QNX
process. A supervisor at the highest priority owns the actuator, checks every
command against a safety envelope, and enforces a deadline. If the model dies
mid-grip, the hand neither drops the object nor crushes it, and it resumes when
the model returns.

## Target

- QNX SDP 8.0 (QNX Everywhere), QEMU x86_64
- Toolchain: `qcc` from SDP 8.0

Build and run instructions will be added as components land.

## What is checked

The claim "the running supervisor agrees with the Lean model" covers audit runs only: runs
where the supervisor is started with `-o` and keeps a step log of every input it processed.
The claim reaches as far as the log's capacity, which the supervisor prints in the run
transcript (`step log: <n> records (audit run)`). If the log fills, control continues, the
log ends with a line `INCOMPLETE`, and the trace checker rejects it: that run is not
evidence. Demo and dashboard runs carry no step log, and no model-agreement claim is made
for them.

## Demo replay data

The demo replays `data/sample/replay_p18.emg`, four GRABMyo trials (rest, hand open, hand close,
rest) spliced end to end and looped: participant 18 was chosen because its session 1 → session 2
accuracy was the highest (0.992), and the file is a curated sequence, not naturally continuous
EMG (see [data/sample/README.md](data/sample/README.md)). A second file,
`data/sample/replay_p18_wrist.emg`, has a wrist-extension trial after hand close; only the target
scenario `launch-wrist-respawn` plays it, the demo does not.

## Licence

Apache-2.0. Sample data derived from GRABMyo (CC BY 4.0); see [NOTICE](NOTICE).
