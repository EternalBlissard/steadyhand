# steadyhand — working rules for agent sessions

sEMG prosthetic-hand controller on QNX 8.0 (simulation). An untrusted classifier runs under a
supervisor whose step function is modelled and proved in Lean 4.

## How a session works

- One task per session. Start with `/sh-start <task id>`, finish with `/sh-done`.
- Read only the task's brief and the state file. Both live in the private planning checkout at
  `../steadyhand-plan/` (`STATE.md`, `docs/briefs/<task>.md`). Do not open `docs/PLAN.md` there;
  it is an archive. If a brief cites a decision id and the wording matters, run
  `../steadyhand-plan/tools/brief-context <id>`.
- Nothing from the planning checkout is ever copied into this repository.
- Stop and hand off (`/sh-done --partial`) when: the same failure survives three different fixes;
  the task needs a file or decision the brief does not name; or about 40 tool calls have passed
  beyond the plan stated at the start and the check is still red.

## Commands

| Command | What it does |
|---|---|
| `make check` | Host tests, then the scenarios and model parity in the QNX guest. Short report; full output in `build/check/`. Starts the guest if needed. |
| `make check-host` | Host tests only. Needs no QNX. |
| `make status` | Branch, uncommitted files, guest up or down, last check result. |
| `make guest-up` / `make guest-down` | Start (and wait for) the guest and make sure the source's security policy is in force in it (pushed only if it differs from the image's), or stop the guest. |
| `make run` | Demo run: guest, `launcher -s -l` in it, bridge on the host; prints the page's address. Ctrl-C stops both ends. Guest log: `/data/steadyhand-run/run.log`. `EMG=<file.emg>` plays another replay file than `data/sample/replay_p18.emg` (its `.joins` beside it). |
| `make scenarios SCENARIO=<name>` | One target scenario; output in `build/qnx/run/<name>/`. |
| `make measure` | Baseline timing series (`qnx/measure.sh baseline`): restarts the guest, five valid runs of 120 s on the unloaded pipeline, void when host memory is short. Report written anew in `build/measure/baseline/`, with `host-gaps.md` (arrival gaps of telemetry and status lines on the host); chooses no limit. Not part of `make check`. About 12 minutes. |
| `make measure-load` | The same series under the starvation load (`qnx/measure.sh load`): 10 times `faultctl flood` per run; every quantity in a load, after a load and between loads. Report written anew in `build/measure/load/`, with `host-gaps.md` as in `make measure`; chooses no limit. Not part of `make check`. About 12 minutes. |
| `make measure-events` | The same series under a flood of refused event requests (`qnx/measure.sh events`): 10 times `fixtures/event_flood.cpp` per run, started by the series itself; every quantity in a flood, after a flood and between floods, plus table F (requests, ring entries lost, status lines, log bytes). Report written anew in `build/measure/events/`, with `host-gaps.md`; chooses no limit. Not part of `make check`. About 12 minutes, about 40 MB under `build/`. |
| `make measure-ladder` | The event-request flood at rising rates (`qnx/flood-ladder.sh`): per rate (500, 1000, 1500, 2000, 4000, 8000, 16000, `max`) one `qnx/measure.sh events` series with `FLOOD_RATE`, each on a fresh guest, 2 valid runs of 120 s with 10 floods; a Failed run is a result and the ladder goes on. Summary by `tests/flood_ladder.py` in `build/measure/ladder/` (`ladder.md`: per step the achieved rate and which fixed threshold was met), steps in `build/measure/events-<rate>/`; `STEPS` names fewer; chooses no limit. Not part of `make check`. About 40 minutes, about 350 MB under `build/`. |
| `make starve-trace` | Arm B of the starvation series under the kernel tracer (`qnx/run-scenarios.sh starve-trace`): restarts the guest, five valid runs, each capture read by `tests/trace_lift.py`. Report written anew in `build/measure/starve-trace/`; order and priorities only. Not part of `make check`. About 3 minutes. |
| `make params` | Regenerate `common/params.h` and `lean/Steadyhand/Params.lean` from `common/params.toml`. |
| `qnx/build-image.sh` | Rebuild the guest image (only when files inside the image change; the security policy is one of them). Replaces the guest's disk. |

Read the short report first. Open a log under `build/check/` only for a stage that failed.

Before any `make check`, in every task and at a gate: run `free -m`. If swap used is above 1 GB
or available memory is below 1.5 GB, say so before running and in the report: on a
memory-starved laptop the whole guest stands still at times and runs fail on `forceMaxAgeMs`.
A red whose supervisor log shows the ticks themselves stopping is a guest stall; a `NOT CHECKED`
from the order stage is the checker declining to guess. Both: keep the logs, say so, rerun.
Neither ever counts as a pass.

