# Reproducing the checks from a clean clone

From `git clone` to a green check, in two halves:

- **Host half**: the Lean proofs, the trace replay, the coverage check and the host tests.
  Needs no QNX. Proved from a clean clone (see [What was reproduced](#what-was-reproduced)).
- **Guest half**: the scenarios and the model parity in a QNX 8.0 guest under QEMU. Needs your
  own QNX SDP 8.0. Proved from a clean clone on the development laptop, with the SDP already
  installed there (see [What was reproduced](#what-was-reproduced)).

This repository contains no QNX file: no SDP file, no built image, no QNX binary, no licence
key. Without an SDP of your own only the host half runs. QNX builds and guest runs belong on
your own machine under your own licence; this project runs none of them on a CI or cloud
machine.

Every command below is typed in the clone's top directory unless it says otherwise.

## What you need

### Host half

The right-hand column is what the machine of the recorded run had. Other versions were not
tried, except where a line says so.

| Needed | Used for | Version of the recorded run |
|---|---|---|
| Linux, x86_64 | everything | Ubuntu 24.04.4 LTS under WSL2 (kernel 5.15.167.4) |
| `git`, GNU `make`, `bash` | clone, `make` targets, scripts | git 2.43.0, GNU Make 4.3 |
| `g++` with C++20, and its `gcov` | host tests, trace replay, coverage of `supervisor/step.cpp` | g++ 13.3.0, gcov 13.3.0 |
| Python 3.11 or later (`tomllib`), as `python3` | generators, checkers, `pytest` | Python 3.13.5 (Miniconda) |
| Python packages `numpy`, `pytest` | host tests | numpy 2.0.2, pytest 9.1.1 |
| Python package `torch` (optional) | four tests of `tests/test_final_eval.py` | torch 2.12.1 |
| Lean 4 through `elan` (`lake` and `lean` on the `PATH`) | model, proofs, trace generator | elan 4.2.1; Lean 4.29.1, the version pinned in `lean/lean-toolchain` |

Notes:

- `elan` fetches the pinned Lean version at the first `lake` call if it is not installed yet;
  that needs a network connection once. The Lean project has no outside package
  (`lean/lake-manifest.json` lists none), so nothing else is downloaded.
- Without `torch` the four tests are skipped and the report counts four fewer. This was tried
  on 2026-12-11 for the `pytest` stage only (`591 passed` instead of the `595 passed` of that
  day), with `torch`, `modal`, `scipy` and `pandas` made unimportable; the other stages of the
  host check import none of them.
- There is no `requirements.txt`; the table is the list.

To see what a machine has:

```
g++ --version
gcov --version
python3 --version
python3 -c "import numpy, pytest; print(numpy.__version__, pytest.__version__)"
elan --version
cat lean/lean-toolchain
```

### Guest half (in addition)

| Needed | Used for |
|---|---|
| QNX SDP 8.0, obtained from QNX under your own licence | cross-compiler (`qcc`, `q++`), `mkqnximage`, `secpolcompile`, `secpolpush` |
| `qemu-system-x86_64` | the guest: 2 virtual CPUs, 1 GB of memory (recorded machine: QEMU 8.2.2) |
| `ssh`, `scp`, `ssh-keygen` | every command in the guest goes over ssh (recorded machine: OpenSSH 9.6) |
| `/dev/kvm` writable by you (optional) | without it QEMU emulates (`qnx/run-guest.sh` says "expect slow and uneven timing"); the recorded machine has KVM; nothing was run without it |
| TCP ports 2222 and 9100 free on the loopback address; 9200 and 8600 for the demo | ssh into the guest and the control route; telemetry and the page |

Two places outside the clone, both set by environment variables that the `Makefile` and the
scripts read:

| Variable | Default | What it is |
|---|---|---|
| `QNX_SDP` | `~/qnx800` | the SDP install directory, the one holding `qnxsdp-env.sh` |
| `IMAGE_DIR` | `~/qnx-img` | image work directory, created by `qnx/build-image.sh`; holds the built image, the guest's console log and `guest_key`, an ssh key made for this local guest only |

To use other places, export both in the shell before any command of the guest half, for
example `export QNX_SDP=/opt/qnx800 IMAGE_DIR=$HOME/qnx-img-clean`.

Neither directory is in the repository and nothing from them is ever committed: `build/` is
ignored, and the image, the key and the compiled policy all live outside the tracked files.

## Host check

```
git clone --branch g4 <address of this repository> steadyhand
cd steadyhand
make check-host
```

(`g4` is the branch being worked on; `main` holds the last state whose full check passed.)

Expected, two lines:

```
host       PASS  616 passed, 294575 steps in 82 traces, 0 mismatches
check      PASS at <commit>
```

(616 is the count at commit `078170e`; it grows with the tests.) The full output is in
`build/check/host.log`. On a `FAIL` the report prints the log's last
five lines.

What the host check does, in this order (`make test-host`): checks that the generated parameter
files match `common/params.toml`; builds the Lean model and every proof and fails on a `sorry`
or an axiom beyond Lean's standard three; generates traces from the Lean model and replays them
through `supervisor/step.cpp`; checks that those traces run every line and branch of `step.cpp`
apart from a written list; runs the C++ host tests; checks that `common/model.h` is what the
exporter writes; runs `pytest` over `tests/`.

Time on the recorded machine (host time on a laptop, not a guest time): 1 min 38 s for the
first run in a fresh clone, of which `pytest` took 69 s.

Known and repaired: two tests of `tests/test_bridge.py` failed now and then. One spent the
1000 ms a supervisor status stays fresh on its own file writes between the status and the
request, and failed when the disk was slow (12 of 300 runs under a disk-write load, 0 of 867
without). The other waited for a state of the replay stream that lasts about 10 ms. Both wait
now for a state that stays; after that, 20 of 20 runs of `make check-host` passed on the
recorded machine. A red there is still not a pass; keep `build/check/host.log` and run again.

On WSL2: if tests of `tests/test_bridge.py` fail now and then and their waits run long, the
wall clock may be stepping against the monotonic clock (seen on the recorded machine: about
1.6 s back every 32 s; the Python in use timed its lock waits by the wall clock). Check with
`journalctl -b | grep -c "Clock change detected"`, twice, a minute apart. On the recorded
machine the count stood still (49) while a 70 s comparison of the two clocks showed no step.

## Guest check

Proved from a clean clone with an image directory of its own (2026-12-14, see
[What was reproduced](#what-was-reproduced)). Export `QNX_SDP` and `IMAGE_DIR` first if yours
are not the defaults.

```
qnx/build-image.sh
make guest-up
make check
```

1. `qnx/build-image.sh` builds two small programs from `qnx/hello-msg/` with the SDP's
   compiler, makes `IMAGE_DIR/guest_key` if there is none, and builds a stock QEMU image with
   the SDP's `mkqnximage`, plus those two programs, a boot self-test, and the compiled
   security policy with the SDP's `secpolpush`, pushed at boot. It is needed once, and again
   when a file under `qnx/image/` or `qnx/hello-msg/` changes (after a change of the policy
   source alone, `make guest-up` pushes the new policy over the image's until the next
   rebuild). A rebuild replaces the guest's disk. Its last lines:

   ```
   policy: <number> <size> (checksum and size of /proc/boot/secpol.bin in this image)
   ...
   image: <IMAGE_DIR>/output/disk-qemu.vmdk
   ```

   The image
   description it writes into `IMAGE_DIR` names this clone's absolute path, so build the image
   from the clone you are going to use, or give each clone its own `IMAGE_DIR`.
2. `make guest-up` starts the guest, waits until it answers over ssh, compiles the security
   policy (`qnx/image/secpol/steadyhand.secpol`, see [security.md](security.md)) and compares
   it with the one the guest pushed at its boot; the launcher starts nothing without a
   policy. Expected:

   ```
   guest      up (started)
   policy     already in force from boot (the image's policy; steadyhand.secpol, checksum <number>)
   ```

   If the policy source changed after the image was built, the second line is instead
   `policy     pushed over the image's boot policy (checksum <number>) (steadyhand.secpol,
   checksum <number>); new ssh logins answer; ...`.

   The guest's console is written to `IMAGE_DIR/output/qemu.out`. A good boot shows the
   policy line and the self-test there, and then the line the start script waits for:

   ```
   ---> steadyhand security policy pushed at boot
   ---> steadyhand G0 self-test
   server: attached "steadyhand-hello", chid 1, timer 100 ms
   ...
   server: done, 4 messages, <n> timer pulses
   ---> steadyhand G0 self-test finished
   Startup complete
   ```

3. `make check` runs the host check, starts the guest if it is not up, cross-builds the
   programs, runs the scenarios in the guest and compares the model's scores in the guest with
   Python. Expected (figures of 2026-12-14 on the recorded machine, commit `078170e`, in the
   clean clone):

   ```
   host       PASS  616 passed, 294575 steps in 82 traces, 0 mismatches
   guest      up (already running)
   policy     already in force from boot (the image's policy; steadyhand.secpol, checksum <number>)
   target     PASS  scenario summary: 49 scenario(s), 0 failed check(s)
   model      41 log(s) agree with the Lean model, 0 with a mismatch or violation
   senders    42 log(s) agree with the fixtures' records, 0 disagree; dropped-line self-check 3/3
   order      trace-order agrees: ...; trace-order-fail agrees: ..., 1 run(s) failed on a named tick; lost buffers 0; self-check 8/8
   parity     PASS  388 + 34 + 34 windows in the guest agree with Python; largest score difference 2.9e-06 (limit 1e-05)
   check      PASS at <commit>
   ```

   Full output: `build/check/target.log` and `build/check/parity.log`; per scenario under
   `build/qnx/run/`. The guest part took about three and a half minutes on 2026-12-11; the
   whole `make check` in the clean clone, first build included, took 6 min 7 s (QEMU guest on
   a laptop with KVM; not a hardware figure).

Only one guest can run at a time: the ports are fixed. `make guest-down` stops it.

### Memory, and what a guest stall looks like

Run `free -m` before `make check`. With swap in use above about 500 MB or less than about
1.5 GB available, the whole guest was seen to stand still at times (once for 214 ms; one
virtual CPU alone for up to 439 ms; QEMU guest on a laptop). That is longer than
`forceMaxAgeMs` (100 ms), so a run fails although nothing in the pipeline is wrong.

- A red scenario whose supervisor log shows the ticks themselves stopping is such a stall.
- `NOT CHECKED` from the `order` line is the checker declining to guess from a capture it
  cannot read fully.

In both cases keep the logs and run again. Neither is a pass.

## Demo

```
make run
```

Needs the guest half. It starts the pipeline in the guest and the bridge on the host and
prints the page's address (`page http://127.0.0.1:<port>/?live=1`). Paste that address into a
browser on the same machine; a click on it in an editor's terminal may open a forwarded port
that shows no data. Ctrl-C stops both ends. From the clean clone it was started once, the
address answered and an interrupt stopped both ends; the page itself was not looked at there
(see [What was reproduced](#what-was-reproduced)).
`make run EMG=data/sample/replay_p18_wrist.emg` plays the five-trial file with the
wrist-extension trial instead of the four-trial one (any replay file with its `.joins` file
beside it).

`make replay REC=<file>` shows a recording that `make run` wrote under `host/sessions/`; it
needs no QNX, but there is no recording in the repository.

## Not needed to reproduce

- The GRABMyo download (`ml/fetch_grabmyo.sh`, about 10 GB), training and the Modal jobs
  (`ml/modal_*.py`). The demo's replay files (`data/sample/`) and the exported model
  (`common/model.h`) are committed.
- `make params` and `make model`: `common/params.h`, `lean/Steadyhand/Params.lean` and
  `common/model.h` are committed, and the host check fails if they do not match their sources.
- Chromium: only `make dashboard-check` uses it, and that is not part of `make check`.
- The measurement series (`make measure` and the others): reports, not checks.

## What was reproduced

Two runs, both on the laptop the project is developed on (Ubuntu 24.04.4 LTS under WSL2,
versions as in the tables above). All guest figures are QEMU guest figures on that laptop, not
hardware figures.

### Host half, 2026-12-11

| | |
|---|---|
| What | a fresh `git clone --branch g4` from the remote into an empty directory, then `make check-host`, following the "Host check" section |
| Commit | `f7f0925`, the commit before the one that added this document; the two differ only in this file and `README.md` |
| Result | `host       PASS  595 passed, 294575 steps in 82 traces, 0 mismatches`, `check      PASS at f7f0925`; `git status --short` empty afterwards |
| `free -m` before | swap 2 MB in use, 3175 MB available |

### Guest half and demo, 2026-12-14

| | |
|---|---|
| What | a fresh `git clone --branch g4` from the remote into an empty directory; `QNX_SDP` and `IMAGE_DIR` exported, `IMAGE_DIR` naming a directory that did not exist; then `qnx/build-image.sh`, `make guest-up`, `make check`, `make run`, following the "Guest check" and "Demo" sections and typing nothing else in the clone |
| Commit | `078170e` (tree `691a8eb270114da6167a1e5cc67e63b5baa3dec3`). The commit that added this record differs from it only in this file and `README.md` |
| Image | built by the clone in its own image directory in 7 s; the image directory of the daily work was not used: its guest was stopped before and a listing of its files (path, size, time) was the same afterwards |
| Boot | `make guest-up` printed the two expected lines; the console showed the policy line, the self-test (`server: done, 4 messages, 8 timer pulses`) and `Startup complete` |
| Result | the nine lines of the "Guest check" section, ending `target     PASS  scenario summary: 49 scenario(s), 0 failed check(s)`, `parity     PASS  388 + 34 + 34 windows in the guest agree with Python; largest score difference 2.9e-06 (limit 1e-05)`, `check      PASS at 078170e`; first attempt, 6 min 7 s; `git status --short` empty afterwards |
| Same as the daily checkout | `make check` passed at `078170e` in the daily checkout too, on its own image. Equal in both: the commit, the tree, the SHA-256 of `common/model.h`, of `common/params.h` and of the compiled policy `build/secpol/steadyhand.bin`, and the checksum in the `policy` line (2395165573) |
| Demo | `make run` printed `page http://127.0.0.1:8600/?live=1`; a request to that address was answered with status 200; run 1 started; an interrupt after 20 s stopped both ends (`launcher ... exit 0`); `/data/steadyhand-run/run.log` was there. No browser was opened: what the page shows was not looked at from the clone |
| `free -m` before `make check` | swap 1075 MB in use, 3400 MB available; other programs were open on the laptop. Above the mark of the memory section; no stall was seen in this run |

Found on the way and repaired: `qnx/build-image.sh` failed at once and without a message in an
image directory that did not exist yet (it made `guest_key` there first, and `mkqnximage` then
refused the directory as not empty). Repaired in `078170e`, the commit this run is recorded
at; the directory of the failed attempt was kept and the run above used a new one.

### The state before: tag `g3-passed`, 2026-12-14

| | |
|---|---|
| What | a fresh `git clone --branch g3-passed` into an empty directory, an image directory of its own, then `qnx/build-image.sh`, `make guest-up`, `make check` |
| Commit | `5195f94` (tree `c79a55496a97051ef668eccad1a5d0cea11bfa72`) |
| One step beyond the tag's own files | the tag carries the script defect named above. So `mkqnximage --type=qemu --arch=x86_64 --noprompt` was run once by hand in the empty image directory before `qnx/build-image.sh` |
| Result | `host       PASS  595 passed, 294575 steps in 82 traces, 0 mismatches`, `target     PASS  scenario summary: 49 scenario(s), 0 failed check(s)`, `check      PASS at 5195f94`; first attempt, 5 min 53 s; `git status --short` empty afterwards |
| `free -m` before | swap 1517 MB in use, 3658 MB available |

At that tag the image carries no policy; `make guest-up` pushes it (`policy     pushed
(steadyhand.secpol, checksum 656605154); new ssh logins answer`).

### What this shows and what it does not

- It shows that the repository is complete for both halves: nothing outside the tracked
  files was needed, apart from the tools in the tables and an installed QNX SDP 8.0.
- It does not show a bare machine. The SDP, QEMU, Lean, the Python packages and everything
  else in the tables were already installed there; no installation step was carried out for
  these runs.
- One laptop, with KVM. No other host and no run without KVM.
- Each guest run is one run. The stalls of the memory section can still turn a run red.