## QNX facts that cost time once already

- SDP at `~/qnx800`; image work directory `~/qnx-img`. The make targets source the environment.
- Target code builds with `-std=gnu++20`. Strict `c++20` hides POSIX and QNX declarations.
- Guest networking is QEMU user-mode: ssh on host port 2222, guest reaches the host at 10.0.2.2.
  After a fresh boot the guest needs about 15 s before ssh answers; `make guest-up` waits.
- The image carries the security policy and pushes it at boot (`qnx/build-image.sh`,
  `docs/security.md`); the launcher starts nothing without one. `make guest-up` compares it
  with the source (`qnx/secpol-push.sh`) and pushes only a changed source; that push is gone
  at a guest boot, so rebuild the image after a policy change that is to stay.
- The guest has no `nc`. Use `qnx/hello-msg/net_probe` for a TCP check.
- All timings are QEMU guest times on a laptop. Report them as such, never as hardware figures.

## Licence rules (QNX non-commercial licence) — no exceptions

- No QNX builds or target runs on CI, Modal or any cloud machine. Host tests are the only checks
  that may run elsewhere.
- No SDP files, built images or QNX binaries in any repository. `build/` stays ignored.
- Never read, print or copy licence keys or files under `~/.qnx`.

## Code rules

- State changes only through `step()` (`supervisor/step.cpp`), which must match
  `lean/Steadyhand/Step.lean` exactly. A change to one is a change to both, plus `make check`.
- Parameters change only in `common/params.toml`, then `make params`.
- A change to the Lean model, `params.toml`, message layouts (`common/messages.h`) or the
  supervisor's decision logic that the brief does not name: stop and ask.
- Machine-learning jobs: sessions 1 and 2 of the dataset only; session 3 is never read. Light jobs
  on CPU. At most 10 GPU containers at once, no H200, never stop other apps.

## Git

- One branch per gate: `g2`, `g3`, `g4`. Tasks commit straight onto the current gate branch.
- Commit subject starts with the task id: `E1: split the decision core out of the wrapper`.
  Unfinished work that must be kept: `WIP E3: ...`, on the gate branch only.
- `main` is the last gate that passed. It changes only by a gate merge, followed by a tag
  `gN-passed`.

## What a session may do without asking

| Action | Rule |
|---|---|
| Edit code, run host tests, run guest scenarios | Free |
| Commit to the gate branch | Free once `make check` is green (or as `WIP`) |
| Push the gate branch | Free at `/sh-done` |
| Change a decided contract, the Lean model or `params.toml` beyond the brief | Stop and ask; record the question in the state file |
| Send code or plans to an outside provider | Ask every time |
| Merge to `main`, open a pull request, change repository visibility | Ask every time |
| Anything touching licence material or QNX binaries in a repository | Never |

## Deleting

Before any command that deletes something (`rm`, `git rm`, `git clean`, `git branch -D`,
`git reset --hard`, `sed -i` that drops lines, removing files in the guest or the planning
checkout): first say in one line what is deleted and why, then run it. Never fold a deletion
silently into a longer command.

## At a gate

When the state file says every task of the gate is done:

1. Before the gate's check: the laptop was restarted that day, no other agent session or editor
   window is working, and `free -m` shows swap nearly empty and more than 2 GB available. Start
   the guest fresh (`make guest-down`, `make guest-up`). Reason: with memory exhausted the guest
   was seen to stand still, once whole for 214 ms and CPU 0 alone for up to 439 ms (Dec 9 probe
   logs), which fails runs on `forceMaxAgeMs` (suspected cause; write the `free -m` line into
   the gate log row).
2. Run `make check` and keep the report. A red whose supervisor log shows the ticks themselves
   stopping is a guest stall: keep the logs, say so, rerun. It never counts as a pass.
3. Start one helper agent on Opus 5.5 to build the gate report page (an Artifact). It reads only:
   the state file, the gate log row, the check report and transcript header, `git log` since the
   previous gate tag in both checkouts, and the briefs closed in this gate. Page sections:
   verdict; what now works; evidence with sources; not verified and known limits; decisions made;
   what the owner must do; next gate. Never on the page: licence keys, QNX file contents, the
   owner's name, email or handle.
4. Record the page's address in the state file. The owner runs the gate checks personally, then
   decides on the merge to `main`.

## Reporting

End of task: at most five lines. What changed, what was verified and how, what was not verified,
and one line "Needs your eyes: yes/no, why". Say "yes" whenever the task touched the Lean model,
`params.toml`, message layouts or the supervisor's decision logic.
