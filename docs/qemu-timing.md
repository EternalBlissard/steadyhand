# QEMU timing record

Every timing number produced by this project comes from a QEMU guest on a shared
laptop. None of them is a hardware measurement and none is a worst-case bound.

## Environment (2026-11-22)

| Item | Value |
|---|---|
| Host CPU | AMD Ryzen 7 5800U, 8 logical processors given to WSL |
| Host OS | Ubuntu 24.04 on WSL2, kernel 5.15.167.4-microsoft-standard-WSL2 |
| Host memory | about 7 GB visible to WSL |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18) |
| Acceleration | KVM on (`--enable-kvm --cpu host`), nested under the WSL2 virtual machine |
| Guest | QNX 8.0.0 x86_64, 2 virtual CPUs, 1 GB RAM |
| Guest clock source seen by tracelogger | 1,724,231,230 cycles per second |
| Launch command | printed by `qnx/run-guest.sh` on every start |

## Measurements so far

| What | Value | Notes |
|---|---|---|
| Boot to "Startup complete" | 4 to 5 s | three boots, wall clock, one-second resolution |
| 100 ms periodic timer | 8 pulses during about 0.8 s of client activity | consistent with the period; not a jitter measurement |

Latency and jitter of the real pipeline without load: the section "Baseline, unloaded pipeline"
below. Force age under the classifier starvation load, from the starvation experiment: the
section "Under the starvation load: force age only" below it. Every quantity of the baseline
under that load: the section "Under the starvation load: all quantities". Arrival gaps of
telemetry and status lines on the host, unloaded and under that load: the section "Arrival on
the host: telemetry and status lines". The kernel trace under the load is in `docs/trace.md`
and `docs/scheduling.md`. The same distributions under a flood of refused event requests: the
section "Under an event-request flood: refused requests"; that flood at rising rates, up to
back to back: the section "Event-request flood at rising rates". What paused in the short
disturbances those sections name, and how often such events occur in all runs on disk: the
section "The disturbances: whole-guest pause or inside the guest". An event-request flood that the
supervisor answers (requests from its parent) was measured only as scenario `events-flood`;
any deadline measurement has not been made yet. Which limits were chosen from these sections,
and with what margin: the last section, "Limits chosen".

Priorities and CPUs of the pipeline's processes and threads, and how they were read back from
the guest's kernel: `docs/scheduling.md`.

## Baseline, unloaded pipeline (2026-12-10)

**Status: full series. 5 valid runs of the 5 wanted in 5 attempts, none VOID, none REFUSED, with
the swap limit of the void rule at 1000 MB for this day instead of the standing 500 MB (see
"How it was measured" and "Limits").**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`. None is a hardware figure, none is a worst case, and no limit is chosen
here: `forceMaxAgeMs` and every other parameter are as they were.

### How it was measured

`make measure` (`qnx/measure.sh baseline`, report by `tests/measure_report.py`). The guest is
stopped and started, `fixtures/clock_probe.cpp` runs once with no pipeline up, then per run:
`free -m` on the host; the launcher in the guest over one ssh session, as in `make run` plus
the audit prefix (`launcher -b . -f replay_p18.emg -j replay_p18.joins -o /dev/shmem/base<N>
-l /dev/shmem/base<N>.log -s -t 10.0.2.2:9300`, a telemetry listener on the host); 120 s in
which nothing else is started in the guest; `SIGTERM` to the launcher; `free -m` again; only
then the copy of the records to the host. Every file written in the guest during a run is in
`/dev/shmem`, the guest's memory file system. The supervisor keeps its records in memory and
writes them at exit; hand-sim and the classifier write one flushed line per exchange or
window, after the reply or before the send as their headers say.

A run is VOID, and in no figure, if either `free -m` reading shows swap used above the swap
limit or less than 1500 MB available. The swap limit is 500 MB unless the series is started
with another (`SWAP_LIMIT_MB`; from Dec 14 on the scripts' own default is 1000 MB by the
project owner's decision, so a series started after that day without the variable is judged
at 1000 MB, while every series in this document was judged at the limit its section names,
"standing limit" meaning 500 MB throughout); the script writes the limit into every run's record and the
report prints it. This series was started with `SWAP_LIMIT_MB=1000`, the project owner's
limit for 2026-12-10 only: the host had 803 MB of swap in use before the series and no
restart that day. By the standing 500 MB limit all five runs would be VOID. A run whose records
do not agree (sample numbers in `.times`, `.meas` and hand-sim's `M` lines; command inputs
against the classifier's sent windows) is REFUSED, not repaired; there was none. No sample was
removed from a valid run. No run Failed.

An earlier series of the same day (started 10:06 UTC, limit 500 MB) ended with 3 valid runs
of 5; it is in no figure here.

Each `make measure` writes its report anew under `build/measure/baseline/` (not committed);
the tables here were copied from that report by hand and change only when someone does so again.

### Environment of the day

| Item | Value |
|---|---|
| Date, revision | 2026-12-10, series started 10:50 UTC; code at `a84effa` plus this task's changes |
| Host | the laptop of the table above; Linux 5.15.167.4-microsoft-standard-WSL2; no other session was working on the host, two idle ones were open |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18), KVM nested under WSL2, 2 virtual CPUs, 1 GB |
| Guest | QNX 8.0.0 x86_64, started fresh before the series |
| Pipeline | priorities and CPUs of `docs/scheduling.md`; status lines and telemetry on |
| Run length | 120 s from the launcher's start |
| Void rule | swap used above 1000 MB (this day's limit; standing limit 500 MB) or less than 1500 MB available, at either reading |

Host memory per run, the `Mem:` and `Swap:` lines of `free -m` as they were (MB; Mem: total
used free shared buff/cache available; Swap: total used free):

```
run1  started 2026-12-10T10:50:34Z  VALID
  before Mem:            7614        4610         499          13        2809        3003
  before Swap:           2048         803        1244
  after Mem:            7614        4679         427          13        2813        2934
  after Swap:           2048         803        1244
run2  started 2026-12-10T10:52:36Z  VALID
  before Mem:            7614        4673         429          13        2816        2940
  before Swap:           2048         803        1244
  after Mem:            7614        4696         396          13        2826        2917
  after Swap:           2048         803        1244
run3  started 2026-12-10T10:54:37Z  VALID
  before Mem:            7614        4695         394          13        2829        2918
  before Swap:           2048         803        1244
  after Mem:            7614        4703         378          13        2837        2910
  after Swap:           2048         803        1244
run4  started 2026-12-10T10:56:38Z  VALID
  before Mem:            7614        4693         385          13        2840        2920
  before Swap:           2048         803        1244
  after Mem:            7614        4725         348          13        2844        2888
  after Swap:           2048         801        1246
run5  started 2026-12-10T10:58:39Z  VALID
  before Mem:            7614        4722         349          13        2848        2892
  before Swap:           2048         801        1246
  after Mem:            7614        4727         339          13        2852        2886
  after Swap:           2048         801        1246
```

### What each quantity is

1. **Force age**: the `ageUs` the wrapper computes in `onForce()` for every sample that becomes
   an input: its clock reading when it handles the sample minus the sample's own timestamp.
2. **Force cadence**: difference between consecutive samples, (a) of hand-sim's timestamps at
   the source, (b) of the supervisor's stamps when it handled them.
3. **Command gap**: difference between the supervisor's stamps of consecutive command inputs
   of one run and one classifier. Two classes that are never merged: (a) windows of
   consecutive hops (one hop is 50 ms of signal), (b) across a dropped window: each join and
   the wrap of the replay make the classifier collect four new hops. (c) is the classifier's
   own `ageUs`: last hop completed to just before the send.
4. **Command-to-application delay**: from the supervisor's stamp of a command handled as input
   number g of its run to the moment hand-sim holds an accepted reply of the same run with
   generation at least g (the supervisor's generation is the number of inputs of the run,
   checked in the code). It ends when hand-sim has the snapshot. The plant step that uses it
   comes one 10 ms period later; that period is stated, not measured. (b) is the same for the
   commands whose record shows a changed target.
5. **Tick lateness**: (a) spacing of consecutive ticks of a run minus 10 ms; (b) each tick's
   stamp minus a 10 ms grid laid from the run's first tick. (b) also contains any drift between
   the timer and the clock. Timer overruns reported by the kernel: 0 in every run.
6. **Clock**: what `clock_probe` saw at FIFO 20 on CPU 0 with no pipeline running.

The supervisor's stamps are in whole microseconds (truncated), hand-sim's in nanoseconds.

### Figures

**1 Force age (the wrapper's ageUs of every force input). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11996 | 1 | 3 | 18 | 246 | 1163 |
| run2 | 11999 | 1 | 3 | 35 | 288 | 738 |
| run3 | 11990 | 1 | 3 | 19 | 298 | 1538 |
| run4 | 11998 | 1 | 2 | 14 | 145 | 504 |
| run5 | 11999 | 1 | 3 | 19 | 50 | 199 |
| all 5 valid runs | 59982 | 1 | 3 | 20 | 226 | 1538 |

**2a Force cadence at the source (hand-sim's timestamps). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11996 | 6068.0 | 9999.0 | 10290.2 | 11301.2 | 13610.1 |
| run2 | 11999 | 7396.0 | 9999.3 | 10336.7 | 11746.7 | 12673.8 |
| run3 | 11990 | 6905.8 | 9999.1 | 10378.5 | 12366.5 | 13082.1 |
| run4 | 11998 | 6423.2 | 9999.5 | 10220.9 | 11273.5 | 12532.3 |
| run5 | 11999 | 7354.6 | 9998.7 | 10213.3 | 10648.0 | 12620.3 |
| all 5 valid runs | 59982 | 6068.0 | 9999.2 | 10264.4 | 11803.6 | 13610.1 |

**2b Force cadence at the supervisor (its stamps). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11995 | 4703 | 9999 | 10303 | 11331 | 13875 |
| run2 | 11998 | 6795 | 9999 | 10337 | 12091 | 13274 |
| run3 | 11989 | 6700 | 9999 | 10393 | 12592 | 13341 |
| run4 | 11997 | 6420 | 9999 | 10225 | 11461 | 12531 |
| run5 | 11998 | 7355 | 9999 | 10222 | 10612 | 12619 |
| all 5 valid runs | 59977 | 4703 | 9999 | 10271 | 11983 | 13875 |

**3a Command gap, windows of consecutive hops. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2301 | 46670 | 50002 | 52186 | 53047 | 53245 |
| run2 | 2302 | 47068 | 49999 | 50358 | 52150 | 52856 |
| run3 | 2300 | 49139 | 50000 | 50346 | 50788 | 51001 |
| run4 | 2302 | 49294 | 50004 | 50348 | 50610 | 50706 |
| run5 | 2302 | 49116 | 49997 | 50367 | 50683 | 50848 |
| all 5 valid runs | 11507 | 46670 | 50000 | 50500 | 52595 | 53245 |

**3b Command gap across a dropped window (join, wrap, overrun). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 23 | 199656 | 199941 | 200341 | 200341 | 200341 |
| run2 | 23 | 199651 | 199996 | 200273 | 200273 | 200273 |
| run3 | 23 | 199750 | 200007 | 200259 | 200259 | 200259 |
| run4 | 23 | 199769 | 199961 | 200243 | 200243 | 200243 |
| run5 | 23 | 199715 | 200075 | 200268 | 200268 | 200268 |
| all 5 valid runs | 115 | 199651 | 199996 | 200273 | 200341 | 200341 |

**3c Window age at the send (classifier's ageUs). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2325 | 38 | 77 | 540 | 1009 | 1173 |
| run2 | 2326 | 38 | 63 | 191 | 397 | 996 |
| run3 | 2324 | 38 | 70 | 112 | 219 | 981 |
| run4 | 2326 | 39 | 71 | 154 | 263 | 449 |
| run5 | 2326 | 37 | 73 | 161 | 246 | 377 |
| all 5 valid runs | 11627 | 37 | 71 | 192 | 656 | 1173 |

The command figures were measured with emg-resmgr as `docs/scheduling.md` describes it: it
serves the classifier's reads at the classifier's priority 10, and its timer pulse arrives at
30. Whether that matters under load is open (T5ic).

Since emg-resmgr registers each window with the supervisor (source receipts, `-R` from the
launcher), the delivery of a hop that completes a window includes one message round trip to
the supervisor before the classifier's read is answered. The series of 2026-12-10 in this
document were all measured before that, so their 3a to 3c and command delays are figures of
the pipeline without the registration. The baseline and the starvation-load series were run
again with it on 2026-12-11: see "Source receipts: age at admission and registry depth". The
event-request flood series, the ladder and the starvation trace were not.

**4a Command-to-application delay, every command. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2325 | 520.1 | 3785.6 | 4726.4 | 5799.7 | 6349.9 |
| run2 | 2326 | 674.4 | 3821.1 | 4137.5 | 4813.0 | 5930.3 |
| run3 | 2324 | 2862.2 | 3782.6 | 4062.0 | 4288.0 | 4859.9 |
| run4 | 2326 | 42.8 | 757.7 | 995.2 | 1426.2 | 1652.4 |
| run5 | 2326 | 3808.2 | 4767.5 | 5036.5 | 5868.1 | 6322.0 |
| all 5 valid runs | 11627 | 42.8 | 3797.7 | 4946.6 | 5318.0 | 6349.9 |

**4b Command-to-application delay, commands that changed the target. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 18 | 3651.7 | 3774.2 | 4111.8 | 4111.8 | 4111.8 |
| run2 | 18 | 3558.7 | 3773.0 | 3875.7 | 3875.7 | 3875.7 |
| run3 | 18 | 3637.9 | 3759.2 | 3967.7 | 3967.7 | 3967.7 |
| run4 | 18 | 480.9 | 735.3 | 1134.2 | 1134.2 | 1134.2 |
| run5 | 18 | 4613.9 | 4770.9 | 4908.8 | 4908.8 | 4908.8 |
| all 5 valid runs | 90 | 480.9 | 3773.0 | 4908.8 | 4908.8 | 4908.8 |

In each run 99 of 100 delays lie no more than about 1.0 ms above the run's median; between
runs the median differs (3.8 ms in runs 1 to 3, 0.8 ms in run 4, 4.8 ms in run 5). That is
what a fixed offset between the classifier's 50 ms hops and hand-sim's 10 ms grid, set at
start, would give; the cause was not examined. The row over all runs mixes those offsets.

**5a Tick lateness: spacing minus the tick period. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11995 | -6478 | -1 | 250 | 754 | 6474 |
| run2 | 11998 | -2411 | -2 | 199 | 595 | 2381 |
| run3 | 11989 | -1160 | -1 | 211 | 569 | 1162 |
| run4 | 11997 | -1191 | -1 | 213 | 766 | 1185 |
| run5 | 11998 | -458 | -1 | 183 | 299 | 407 |
| all 5 valid runs | 59977 | -6478 | -1 | 203 | 674 | 6474 |

**5b Tick lateness: stamp minus a grid from the run's first tick. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11995 | -20 | 44 | 317 | 840 | 6515 |
| run2 | 11998 | -124 | -48 | 149 | 654 | 2467 |
| run3 | 11989 | -22 | 40 | 238 | 602 | 1158 |
| run4 | 11997 | -60 | 9 | 218 | 779 | 1176 |
| run5 | 11998 | -32 | 33 | 211 | 334 | 455 |
| all 5 valid runs | 59977 | -124 | 21 | 224 | 677 | 6515 |

**Per run. QEMU guest times on a laptop; largest force age and largest tick spacing in microseconds**

| run | supervisor runs | inputs | force samples | ticks | commands | windows dropped | timer overruns | commands with no application seen | largest force age | largest tick spacing |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 1 | 26318 | 11996 | 11996 | 2325 | 23 | 0 | 0 | 1163 | 16474 |
| run2 | 1 | 26325 | 11999 | 11999 | 2326 | 23 | 0 | 0 | 738 | 12381 |
| run3 | 1 | 26305 | 11990 | 11990 | 2324 | 23 | 0 | 0 | 1538 | 11162 |
| run4 | 1 | 26323 | 11998 | 11998 | 2326 | 23 | 0 | 0 | 504 | 11185 |
| run5 | 1 | 26325 | 11999 | 11999 | 2326 | 23 | 0 | 0 | 199 | 10407 |

**6 Clock, from clock_probe with no pipeline up. QEMU guest times on a laptop**

| item | value |
|---|---:|
| priority | 20 |
| cpu | 0 |
| getres_ns | 1000000 |
| clock_period_ns | 1000000 |
| cycles_per_sec | 1896447580 |
| calls | 1000000 |
| nonzero_steps | 985279 |
| step_smallest_ns | 1 |
| step_median_ns | 10 |
| step_largest_ns | 35356 |
| call_cost_ns | 11.0 |
| sleeps | 1000 |
| sleep_period_ns | 10000000 |

**6 Lateness of absolute 10 ms sleeps (clock_probe). QEMU guest times on a laptop, nanoseconds**

| count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|
| 1000 | 156003 | 243574 | 840830 | 1134290 | 1404379 |

`clock_getres` and the kernel's clock period both say 1 ms, while back-to-back readings of the
clock differ by 1 ns at the least and 10 ns in the median, and one reading costs about 11 ns.
So a stamp is far finer than 1 ms; a sleep to an absolute time returned 0.2 to 1.4 ms late.
On two earlier boots of the same day the same 1000 sleeps were 0.5 to 1.3 ms and 0.2 to
1.1 ms late.

### Limits

- Five runs of 120 s, about 12000 samples and ticks each, on one day and one boot of the guest.
- Host memory: every run had 801 to 803 MB of host swap in use, above the standing 500 MB
  limit and inside the 1000 MB limit given for this day; available memory was 2.9 to 3.0 GB.
  What that much swap in use does to the figures was not examined.
- 2 virtual CPUs under nested KVM on a shared laptop. No hardware claim and no worst-case
  claim: the largest value of a column is the largest seen in 5 runs of 120 s, nothing more.
- Baseline only: no load, no starvation, no flood, no fault. The same quantities under the
  starvation load are in "Under the starvation load: all quantities" below.
- Resolution of the stamps: see the clock table. The timer behind the tick and behind
  hand-sim's sleep is as late as the sleep figures show.
- A freeze of the guest (on Dec 9 one of 214 ms was seen on both CPUs, and pauses of up to
  439 ms on CPU 0 alone) shows in these figures only if the guest's clock runs on through
  it. That was not examined.
- The supervisor's stamp is taken when it handles an input, not when the message or pulse
  arrived. Time an input waited before the supervisor ran is inside force age (the sample
  carries its own timestamp) and outside the command stamps.
- Force age is elapsed sample age on the guest's monotonic clock. It is no execution-time
  guarantee and says nothing about a supervisor that is not scheduled.
- The delay of quantity 4 ends at a reply hand-sim accepted; a reply is not proof that the
  targets were applied.
- The ssh session that carries the launcher's status lines, and the guest's network stack
  for the telemetry, run during a run, as in `make run`. The run is stopped with one `kill`
  from a second ssh session, after the measured time.

## Under the starvation load: force age only (2026-12-10)

Force age (quantity 1 of the baseline: the `ageUs` the wrapper computes for every force input)
while `cpu-load` spins for 2000 ms on CPU 1, the classifier's CPU. The supervisor and hand-sim
are on CPU 0. The experiment, its three arms and its limits are in `docs/scheduling.md`,
"Starvation experiment"; the runs are those of `make starve-emg` of that day (20 valid runs per
arm, swap limit 1000 MB, 801 MB of host swap in use at every reading). Only the force inputs
the supervisor stamped between the load's own start and end stamps are counted. Every figure
is a QEMU guest time on a laptop; none is a hardware figure or a worst case, and no limit is
chosen here.

| Arm | Load | Runs | Force samples during the loads | Largest force age, microseconds |
|---|---|---:|---:|---:|
| A, pipeline as it is | FIFO 15, CPU 1 | 20 | 4000 | 329 |
| B, with a reader at FIFO 9 on CPU 0 | FIFO 15, CPU 1 | 20 | 4000 | 842 |
| C, control, with the same reader | FIFO 9, CPU 1 | 20 | 4000 | 390 |
| Baseline, unloaded (above) | none | 5 | 59982 | 1538 |

No force sample was missing in any load (200 per load, one per 10 ms), no run Failed, and
`forceMaxAgeMs` (100 ms) was never near. The arms have 4000 samples each against the baseline's
59982, so their largest values are not comparable with the baseline's as distributions; the
full distributions under load are in the next section. In arms B and C the reader and, in all arms, the
5 ms watcher at FIFO 35 run on CPU 0 beside the supervisor and hand-sim.

## Under the starvation load: all quantities (2026-12-10)

**Status: full series. 5 valid runs of the 5 wanted in 5 attempts, none VOID, none REFUSED, 50
loads, all accepted; no run Failed. Swap limit of the void rule 1000 MB for this day instead
of the standing 500 MB.**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`. None is a hardware figure, none is a worst case, and no limit is chosen
here: `forceMaxAgeMs` and every other parameter are as they were.

### How it was measured

`make measure-load` (`qnx/measure.sh load`, report by `tests/measure_report.py`): the baseline's
series with its tools, void rule and refusals (fresh guest, `clock_probe`, five valid runs of
120 s in at most eight attempts, every file of a run in `/dev/shmem`, copy after the stop), and
in addition:

- `faultctl` and `cpu-load` are copied to the guest directory before the series.
- In every run a second ssh session starts one shell loop in the guest 12 s after the
  launcher's: 10 times `./faultctl flood 1`, with `sleep 10` between, each answer appended to
  `/dev/shmem/load<N>.flood`. For each accepted request the launcher starts `cpu-load`
  (`load/main.cpp`): 2000 ms by its own clock, FIFO 15, CPU 1, the classifier's CPU, as in
  `docs/scheduling.md`. The load is unchanged.
- The load windows are the load's own `start … startNs` and `end … endNs` lines (in the
  launcher's `-l` file), on the same clock as every stamp. The host's clock and the loop's
  sleeps are not used for them.
- A run is REFUSED also when an answer is not `accepted`, a start line has no end line, or the
  run has not 10 load windows. There was none.

Every sample of quantities 1, 2a, 2b, 3c, 4a, 4b, 5a and 5b is in exactly one of three classes,
by the stamp that ends its interval:

- **in a load**: from a load's `startNs` to its `endNs`, both included;
- **after a load**: the 1000 ms after an `endNs`, the classifier's way back;
- **between loads**: every other time of the run, the 12 s before the first load included.

The ending stamp is: for 1 and 2b the supervisor's stamp of the force input; for 2a the later
sample's own timestamp; for 3c the supervisor's stamp of the window's command; for 4a and 4b
hand-sim's reply stamp; for 5a the later tick; for 5b the tick. Command gaps: 3a and 3b hold
only gaps that touch no load; a gap with a load between its two commands is **3d, command gap
across a load**, and is in no other row. No sample was removed.

The replay joins two recordings every 5 s; the loads fall on the joins as they come. Nothing
was aligned and nothing removed.

### Environment of the day

| Item | Value |
|---|---|
| Date, revision | 2026-12-10, series started 11:42 UTC; code at `485eb07` plus this task's changes (tools and documents only) |
| Host | the laptop of the first table; Linux 5.15.167.4-microsoft-standard-WSL2; no other session was working in the repository; no restart that day |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18), KVM nested under WSL2, 2 virtual CPUs, 1 GB |
| Guest | QNX 8.0.0 x86_64, started fresh before the series (a boot other than the baseline's) |
| Pipeline | priorities and CPUs of `docs/scheduling.md`; status lines and telemetry on |
| Run length, loads | 120 s from the launcher's start; 10 loads of 2000 ms a run, started 10.007 to 10.009 s apart, the first 11.96 to 12.18 s after the supervisor's start, the last ended 104.0 to 104.3 s after it |
| Void rule | swap used above 1000 MB (this day's limit; standing limit 500 MB) or less than 1500 MB available, at either reading |

Host memory per run, the `Mem:` and `Swap:` lines of `free -m` as they were (MB; Mem: total
used free shared buff/cache available; Swap: total used free):

```
run1  started 2026-12-10T11:42:50Z  VALID, 10 loads accepted
  before Mem: 7614        4581        1041          13        2295        3032
  before Swap:2048         879        1168
  after Mem:  7614        4660         958          13        2300        2953
  after Swap: 2048         879        1168
run2  started 2026-12-10T11:44:52Z  VALID, 10 loads accepted
  before Mem: 7614        4656         959          13        2303        2957
  before Swap:2048         879        1168
  after Mem:  7614        4668         943          13        2307        2945
  after Swap: 2048         879        1168
run3  started 2026-12-10T11:46:53Z  VALID, 10 loads accepted
  before Mem: 7614        4657         951          13        2310        2956
  before Swap:2048         879        1168
  after Mem:  7614        4630         973          13        2314        2983
  after Swap: 2048         879        1168
run4  started 2026-12-10T11:48:54Z  VALID, 10 loads accepted
  before Mem: 7614        4624         976          13        2318        2989
  before Swap:2048         879        1168
  after Mem:  7614        4631         964          13        2323        2982
  after Swap: 2048         879        1168
run5  started 2026-12-10T11:50:55Z  VALID, 10 loads accepted
  before Mem: 7614        4621         971          13        2326        2992
  before Swap:2048         879        1168
  after Mem:  7614        4629         958          13        2331        2984
  after Swap: 2048         879        1168
```

`clock_probe` on this boot, no pipeline up: 1000 absolute 10 ms sleeps returned 0.99 to 2.26 ms
late (median 1.10 ms; the baseline's boot: 0.16 to 1.40 ms, median 0.24 ms); back-to-back clock
readings 1 ns apart at the least, 10 ns in the median, 81 microseconds at the most.

### Figures

In each table the last row repeats the baseline's row over its five runs from the section
above. It is from another boot of the guest earlier that day, with 59982 samples against the
classes' 5000 to 45372. It is beside the "between loads" rows for reading, not as their control.

**1 Force age (the wrapper's ageUs of every force input), under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 2000 | 1 | 2 | 16 | 248 | 373 |
| in a load | run2 | 2000 | 1 | 2 | 14 | 91 | 288 |
| in a load | run3 | 2000 | 1 | 2 | 10 | 163 | 214 |
| in a load | run4 | 2000 | 1 | 2 | 8 | 37 | 335 |
| in a load | run5 | 2000 | 1 | 2 | 29 | 163 | 425 |
| in a load | all 5 valid runs | 10000 | 1 | 2 | 14 | 176 | 425 |
| after a load | run1 | 1000 | 1 | 3 | 17 | 343 | 398 |
| after a load | run2 | 1000 | 1 | 3 | 23 | 240 | 613 |
| after a load | run3 | 1000 | 1 | 3 | 20 | 362 | 369 |
| after a load | run4 | 1000 | 1 | 2 | 20 | 111 | 146 |
| after a load | run5 | 1000 | 1 | 2 | 17 | 178 | 209 |
| after a load | all 5 valid runs | 5000 | 1 | 3 | 20 | 338 | 613 |
| between loads | run1 | 9085 | 1 | 3 | 26 | 189 | 456 |
| between loads | run2 | 9073 | 1 | 3 | 14 | 168 | 831 |
| between loads | run3 | 9082 | 1 | 3 | 31 | 201 | 490 |
| between loads | run4 | 9073 | 1 | 2 | 13 | 224 | 790 |
| between loads | run5 | 9059 | 1 | 2 | 21 | 129 | 343 |
| between loads | all 5 valid runs | 45372 | 1 | 3 | 23 | 189 | 831 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 59982 | 1 | 3 | 20 | 226 | 1538 |

**2a Force cadence at the source (hand-sim's timestamps), under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 2000 | 8341.2 | 9999.1 | 10265.7 | 11357.4 | 11702.1 |
| in a load | run2 | 2000 | 8177.1 | 9999.3 | 10149.8 | 10897.9 | 11812.0 |
| in a load | run3 | 2000 | 8472.9 | 9999.8 | 10131.6 | 11393.8 | 11511.5 |
| in a load | run4 | 2000 | 8875.6 | 9999.8 | 10097.1 | 11077.9 | 11164.9 |
| in a load | run5 | 2000 | 7590.5 | 9999.6 | 10230.3 | 11655.0 | 12409.0 |
| in a load | all 5 valid runs | 10000 | 7590.5 | 9999.5 | 10198.4 | 11442.7 | 12409.0 |
| after a load | run1 | 1000 | 8878.3 | 9997.4 | 10237.3 | 10833.7 | 11202.8 |
| after a load | run2 | 1000 | 7864.9 | 9998.1 | 10352.0 | 11750.9 | 12661.4 |
| after a load | run3 | 1000 | 7971.9 | 9998.2 | 10252.1 | 11720.7 | 11958.2 |
| after a load | run4 | 1000 | 8897.4 | 9997.4 | 10226.3 | 10961.0 | 11013.4 |
| after a load | run5 | 1000 | 8728.2 | 9999.2 | 10208.3 | 11118.7 | 11260.6 |
| after a load | all 5 valid runs | 5000 | 7864.9 | 9998.0 | 10265.2 | 11621.1 | 12661.4 |
| between loads | run1 | 9085 | 6644.4 | 9998.3 | 10365.0 | 11376.4 | 13318.5 |
| between loads | run2 | 9073 | 7280.7 | 9999.3 | 10263.7 | 11535.5 | 12781.4 |
| between loads | run3 | 9082 | 7325.9 | 9998.0 | 10276.6 | 11457.0 | 13088.1 |
| between loads | run4 | 9073 | 6969.9 | 9999.5 | 10226.3 | 11491.5 | 12992.9 |
| between loads | run5 | 9059 | 8283.9 | 9998.9 | 10235.2 | 11198.8 | 11739.7 |
| between loads | all 5 valid runs | 45372 | 6644.4 | 9998.8 | 10277.9 | 11453.2 | 13318.5 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 59982 | 6068.0 | 9999.2 | 10264.4 | 11803.6 | 13610.1 |

**2b Force cadence at the supervisor (its stamps), under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 2000 | 8178 | 9999 | 10267 | 11502 | 11866 |
| in a load | run2 | 2000 | 8109 | 9999 | 10158 | 11114 | 11881 |
| in a load | run3 | 2000 | 8308 | 10000 | 10134 | 11610 | 11676 |
| in a load | run4 | 2000 | 8825 | 10000 | 10097 | 11183 | 11199 |
| in a load | run5 | 2000 | 7555 | 9999 | 10247 | 11898 | 12444 |
| in a load | all 5 valid runs | 10000 | 7555 | 10000 | 10199 | 11504 | 12444 |
| after a load | run1 | 1000 | 8536 | 9997 | 10239 | 11231 | 11547 |
| after a load | run2 | 1000 | 7506 | 9998 | 10367 | 12367 | 12661 |
| after a load | run3 | 1000 | 7608 | 9998 | 10254 | 12060 | 12321 |
| after a load | run4 | 1000 | 8857 | 9998 | 10243 | 11002 | 11052 |
| after a load | run5 | 1000 | 8508 | 9999 | 10224 | 11135 | 11479 |
| after a load | all 5 valid runs | 5000 | 7506 | 9998 | 10272 | 11908 | 12661 |
| between loads | run1 | 9084 | 6481 | 9998 | 10366 | 11557 | 13448 |
| between loads | run2 | 9072 | 7281 | 9999 | 10265 | 11674 | 12782 |
| between loads | run3 | 9081 | 7312 | 9998 | 10283 | 11586 | 12992 |
| between loads | run4 | 9072 | 6771 | 9999 | 10238 | 11707 | 13159 |
| between loads | run5 | 9058 | 8145 | 9999 | 10237 | 11236 | 11880 |
| between loads | all 5 valid runs | 45367 | 6481 | 9999 | 10283 | 11609 | 13448 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 59977 | 4703 | 9999 | 10271 | 11983 | 13875 |

**3a Command gap, windows of consecutive hops, under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| gaps that touch no load | run1 | 1865 | 46426 | 50002 | 50454 | 53414 | 53712 |
| gaps that touch no load | run2 | 1861 | 47199 | 49999 | 50393 | 52024 | 52820 |
| gaps that touch no load | run3 | 1863 | 47106 | 50001 | 50451 | 52468 | 52881 |
| gaps that touch no load | run4 | 1862 | 47110 | 50002 | 50401 | 52549 | 52886 |
| gaps that touch no load | run5 | 1860 | 46609 | 50002 | 50506 | 52979 | 54057 |
| gaps that touch no load | all 5 valid runs | 9311 | 46426 | 50001 | 50435 | 52549 | 54057 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 11507 | 46670 | 50000 | 50500 | 52595 | 53245 |

**3b Command gap across a dropped window (join, wrap, overrun), under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| gaps that touch no load | run1 | 34 | 199469 | 200072 | 243779 | 243779 | 243779 |
| gaps that touch no load | run2 | 34 | 199770 | 200109 | 249939 | 249939 | 249939 |
| gaps that touch no load | run3 | 34 | 199750 | 200101 | 248097 | 248097 | 248097 |
| gaps that touch no load | run4 | 34 | 197627 | 200109 | 250563 | 250563 | 250563 |
| gaps that touch no load | run5 | 34 | 199749 | 200047 | 244227 | 244227 | 244227 |
| gaps that touch no load | all 5 valid runs | 170 | 197627 | 200101 | 249939 | 250563 | 250563 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 115 | 199651 | 199996 | 200273 | 200341 | 200341 |

**3d Command gap across a load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| across a load | run1 | 10 | 2006116 | 2024813 | 2047558 | 2047558 | 2047558 |
| across a load | run2 | 10 | 2005265 | 2022140 | 2050065 | 2050065 | 2050065 |
| across a load | run3 | 10 | 2002293 | 2026169 | 2052093 | 2052093 | 2052093 |
| across a load | run4 | 10 | 2002189 | 2017056 | 2049460 | 2049460 | 2049460 |
| across a load | run5 | 10 | 2005772 | 2021907 | 2047077 | 2047077 | 2047077 |
| across a load | all 5 valid runs | 50 | 2002189 | 2024813 | 2052093 | 2052093 | 2052093 |

**3c Window age at the send (classifier's ageUs), under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 0 | - | - | - | - | - |
| in a load | run2 | 0 | - | - | - | - | - |
| in a load | run3 | 0 | - | - | - | - | - |
| in a load | run4 | 0 | - | - | - | - | - |
| in a load | run5 | 0 | - | - | - | - | - |
| in a load | all 5 valid runs | 0 | - | - | - | - | - |
| after a load | run1 | 155 | 41 | 66 | 1989915 | 1997999 | 1997999 |
| after a load | run2 | 144 | 39 | 70 | 1989243 | 1999224 | 1999224 |
| after a load | run3 | 150 | 40 | 76 | 1995461 | 2002206 | 2002206 |
| after a load | run4 | 169 | 40 | 72 | 1992441 | 1999825 | 1999825 |
| after a load | run5 | 170 | 39 | 65 | 1989418 | 1997377 | 1997377 |
| after a load | all 5 valid runs | 788 | 39 | 70 | 1992441 | 2002206 | 2002206 |
| between loads | run1 | 1755 | 40 | 70 | 136 | 664 | 973 |
| between loads | run2 | 1762 | 39 | 71 | 150 | 516 | 764 |
| between loads | run3 | 1758 | 38 | 70 | 201 | 579 | 766 |
| between loads | run4 | 1738 | 37 | 66 | 155 | 749 | 790 |
| between loads | run5 | 1735 | 39 | 71 | 163 | 623 | 716 |
| between loads | all 5 valid runs | 8748 | 37 | 70 | 160 | 674 | 973 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 11627 | 37 | 71 | 192 | 656 | 1173 |

**4a Command-to-application delay, every command, under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 1 | 5707.5 | 5707.5 | 5707.5 | 5707.5 | 5707.5 |
| in a load | run2 | 0 | - | - | - | - | - |
| in a load | run3 | 1 | 4321.6 | 4321.6 | 4321.6 | 4321.6 | 4321.6 |
| in a load | run4 | 1 | 5713.3 | 5713.3 | 5713.3 | 5713.3 | 5713.3 |
| in a load | run5 | 0 | - | - | - | - | - |
| in a load | all 5 valid runs | 3 | 4321.6 | 5707.5 | 5713.3 | 5713.3 | 5713.3 |
| after a load | run1 | 155 | 802.6 | 5794.3 | 9260.4 | 9688.7 | 9688.7 |
| after a load | run2 | 144 | 723.0 | 3798.7 | 8743.0 | 9573.1 | 9573.1 |
| after a load | run3 | 150 | 1823.9 | 4764.6 | 9550.4 | 9938.4 | 9938.4 |
| after a load | run4 | 168 | 58.4 | 5776.7 | 8373.7 | 9870.8 | 9870.8 |
| after a load | run5 | 170 | 128.2 | 4815.4 | 9111.9 | 9429.4 | 9429.4 |
| after a load | all 5 valid runs | 787 | 58.4 | 4886.4 | 9111.9 | 9938.4 | 9938.4 |
| between loads | run1 | 1754 | 2006.2 | 5785.2 | 6135.5 | 8400.8 | 9381.3 |
| between loads | run2 | 1762 | 894.8 | 3774.3 | 4094.8 | 5743.7 | 5762.1 |
| between loads | run3 | 1757 | 1857.8 | 4787.0 | 5109.0 | 6477.0 | 7982.4 |
| between loads | run4 | 1738 | 2761.8 | 5787.1 | 6088.7 | 8521.3 | 8893.4 |
| between loads | run5 | 1735 | 815.3 | 4771.9 | 5068.1 | 7129.5 | 7732.3 |
| between loads | all 5 valid runs | 8746 | 815.3 | 4861.8 | 6029.6 | 7696.8 | 9381.3 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 11627 | 42.8 | 3797.7 | 4946.6 | 5318.0 | 6349.9 |

**4b Command-to-application delay, commands that changed the target, under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 0 | - | - | - | - | - |
| in a load | run2 | 0 | - | - | - | - | - |
| in a load | run3 | 0 | - | - | - | - | - |
| in a load | run4 | 0 | - | - | - | - | - |
| in a load | run5 | 0 | - | - | - | - | - |
| in a load | all 5 valid runs | 0 | - | - | - | - | - |
| after a load | run1 | 0 | - | - | - | - | - |
| after a load | run2 | 0 | - | - | - | - | - |
| after a load | run3 | 0 | - | - | - | - | - |
| after a load | run4 | 0 | - | - | - | - | - |
| after a load | run5 | 0 | - | - | - | - | - |
| after a load | all 5 valid runs | 0 | - | - | - | - | - |
| between loads | run1 | 18 | 2752.7 | 5730.5 | 5923.3 | 5923.3 | 5923.3 |
| between loads | run2 | 18 | 3512.1 | 3787.7 | 3986.7 | 3986.7 | 3986.7 |
| between loads | run3 | 18 | 4630.6 | 4777.1 | 5063.8 | 5063.8 | 5063.8 |
| between loads | run4 | 18 | 5508.2 | 5802.3 | 5926.4 | 5926.4 | 5926.4 |
| between loads | run5 | 18 | 4448.2 | 4805.2 | 4945.2 | 4945.2 | 4945.2 |
| between loads | all 5 valid runs | 90 | 2752.7 | 4847.6 | 5926.4 | 5926.4 | 5926.4 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 90 | 480.9 | 3773.0 | 4908.8 | 4908.8 | 4908.8 |

**5a Tick lateness: spacing minus the tick period, under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 2000 | -717 | 0 | 79 | 275 | 747 |
| in a load | run2 | 2000 | -734 | -2 | 157 | 644 | 718 |
| in a load | run3 | 2000 | -1064 | -1 | 139 | 636 | 973 |
| in a load | run4 | 2000 | -746 | 0 | 150 | 653 | 729 |
| in a load | run5 | 2000 | -816 | 0 | 150 | 807 | 838 |
| in a load | all 5 valid runs | 10000 | -1064 | -1 | 144 | 653 | 973 |
| after a load | run1 | 1000 | -1466 | -3 | 186 | 689 | 1501 |
| after a load | run2 | 1000 | -858 | 0 | 221 | 685 | 826 |
| after a load | run3 | 1000 | -654 | -2 | 192 | 504 | 632 |
| after a load | run4 | 1000 | -1008 | 1 | 201 | 731 | 1072 |
| after a load | run5 | 1000 | -1141 | -3 | 228 | 340 | 1008 |
| after a load | all 5 valid runs | 5000 | -1466 | -1 | 215 | 694 | 1501 |
| between loads | run1 | 9084 | -1222 | -1 | 184 | 652 | 1227 |
| between loads | run2 | 9071 | -1165 | -2 | 195 | 584 | 1168 |
| between loads | run3 | 9080 | -2892 | -1 | 195 | 760 | 2808 |
| between loads | run4 | 9072 | -1439 | -2 | 202 | 608 | 1462 |
| between loads | run5 | 9057 | -1045 | -1 | 283 | 748 | 1014 |
| between loads | all 5 valid runs | 45364 | -2892 | -1 | 207 | 696 | 2808 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 59977 | -6478 | -1 | 203 | 674 | 6474 |

**5b Tick lateness: stamp minus a grid from the run's first tick, under the starvation load. QEMU guest times on a laptop, microseconds**

| class | run | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| in a load | run1 | 2000 | -55 | -16 | 129 | 271 | 730 |
| in a load | run2 | 2000 | -72 | -14 | 169 | 684 | 709 |
| in a load | run3 | 2000 | -98 | -42 | 114 | 582 | 1032 |
| in a load | run4 | 2000 | -57 | 0 | 152 | 657 | 756 |
| in a load | run5 | 2000 | -143 | -93 | 89 | 680 | 737 |
| in a load | all 5 valid runs | 10000 | -143 | -20 | 137 | 680 | 1032 |
| after a load | run1 | 1000 | -49 | 13 | 191 | 662 | 1498 |
| after a load | run2 | 1000 | -60 | 20 | 255 | 847 | 848 |
| after a load | run3 | 1000 | -85 | -4 | 186 | 506 | 597 |
| after a load | run4 | 1000 | -47 | 34 | 234 | 765 | 1051 |
| after a load | run5 | 1000 | -137 | -51 | 145 | 301 | 1060 |
| after a load | all 5 valid runs | 5000 | -137 | 7 | 218 | 765 | 1498 |
| between loads | run1 | 9084 | -62 | 21 | 210 | 675 | 1221 |
| between loads | run2 | 9071 | -75 | 18 | 217 | 585 | 1192 |
| between loads | run3 | 9080 | -102 | -7 | 208 | 770 | 2868 |
| between loads | run4 | 9072 | -55 | 37 | 245 | 656 | 1451 |
| between loads | run5 | 9057 | -146 | -52 | 284 | 729 | 1056 |
| between loads | all 5 valid runs | 45364 | -146 | 6 | 227 | 682 | 2868 |
| baseline, unloaded (another boot, section above) | all 5 valid runs | 59977 | -124 | 21 | 224 | 677 | 6515 |

**Per run under the load. QEMU guest times on a laptop; force age and tick spacing in microseconds**

| run | supervisor runs | force samples | ticks | commands | windows dropped | timer overruns | loads | commands stamped in the loads | force samples in the loads | ticks in the loads | largest force age: in a load | after a load | between loads | largest tick spacing: in a load | after a load | between loads |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 1 | 12085 | 12085 | 1910 | 34 | 0 | 10 | 0 | 2000 | 2000 | 373 | 398 | 456 | 10747 | 11501 | 11227 |
| run2 | 1 | 12073 | 12072 | 1906 | 34 | 0 | 10 | 0 | 2000 | 2000 | 288 | 613 | 831 | 10718 | 10826 | 11168 |
| run3 | 1 | 12082 | 12081 | 1908 | 34 | 0 | 10 | 0 | 2000 | 2000 | 214 | 369 | 490 | 10973 | 10632 | 12808 |
| run4 | 1 | 12073 | 12073 | 1907 | 34 | 0 | 10 | 0 | 2000 | 2000 | 335 | 146 | 790 | 10729 | 11072 | 11462 |
| run5 | 1 | 12059 | 12058 | 1905 | 34 | 0 | 10 | 0 | 2000 | 2000 | 425 | 209 | 343 | 10838 | 11008 | 11014 |

**Per run: the 10 loads and the commands around them. QEMU guest times on a laptop**

| run | load length, ms | force samples in one load | ticks in one load | last command before a load, ms before its start: nearest to farthest | first command after a load, microseconds after its end: smallest to largest |
|---|---:|---:|---:|---:|---:|
| run1 | 2000.0 | 200 | 200 | 5.3 to 47.0 | 553 to 824 |
| run2 | 2000.0 | 200 | 200 | 4.6 to 46.8 | 614 to 3283 |
| run3 | 2000.0 | 200 | 200 | 1.6 to 51.5 | 634 to 932 |
| run4 | 2000.0 | 200 | 200 | 1.4 to 48.7 | 686 to 945 |
| run5 | 2000.0 | 200 | 200 | 5.1 to 46.3 | 591 to 829 |

### What the figures say, as facts

- In the 50 loads the supervisor handled 200 force samples and 200 ticks per load, 10000 of
  each in all, none missing. Largest force age in a load 425 microseconds, in the 1000 ms
  after a load 613, between loads 831 (baseline row: 1538). Largest tick spacing in a load
  10.97 ms, after a load 11.50 ms, between loads 12.81 ms (baseline: 16.47 ms). The supervisor
  and hand-sim are on CPU 0, the load on CPU 1.
- No command was stamped inside any load. The last command before a load came 1.4 to 51.5 ms
  before the load's start, the first after it 0.55 to 0.95 ms after the load's end, once
  3.28 ms. So the 50 gaps across a load are 2002 to 2052 ms: the load's 2000 ms plus what
  was left of a 50 ms hop.
- The first window sent after each load had waited through it: its age at the send (3c) is
  1.99 to 2.00 s, which is 50 of the 788 "after a load" samples; the largest of the other 738
  is 513 microseconds. The classifier sends such a window; whether it should is not this
  section's question.
- Each run has 34 dropped windows, 24 at joins or the wrap and 10 marked `overrun`, one for
  each load (the baseline: 23 per run, no `overrun`). The command gaps across those are in
  3b: its values above 201 ms (up to 250.6 ms) are of this kind. Which gap belongs to which
  drop was not listed.
- Command-to-application delay (4a) in the 1000 ms after a load: up to 9.94 ms, 99th
  percentile 9.11 ms, against 6.03 ms between loads in the same runs (99th) and 4.95 ms in the
  baseline. The medians differ from run to run as in the baseline (3.8 to 5.8 ms). Three
  commands sent just before a load were held by hand-sim inside it. No command that changed
  the target was applied in or within 1000 ms after a load (4b: 0 samples in both classes).
- Mode changes, read from the supervisor's lines in the launcher's log (not from the report
  tool): in each of the 50 loads there was exactly one, out of ACTIVE, 30 to 82 ms after the
  load's start (25 to HOLD_SAFE, 25 to RELAX_SAFE); ACTIVE came back 403 to 453 ms after the
  load's end, in every case with the same classifier. One supervisor run per series run, no
  restart, no run Failed.

### Limits

- One load shape only: 2000 ms at FIFO 15 on CPU 1. No load on CPU 0, no longer load, no two
  loads at once, no event-request flood.
- 50 loads in all, 10 a run, on one day and one boot of the guest. "In a load" has 10000 force
  samples and ticks, "after a load" 5000, 3d has 50 gaps: the largest value of a row is the
  largest seen in that many, nothing more. No worst-case claim and no hardware claim.
- The loads meet the replay's joins as they fall; they were not aligned with them, and no load
  or join was left out.
- During a run the shell loop, its `sleep` and, ten times, `faultctl` run in the guest beside
  the pipeline, at the shell's priority and not pinned to a CPU, started over a second ssh
  session. The baseline's runs had none of that.
- "Between loads" is not the baseline: it is the same run, with a load every 10 s and the
  classifier back in ACTIVE for most but not all of it. The baseline rows beside it are from
  another boot of the guest, about an hour earlier, on which absolute sleeps were about
  0.9 ms less late (see `clock_probe` above). Differences between a "between loads" row and
  its baseline row may come from the boot as well as from the loads.
- Host memory: every run had 879 MB of host swap in use, above the standing 500 MB limit and
  inside the 1000 MB limit given for this day; available memory was 2.9 to 3.0 GB. What that
  much swap in use does to the figures was not examined.
- The class of a sample is that of the one stamp named above. A force sample taken just
  before a load's start and handled just after it counts as "in a load".
- The limits of the baseline section hold here too: the supervisor's stamp is taken when it
  handles an input; force age is elapsed sample age and no execution-time guarantee; a reply
  is not proof of application; a freeze of the whole guest shows only if the guest's clock
  runs on through it; the timer and clock resolution of the clock table.
- No limit is chosen from this section (T5ie, T5if).

## Arrival on the host: telemetry and status lines (2026-12-10)

**Status: both series full. Baseline: 5 valid runs of 5 attempts; under the starvation load:
5 valid runs of 5 attempts, 50 loads, all accepted. None VOID, none REFUSED, no run Failed, no
run NOT CHECKED. Swap limit of the void rule 1000 MB for this day instead of the standing
500 MB.**

Every figure in this section is an arrival time on the host, by the host's monotonic clock, of
a line sent by a QEMU guest on a laptop. None is a hardware figure, none is a worst case, and
none is what a page showed: no bridge and no browser ran. No limit is chosen here and none is
proposed: the page's `STALE_AFTER_MS`, the bridge's `RESTART_STATUS_MAX_AGE_MS` and
`LATE_AFTER_MS` and their PROVISIONAL marks are as they were.

### How it was measured

`make measure` and `make measure-load`, once each, as in the two sections above, with two
stamps added in the host readers that these series already had:

- **Telemetry lines** come from hand-sim's sender thread (period 20 ms, FIFO 5, CPU 0) over a
  TCP connection through QEMU's user-mode network to `tests/telemetry_listen.py`. With its
  third argument the listener writes, per complete line, the host's `time.monotonic_ns()`
  read once after the `recv()` that completed the line, the connection's number and the
  line's `seq` (`run<N>/telemetry.stamps`).
- **Launcher lines** (`@status` at least every 250 ms and on a change, `@events`) come from
  `launcher -s` through sshd and the ssh session. The session's output now passes
  `tests/stamp_lines.py` on its way to `status-lines.txt`, which stays byte for byte what ssh
  wrote. Per complete line: the host's `time.monotonic_ns()` read once after the `read()`
  that brought its end, its length and its kind by prefix (`run<N>/status.stamps`).
- Right before the launcher is told to end, the script writes the same clock into the run's
  record (`stop_host_ns`). Lines that arrived later, and gaps that end later, are in no
  figure (6 or 7 telemetry lines and at most 1 launcher line a run).

`tests/host_gaps.py` pairs stamp and line by position and refuses a run whose counts, `seq`,
lengths or kinds do not match or whose stamps fall (`host-gaps NOT CHECKED run <N>`); there
was none. Only runs that `tests/measure_report.py` calls VALID are read. No value was removed.
The reports are `build/measure/baseline/host-gaps.md` and `build/measure/load/host-gaps.md`
(not committed, written anew by every series); the tables here were copied by hand.

### Environment of the day

| Item | Value |
|---|---|
| Date, revision | 2026-12-10; baseline series started 12:27 UTC, load series 12:37 UTC; code at `f4c1f5a` plus this task's changes (host tools, the series script, documents) |
| Host | the laptop of the first table; Linux 5.15.167.4-microsoft-standard-WSL2; no other session was working in the repository; no restart that day |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18), KVM nested under WSL2, 2 virtual CPUs, 1 GB |
| Guest | QNX 8.0.0 x86_64, started fresh before each series (two boots) |
| Pipeline, load | as in the two sections above; the load unchanged (2000 ms, FIFO 15, CPU 1), 10 a run |
| Host readers | Python 3 processes at the host's default scheduling, one for telemetry, one for the launcher's lines |
| Void rule | swap used above 1000 MB (this day's limit; standing limit 500 MB) or less than 1500 MB available, at either reading |

Host memory per run, the `Mem:` and `Swap:` lines of `free -m` as they were (MB; Mem: total
used free shared buff/cache available; Swap: total used free):

```
baseline
run1  started 2026-12-10T12:27:19Z  VALID
  before Mem:  7614        4504         621          13        2793        3109
  before Swap: 2048         876        1171
  after Mem:   7614        4552         570          13        2797        3061
  after Swap:  2048         876        1171
run2  started 2026-12-10T12:29:18Z  VALID
  before Mem:  7614        4547         571          13        2800        3066
  before Swap: 2048         876        1171
  after Mem:   7614        4565         549          13        2804        3048
  after Swap:  2048         876        1171
run3  started 2026-12-10T12:31:18Z  VALID
  before Mem:  7614        4557         554          13        2807        3056
  before Swap: 2048         876        1171
  after Mem:   7614        4586         522          13        2811        3027
  after Swap:  2048         876        1172
run4  started 2026-12-10T12:33:17Z  VALID
  before Mem:  7614        4582         522          13        2814        3031
  before Swap: 2048         876        1172
  after Mem:   7614        4584         517          13        2817        3029
  after Swap:  2048         876        1172
run5  started 2026-12-10T12:35:16Z  VALID
  before Mem:  7614        4577         520          13        2821        3036
  before Swap: 2048         876        1172
  after Mem:   7614        4590         503          13        2824        3023
  after Swap:  2048         876        1172
under the load
run1  started 2026-12-10T12:37:46Z  VALID, 10 loads accepted
  before Mem:  7614        4488         588          13        2842        3125
  before Swap: 2048         876        1172
  after Mem:   7614        4519         554          13        2845        3094
  after Swap:  2048         876        1172
run2  started 2026-12-10T12:39:45Z  VALID, 10 loads accepted
  before Mem:  7614        4514         556          13        2848        3099
  before Swap: 2048         876        1172
  after Mem:   7614        4698         369          13        2852        2915
  after Swap:  2048         876        1172
run3  started 2026-12-10T12:41:44Z  VALID, 10 loads accepted
  before Mem:  7614        4695         368          13        2855        2918
  before Swap: 2048         876        1172
  after Mem:   7614        4640         420          13        2859        2973
  after Swap:  2048         875        1172
run4  started 2026-12-10T12:43:44Z  VALID, 10 loads accepted
  before Mem:  7614        4636         420          13        2862        2977
  before Swap: 2048         875        1172
  after Mem:   7614        4646         407          13        2866        2967
  after Swap:  2048         875        1172
run5  started 2026-12-10T12:45:43Z  VALID, 10 loads accepted
  before Mem:  7614        4637         412          13        2869        2976
  before Swap: 2048         875        1172
  after Mem:   7614        4643         398          13        2877        2970
  after Swap:  2048         875        1172
```

`clock_probe` with no pipeline up, 1000 absolute 10 ms sleeps: on the baseline's boot 0.15 to
2.77 ms late (median 0.23 ms), on the load series' boot 0.46 to 1.69 ms late (median 0.56 ms).

### What each quantity is

- **H1, telemetry gap**: arrival of a telemetry line minus the arrival of the line before it
  on the same connection. A gap across a new connection would be listed apart; every run had
  one connection, so there is none.
- **H2, status gap**: the same between consecutive `@status` lines.
- **H3, frame-making gap**: the same between telemetry lines and `@status` lines taken
  together in the order of their arrival, from the first telemetry line on. These are the
  two kinds of line after which the bridge owes its clients a frame, so H3 is the nearest
  thing here to the gaps between the frames a page would get. It is not that: see "Limits".
- **H4, events lateness**: per `@events` line with entries, the figure `host/bridge.py`
  computes for it (`Feed._store()`, `late_ms()`): arrival in ms minus `tick * tickMs` of the
  line's oldest entry, minus the smallest such difference among the lines of the last 60 s.
  Computed again in `tests/host_gaps.py`; a host test gives both functions the same numbers.
  Every value is in the tables, not only those the bridge would report.
- **H5, telemetry delay over the run's smallest**: arrival minus the line's `tNs` (the
  guest's `CLOCK_MONOTONIC` stamp of the force sample), minus the run's smallest such
  difference. The smallest difference is used as the run's offset between the two clocks.

Under the load every value is in one of the three classes of the section above, by the guest
time of the line that ends it: a telemetry line's `tNs`; a launcher line's arrival minus the
run's clock offset. The second is good only to H5's spread, which was up to 0.23 s (see the
facts below): a launcher line within that much of a class's edge may be in the neighbouring
class.

Columns: count, median, 99th and 99.9th percentile (nearest rank), largest, and the number of
values above 250, 500 and 1000 ms. Those three are the status period and the two values the
present limits have; they are counted, nothing more.

### Figures

All in milliseconds. "All runs" pools the five valid runs of a series.

**Baseline, all 5 runs**

| quantity | count | median | 99th | 99.9th | largest | above 250 | above 500 | above 1000 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| H1 telemetry gap | 28506 | 21.0 | 21.5 | 23.0 | 147.1 | 0 | 0 | 0 |
| H2 status gap | 2580 | 252.1 | 259.0 | 261.9 | 262.4 | 2127 | 0 | 0 |
| H3 frame-making gap | 31086 | 21.0 | 21.5 | 22.9 | 75.2 | 0 | 0 | 0 |
| H4 events lateness | 455 | 21.3 | 120.9 | 123.6 | 123.6 | 0 | 0 | 0 |
| H5 telemetry delay over the smallest | 28511 | 30.8 | 163.2 | 169.7 | 220.3 | 0 | 0 | 0 |

**Baseline, largest per run**

| run | telemetry lines | `@status` lines | `@events` lines | H1 | H2 | H3 | H4 | H5 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 5705 | 517 | 91 | 24.5 | 258.6 | 24.5 | 22.3 | 23.5 |
| run2 | 5704 | 517 | 91 | 23.7 | 258.8 | 23.7 | 26.3 | 36.7 |
| run3 | 5703 | 517 | 91 | 24.2 | 260.6 | 24.2 | 117.8 | 123.0 |
| run4 | 5699 | 517 | 91 | 24.3 | 262.4 | 24.3 | 123.6 | 172.2 |
| run5 | 5700 | 517 | 91 | 147.1 | 260.0 | 75.2 | 63.1 | 220.3 |

**Under the load, all 5 runs, by class**

| quantity, class | count | median | 99th | 99.9th | largest | above 250 | above 500 | above 1000 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| H1, in a load | 4758 | 21.0 | 22.4 | 26.0 | 27.7 | 0 | 0 | 0 |
| H1, after a load | 2378 | 21.0 | 21.9 | 24.0 | 26.2 | 0 | 0 | 0 |
| H1, between loads | 21353 | 21.0 | 21.9 | 25.0 | 46.1 | 0 | 0 | 0 |
| H2, in a load | 425 | 252.1 | 263.1 | 267.8 | 267.8 | 358 | 0 | 0 |
| H2, after a load | 290 | 196.0 | 258.6 | 261.7 | 261.7 | 88 | 0 | 0 |
| H2, between loads | 1966 | 251.9 | 260.3 | 269.0 | 269.5 | 1455 | 0 | 0 |
| H3, in a load | 5183 | 21.0 | 21.9 | 25.3 | 27.7 | 0 | 0 | 0 |
| H3, after a load | 2668 | 21.0 | 21.8 | 23.1 | 26.2 | 0 | 0 | 0 |
| H3, between loads | 23318 | 21.0 | 21.8 | 24.8 | 46.1 | 0 | 0 | 0 |
| H4, in a load | 50 | 16.2 | 219.8 | 219.8 | 219.8 | 0 | 0 | 0 |
| H4, after a load | 200 | 23.2 | 225.3 | 231.3 | 231.3 | 0 | 0 | 0 |
| H4, between loads | 455 | 21.8 | 222.8 | 230.6 | 230.6 | 0 | 0 | 0 |
| H5, in a load | 4758 | 33.9 | 227.4 | 232.2 | 232.7 | 0 | 0 | 0 |
| H5, after a load | 2378 | 35.0 | 226.9 | 231.8 | 232.1 | 0 | 0 | 0 |
| H5, between loads | 21358 | 37.5 | 227.4 | 232.9 | 233.9 | 0 | 0 | 0 |

**Under the load, largest per run and class (in a load / after a load / between loads)**

| run | telemetry lines | `@status` lines | `@events` lines | H1 | H2 | H3 | H4 | H5 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 5704 | 538 | 141 | 27.7 / 26.2 / 24.9 | 263.1 / 258.0 / 259.2 | 27.7 / 26.2 / 24.9 | 7.1 / 21.1 / 19.1 | 49.7 / 49.4 / 58.7 |
| run2 | 5688 | 537 | 141 | 24.1 / 22.0 / 46.1 | 264.1 / 258.2 / 264.5 | 24.1 / 22.0 / 46.1 | 83.0 / 142.8 / 212.4 | 134.7 / 159.0 / 207.2 |
| run3 | 5699 | 537 | 141 | 25.1 / 24.0 / 25.8 | 267.8 / 261.7 / 269.5 | 23.4 / 22.9 / 25.8 | 219.8 / 231.3 / 230.6 | 232.7 / 232.1 / 233.9 |
| run4 | 5702 | 537 | 141 | 25.1 / 24.2 / 25.1 | 260.3 / 258.6 / 258.8 | 24.5 / 24.2 / 25.1 | 39.0 / 47.3 / 47.7 | 50.9 / 51.3 / 59.8 |
| run5 | 5701 | 537 | 141 | 24.7 / 22.0 / 25.6 | 258.3 / 258.3 / 258.9 | 24.7 / 21.8 / 25.6 | 42.7 / 50.4 / 52.2 | 70.0 / 70.8 / 80.9 |

### What the figures say, as facts

- Every run of both series had one telemetry connection from its first line to the stop.
- No gap of H1, H2 or H3 was above 500 ms in either series, in any class. The only values
  above 250 ms are status gaps, and they are the status period itself: the median status gap
  is 252 ms, the largest 262.4 ms (baseline) and 269.5 ms (under the load).
- Telemetry lines arrived 21.0 ms apart in the median, in every run and class (hand-sim's
  period is 20 ms on a clock of 1 ms resolution). The largest telemetry gap under the load
  was 46.1 ms, between loads; in a load 27.7 ms. The largest of all was in the baseline:
  147.1 ms, once, in run5 5.9 s before the stop; the line that ended it and the next five
  arrived in the same read, a seventh 0.3 ms later (their delays, H5, fall from 220 ms in
  steps of 20 ms). The next largest telemetry gap of the baseline is 24.5 ms.
- H3 follows H1: with a telemetry line every 21 ms the status lines add little. Largest
  75.2 and 71.9 ms (the same moment of baseline run5), otherwise at most 46.1 ms.
- Under the load the launcher wrote more lines: 537 or 538 `@status` lines a run against 517,
  and 141 `@events` lines against 91, since each load brings mode changes. In the 1000 ms
  after a load the median status gap is 196 ms for that reason.
- The CPU load did not show in the arrival gaps: the "in a load" rows of H1, H2 and H3 are
  within a few ms of the "between loads" rows and of the baseline. The load runs on CPU 1;
  hand-sim's sender thread is on CPU 0; the launcher is not pinned.
- H5 and H4 are mostly not delay. A run's largest H5 is 23.5 to 233.9 ms, and it is not a
  matter of single late lines: arrival minus `tNs` moved slowly through each run, up and
  down, while the gaps between arrivals stayed at 21 ms.
  The status lines show the same movement at the same times when their arrival is set against
  the launcher's own `ms` (checked by hand in four runs, at 10 s steps, within 5 ms), although
  they travel by ssh and the telemetry by QEMU's user-mode network. That fits the guest's
  clock and the host's clock running at slightly different and changing rates, or the guest's
  whole output being held back by a slowly changing time; which of the two was not examined.
- So the bridge's lateness figure for an events line (H4) reached 123.6 ms in the baseline and
  231.3 ms under the load with no gap in the arrivals behind it. It was never above 250 ms.
- H4's and H5's largest values differ more between runs (22 to 234 ms) than between classes
  of one run.

### Limits

- No bridge and no browser ran. The bridge's own work, its pacing of at most one frame per
  50 ms and client, the browser's timers and its rendering are not in any figure: a gap at
  the page can be larger than the gap measured here. H3 is the arrival of the lines that
  make a frame due, not the arrival of frames.
- The readers were `tests/telemetry_listen.py` and `tests/stamp_lines.py`, not the bridge's
  two reader threads. Each is one Python process on the host at default scheduling; a stamp
  is taken after the read returns, so the host's own scheduling of that process is in every
  figure.
- Status lines pass the launcher's writer thread, sshd in the guest and ssh on the host;
  telemetry passes QEMU's user-mode network. The guest's share and the path's share of a gap
  are not told apart.
- Lines that one `recv()` or `read()` completed together carry the same stamp, so a gap of
  0.0 ms means "in the same read".
- H4, H5 and the classes of launcher lines rest on comparing the guest's clock with the
  host's. The run's smallest telemetry delay is taken as the offset between them; with the
  movement described above that offset is right only to the run's H5 spread (up to 0.23 s).
  H1, H2 and H3 use the host's clock alone and do not depend on it, except for the class of
  a status gap.
- One load shape (2000 ms, FIFO 15, CPU 1), no load on CPU 0, no event-request flood. One
  laptop, one day, five runs of 120 s a series, two boots of the guest. "Largest" is the
  largest seen in that many values; the "in a load" row of H2 has 425 values, of H4 50.
- Host memory: every run had 875 or 876 MB of host swap in use, above the standing 500 MB
  limit and inside the 1000 MB limit given for this day; available memory was 2.9 to 3.1 GB.
  What that much swap in use does to the figures was not examined.
- Both series wrote their guest-side reports anew as well. The guest-side tables of the two
  sections above are the earlier series of the same day and were not changed. In the new
  load series one run (run2) has a largest force age in a load of 3044 microseconds and a
  largest tick spacing in a load of 16.97 ms, where the documented series has 425 and
  10.97 ms; the new baseline's largest force age is 788 microseconds (documented 1538), its
  largest tick spacing 14.77 ms (documented 16.47 ms).
- No limit is chosen from this section, and no value or margin is recommended (T5ie).

## Under an event-request flood: refused requests (2026-12-10)

**Status: full series. 5 valid runs of the 5 wanted in 5 attempts, none VOID, none REFUSED, 50
floods, 199720 requests sent and every one refused; no run Failed, no flooder was ended by its
timer. Swap limit of the void rule 1000 MB for this day instead of the standing 500 MB.**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`, or (H1 to H5) an arrival time on that laptop of lines from the guest. None
is a hardware figure, none is a worst case, and no limit is chosen here: `forceMaxAgeMs`, the
event ring's size and every other parameter are as they were. Nothing in the supervisor, the
launcher or any other program of the pipeline was changed for this series.

### How it was measured

`make measure-events` (`qnx/measure.sh events`, reports by `tests/measure_report.py` and
`tests/host_gaps.py`): the baseline's series with its tools, void rule and refusals (fresh
guest, `clock_probe`, five valid runs of 120 s in at most eight attempts, every file of a run in
`/dev/shmem`, copy after the stop, stamps on the host as in "Arrival on the host"), and in
addition:

- `event_flood` (`fixtures/event_flood.cpp`) is copied to the guest directory before the series.
  It takes no argument. It opens the supervisor's name and sends event requests
  (`kEvents`, cursor 0, 0): 20 requests back to back at the start of every 10 ms period counted
  from its own start, for 2000 ms by its own clock, so at most 4000 requests; a period it comes
  late to is counted and not made up. Its own timer ends it at 2500 ms whatever happens. It
  sets no priority and no CPU and stops at once if a request is answered with anything but
  `EPERM`.
- The flooder is not the launcher. The supervisor answers event requests from its parent only,
  so every request is refused: the supervisor counts it, puts one `Refused` entry into its
  event ring (1024 entries), prints one line `REFUSED launcher request from pid <n>: not the
  authorized sender` into the launcher's `-l` file, and answers `EPERM`. This happens at the
  supervisor's priority 40 on CPU 0, before the limit of 4 ring reads per tick, which applies
  to admitted requests only: a refused request is not throttled.
- In every run a second ssh session starts one shell loop in the guest 12 s after the
  launcher's: 10 times `./event_flood &`, with `sleep 10` between, the flooders' lines appended
  to `/dev/shmem/evf<N>.evflood`. The flooder ran at what the shell gave it; it printed, in all
  50 floods, `policy RR priority 10 runmask 0x3` (not pinned). The launcher is told nothing.
- The flood windows are the flooder's own `start … startNs` and `end … endNs` lines, on the
  same clock as every stamp.
- A run is REFUSED also when a start line has no end line, the run has not 10 flood windows, a
  flood had an answer other than `EPERM`, or the supervisor's log has another number of
  `REFUSED` lines for a flooder's pid than that flooder counted. There was none: the three
  counts (the flooders' `eperm`, the log's lines, the supervisor's closing count) agree in
  every run.

Classes, as under the starvation load: **in a flood** (from `startNs` to `endNs`, both
included), **after a flood** (the 1000 ms after an `endNs`), **between floods** (every other
time of the run). Quantities 1 to 5b and 3d as there, H1 to H5 as in "Arrival on the host".
Table F is new. In it a supervisor line is classed by its own stamp; a launcher line (`@status`,
`@events`, a line of its log) by its own `ms` since the launcher's start, the launcher's start
being taken as the supervisor's start minus the `ms` of the launcher's line `spawn supervisor`
(1 ms in every run), which is good to the few milliseconds a supervisor needs to start. An
`@events` line is classed by when the launcher wrote it, not by when its entries were made. No
sample was removed.

Three hand runs of the flooder before the series, same day, same guest image: with no
supervisor it printed `no supervisor (steadyhand-supervisor)` and exited 1, nothing sent;
beside a running pipeline it ended by its clock after 1991 ms with `sent 4000 eperm 4000 other
0 latePeriods 0`, exit 0; with `STEADYHAND_FLOOD_TEST_NO_CLOCK_BOUND=1` it printed the start
line with ` TEST: no clock bound`, no end line, and was ended by SIGALRM (the shell said
`Alarm clock`, exit 142); the supervisor's closing count after the two floods was 9000 refused
messages, so that one had sent 5000 in its 2500 ms. One trial of the series with one flood in
30 s came before the full series (VALID, 4000 of 4000 refused, the run not Failed).

### Environment of the day

| Item | Value |
|---|---|
| Date, revision | 2026-12-10, series started 13:21 UTC; code at `cdf97cb` plus this task's changes (the flooder, tools and documents only) |
| Host | the laptop of the first table; Linux 5.15.167.4-microsoft-standard-WSL2; no other session was working in the repository; no restart that day |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18), KVM nested under WSL2, 2 virtual CPUs, 1 GB |
| Guest | QNX 8.0.0 x86_64, started fresh before the series (a boot other than the baseline's and the load series') |
| Pipeline | priorities and CPUs of `docs/scheduling.md`; status lines and telemetry on |
| Run length, floods | 120 s from the launcher's start; 10 floods a run, each 1990.6 to 1992.3 ms long, started 9.97 to 10.10 s apart, the first 11.97 to 12.12 s after the supervisor's start, the last ended 104.0 to 104.2 s after it |
| Void rule | swap used above 1000 MB (this day's limit; standing limit 500 MB) or less than 1500 MB available, at either reading |

Host memory per run, the `Mem:` and `Swap:` lines of `free -m` as they were (MB; Mem: total
used free shared buff/cache available; Swap: total used free):

```
run1  started 2026-12-10T13:21:22Z  VALID, 10 floods
  before Mem: 7614        4428        2053          13        1437        3185
  before Swap:2048         875        1172
  after Mem:  7614        4467        1048          13        2403        3146
  after Swap: 2048         875        1172
run2  started 2026-12-10T13:23:20Z  VALID, 10 floods
  before Mem: 7614        4464        1044          13        2410        3149
  before Swap:2048         875        1172
  after Mem:  7614        4469        1033          13        2416        3144
  after Swap: 2048         875        1172
run3  started 2026-12-10T13:25:20Z  VALID, 10 floods
  before Mem: 7614        4462        1033          13        2423        3151
  before Swap:2048         875        1172
  after Mem:  7614        4471        1018          13        2428        3142
  after Swap: 2048         875        1172
run4  started 2026-12-10T13:27:18Z  VALID, 10 floods
  before Mem: 7614        4473        1010          13        2435        3140
  before Swap:2048         875        1172
  after Mem:  7614        4478         999          13        2440        3135
  after Swap: 2048         875        1172
run5  started 2026-12-10T13:29:16Z  VALID, 10 floods
  before Mem: 7614        4468        1003          13        2447        3145
  before Swap:2048         875        1172
  after Mem:  7614        4528         937          13        2452        3085
  after Swap: 2048         875        1172
```

`clock_probe` on this boot, no pipeline up: 1000 absolute 10 ms sleeps returned 0.34 to 1.28 ms
late (median 0.42 ms); back-to-back clock readings 1 ns apart at the least, 10 ns in the
median, 35 microseconds at the most.

### Figures

The per-run tables of every quantity and class are in `build/measure/events/report.md` and
`host-gaps.md` (not kept in the repository). Here: every quantity over the five runs, the
largest values per run, and table F.

**Every quantity over all 5 valid runs, by class. QEMU guest times on a laptop, microseconds**

| quantity | class | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 Force age | in a flood | 9953 | 1 | 2 | 25 | 221 | 1536 |
| 1 Force age | after a flood | 5000 | 1 | 2 | 24 | 173 | 520 |
| 1 Force age | between floods | 44974 | 1 | 2 | 17 | 193 | 701 |
| 2a Force cadence at the source | in a flood | 9953 | 6518.7 | 9999.2 | 10252.6 | 11700.2 | 22236.2 |
| 2a Force cadence at the source | after a flood | 5000 | 7839.7 | 9999.5 | 10255.4 | 10989.9 | 12045.0 |
| 2a Force cadence at the source | between floods | 44974 | 4140.3 | 9999.0 | 10271.7 | 11531.7 | 29365.3 |
| 2b Force cadence at the supervisor | in a flood | 9953 | 5987 | 9999 | 10256 | 12003 | 21788 |
| 2b Force cadence at the supervisor | after a flood | 5000 | 7667 | 9999 | 10258 | 11074 | 12261 |
| 2b Force cadence at the supervisor | between floods | 44969 | 3457 | 9999 | 10277 | 11711 | 29364 |
| 3a Command gap, consecutive hops | gaps that touch no flood | 9451 | 46812 | 50000 | 50415 | 52201 | 55153 |
| 3b Command gap across a dropped window | gaps that touch no flood | 116 | 198980 | 200027 | 200284 | 200720 | 200720 |
| 3d Command gap across a flood | (touches a flood) | 2042 | 44224 | 49997 | 50448 | 51630 | 53469 |
| 3c Window age at the send | in a flood | 1992 | 39 | 66 | 187 | 1683 | 2376 |
| 3c Window age at the send | after a flood | 990 | 39 | 70 | 147 | 527 | 527 |
| 3c Window age at the send | between floods | 8632 | 38 | 72 | 167 | 714 | 2996 |
| 4a Command-to-application delay, every command | in a flood | 1994 | 209.8 | 4819.1 | 6056.0 | 8049.5 | 21704.1 |
| 4a Command-to-application delay, every command | after a flood | 991 | 380.3 | 4800.6 | 6081.3 | 9399.1 | 9399.1 |
| 4a Command-to-application delay, every command | between floods | 8629 | 101.8 | 4795.4 | 6007.2 | 7209.6 | 12560.5 |
| 4b The same, commands that changed the target | in a flood | 0 | - | - | - | - | - |
| 4b The same, commands that changed the target | after a flood | 0 | - | - | - | - | - |
| 4b The same, commands that changed the target | between floods | 90 | 543.5 | 4812.6 | 6214.0 | 6214.0 | 6214.0 |
| 5a Tick lateness: spacing minus the period | in a flood | 9958 | -2668 | 0 | 191 | 781 | 2269 |
| 5a Tick lateness: spacing minus the period | after a flood | 5000 | -944 | -1 | 188 | 528 | 844 |
| 5a Tick lateness: spacing minus the period | between floods | 44967 | -4681 | -1 | 194 | 548 | 25164 |
| 5b Tick lateness: stamp minus a grid | in a flood | 9958 | -191 | -4 | 25990 | 26108 | 26834 |
| 5b Tick lateness: stamp minus a grid | after a flood | 5000 | -190 | 1 | 25984 | 26109 | 26848 |
| 5b Tick lateness: stamp minus a grid | between floods | 44967 | -196 | 1 | 26000 | 26115 | 26764 |

**Largest value per run and class: force age / tick spacing / command-to-application delay (4a). QEMU guest times on a laptop, microseconds**

| run | in a flood | after a flood | between floods |
|---|---:|---:|---:|
| run1 | 1536 / 12269 / 21704.1 | 155 / 10749 / 7448.5 | 687 / 11749 / 12560.5 |
| run2 | 194 / 11368 / 1151.4 | 170 / 10844 / 9399.1 | 701 / 35164 / 10249.7 |
| run3 | 168 / 11263 / 6434.0 | 520 / 10444 / 6087.4 | 587 / 10708 / 7209.6 |
| run4 | 169 / 10781 / 6293.5 | 173 / 10618 / 7066.3 | 642 / 11245 / 9641.4 |
| run5 | 689 / 10932 / 5802.9 | 515 / 10722 / 5860.5 | 423 / 14230 / 7416.7 |
| baseline, unloaded (another boot, section above), all runs | 1538 / 16470 / 6349.9 (no classes) | | |

**F Requests, log lines, event lines and status lines, by class, all 5 valid runs. QEMU guest times on a laptop; counts**

| | in a flood | after a flood | between floods | whole runs |
|---|---:|---:|---:|---:|
| floods | 50 | | | 50 |
| requests sent by the flooders | 199720 | | | 199720 |
| requests refused (`EPERM`) | 199720 | | | 199720 |
| periods a flooder came late to | 14 | | | 14 |
| `REFUSED` lines in the supervisor's log | 199720 | 0 | 0 | 199720 |
| changes of mode out of ACTIVE (supervisor's log) | 0 | 3 | 113 | 116 |
| `@events` lines | 9024 | 3211 | 454 | 12689 |
| entries of kind Refused in them | 144369 | 51321 | 0 | 195690 |
| entries of other kinds in them | 0 | 3 | 454 | 457 |
| `lost` ranges | 644 | 52 | 0 | 696 |
| entries in `lost` ranges | 3712 | 318 | 0 | 4030 |
| `lost` ranges across a run change | 0 | 0 | 0 | 0 |
| `@status` lines | 9024 | 211 | 2007 | 11242 |
| growth of `held` | 0 | 0 | 0 | 0 |
| launcher lines `event request FAILED` | 0 | 0 | 0 | 0 |
| launcher lines `status request FAILED` | 0 | 0 | 0 | 0 |

**F Per run. QEMU guest times on a laptop; counts and bytes**

| run | requests sent / refused | late periods | Refused entries delivered | entries in `lost` ranges | timer overruns | refused messages, supervisor's closing count | event requests throttled | last `held` | bytes of the launcher's `-l` file | bytes of `status-lines.txt` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 39720 / 39720 | 14 | 38937 | 783 | 0 | 39720 | 0 | 0 | 3751989 | 1857329 |
| run2 | 40000 / 40000 | 0 | 39173 | 827 | 0 | 40000 | 0 | 0 | 3814053 | 1902991 |
| run3 | 40000 / 40000 | 0 | 39181 | 819 | 0 | 40000 | 0 | 0 | 3814053 | 1902759 |
| run4 | 40000 / 40000 | 0 | 39199 | 801 | 0 | 40000 | 0 | 0 | 3814053 | 1903713 |
| run5 | 40000 / 40000 | 0 | 39200 | 800 | 0 | 40000 | 0 | 0 | 3814053 | 1903922 |

**Arrival on the host, all 5 runs, by class. Arrival on the host of lines from a QEMU guest on a laptop, milliseconds; the last three columns count the values above 250, 500 and 1000 ms**

| quantity | class | count | median | 99th | 99.9th | largest | above 250 | above 500 | above 1000 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| H1 Telemetry gap | in a flood | 4722 | 21.0 | 22.3 | 25.5 | 147.6 | 0 | 0 | 0 |
| H1 Telemetry gap | after a flood | 2382 | 21.0 | 22.1 | 24.0 | 24.9 | 0 | 0 | 0 |
| H1 Telemetry gap | between floods | 21366 | 21.0 | 21.9 | 23.9 | 68.2 | 0 | 0 | 0 |
| H2 Status gap | in a flood | 8082 | 12.0 | 43.8 | 258.1 | 292.3 | 43 | 0 | 0 |
| H2 Status gap | after a flood | 1169 | 12.0 | 259.1 | 263.1 | 263.5 | 118 | 0 | 0 |
| H2 Status gap | between floods | 1985 | 252.2 | 263.3 | 267.4 | 270.0 | 1393 | 0 | 0 |
| H3 Frame-making gap | in a flood | 12804 | 6.9 | 12.6 | 21.1 | 47.5 | 0 | 0 | 0 |
| H3 Frame-making gap | after a flood | 3551 | 20.9 | 22.0 | 22.6 | 24.4 | 0 | 0 | 0 |
| H3 Frame-making gap | between floods | 23349 | 21.0 | 21.9 | 23.7 | 45.2 | 0 | 0 | 0 |
| H4 Events lateness | in a flood | 8040 | 355.6 | 714.2 | 779.0 | 791.2 | 5680 | 1910 | 0 |
| H4 Events lateness | after a flood | 3976 | 686.9 | 967.4 | 1011.9 | 1017.8 | 3976 | 3669 | 11 |
| H4 Events lateness | between floods | 673 | 145.5 | 845.9 | 1030.0 | 1030.0 | 265 | 216 | 4 |
| H5 Telemetry delay over the run's smallest | in a flood | 4722 | 168.2 | 712.0 | 735.0 | 739.9 | 1220 | 650 | 0 |
| H5 Telemetry delay over the run's smallest | after a flood | 2382 | 164.1 | 746.9 | 759.5 | 762.5 | 645 | 334 | 0 |
| H5 Telemetry delay over the run's smallest | between floods | 21371 | 183.2 | 673.4 | 797.6 | 809.0 | 6253 | 2786 | 0 |

No run was `NOT CHECKED` by `tests/host_gaps.py`; one telemetry connection per run. Largest H1
per run, in a flood / after / between, ms: run1 147.6 / 24.9 / 68.2, run2 23.6 / 22.2 / 45.2,
run3 25.5 / 23.5 / 25.2, run4 22.8 / 22.4 / 24.5, run5 24.6 / 24.4 / 24.9. Largest H5 per run
over the three classes: 809.0, 404.6, 287.6, 255.1, 244.5 ms.

### What the figures say, as facts

- All 199720 requests were refused, and the supervisor logged and counted every one. In 49 of
  the 50 floods the flooder sent its 4000 requests with no late period; in one (run1, the
  fifth flood) it came late to 14 periods and sent 3720.
- No run Failed and no supervisor timer overrun was counted. In the 50 floods the supervisor
  handled 196 to 200 force samples and 199 or 200 ticks per flood (9953 and 9958 in all) and 39
  or 40 commands per flood: the classifier's commands went on through every flood (3d: 2042
  gaps of 44.2 to 53.5 ms).
- No change of mode out of ACTIVE falls in a flood. The 116 changes of the five runs are all on
  the replay's own 5 s grid (each run's changes at one fixed remainder of 5000 ms, within
  10 ms); the three "after a flood" are of that kind, in run3, whose last floods' 1000 ms
  reached the grid.
- Largest force age in a flood 1536 microseconds, after a flood 520, between floods 701
  (baseline row: 1538). Largest tick spacing in a flood 12.27 ms, after a flood 10.84 ms,
  between floods 35.16 ms (baseline: 16.47 ms). Largest command-to-application delay (4a) in a
  flood 21.70 ms, after a flood 9.40 ms, between floods 12.56 ms (baseline: 6.35 ms).
- The 1536 microseconds, the 21.70 ms and the 14 late periods are one flood, run1's fifth
  (52.107 to 54.098 s after the supervisor's start). From 52.00 s, about 100 ms before that
  flood's start, to 52.35 s hand-sim's samples came up to 22.2 ms apart, the supervisor handled
  196 force samples in that flood instead of 199 or 200, and one burst of 20 refusals took
  38.4 ms in the supervisor's log where the median burst of that flood took 0.61 ms; the ticks
  in it were at most 12.27 ms apart. What stood in the way was not examined here; it is read
  from the records in "The disturbances: whole-guest pause or inside the guest", case C1.
  Without that flood the largest force age in a flood is 689 microseconds.
- The 35.16 ms tick spacing is in run2, 16.48 s after the supervisor's start, 2.4 s after the
  first flood's end and before the second: one spacing, between floods. Every later tick of
  that run is about 25 ms behind the grid of 5b, which is why 5b's upper percentiles are near
  26 ms in all three classes. Not examined here (case C2 of "The disturbances"); the baseline
  has such single spacings too.
- The event ring lost entries in every flood. Of 199720 `Refused` entries the launcher
  delivered 195690 in `@events` lines; 4030 are in 696 `lost` ranges (about 80 a flood, 2.0%).
  The flood makes 2000 entries a second, the launcher reads at most one batch of 16 per 10 ms
  loop (1600 a second), the ring holds 1024. The launcher's 457 delivered entries of other
  kinds (mode changes, run start) are all outside the floods; whether an entry of another kind
  was in a `lost` range cannot be read from a range and was not counted. No mode change fell
  in a flood (previous point), so none was made there to be lost.
- The launcher went on draining after each flood: 51321 `Refused` entries were written in the
  1000 ms after a flood. Its events lateness as the bridge computes it (H4) was up to 791 ms
  in a flood and up to 1018 ms after one.
- `held` stayed 0 in every run: the launcher never skipped an event read because a line was
  waiting for its reader. No `event request FAILED` and no failed status request.
- Status lines: in a flood the launcher wrote a `@status` line in nearly every 10 ms loop,
  because `refused` had changed (9024 lines in 50 floods, about 180 a flood against 8 in
  2 s otherwise). H2 in a flood (median 12.0 ms) and H3 in a flood (median 6.9 ms) therefore
  show that, not the 250 ms period.
- Telemetry on the host: no H1 gap above 250 ms in any class; the largest, 147.6 ms, is in
  run1's fifth flood. H5, arrival minus the guest's stamp over the run's smallest, moved by up
  to 809 ms within a run (run1), in all three classes alike and with no gap in arrivals to
  match; the unloaded series of "Arrival on the host" had 234 ms. Not examined.
- Volume: one run's launcher `-l` file was 3.8 MB (3.75 to 3.81; about 0.38 MB a flood) in
  `/dev/shmem`, its `status-lines.txt` 1.9 MB, of which about 1.5 MB `@events` lines; the
  series left 51 MB under `build/measure/events/`.

### Limits

- Refused requests only: the flooder is not the supervisor's parent. A flood the supervisor
  admits (ring reads, the 4 reads per tick limit) is not in this section.
- One rate (20 requests every 10 ms), one sender, 2 s, one message type, no CPU load at the
  same time, the flooder at RR 10 and not pinned. A sender at a higher priority, back-to-back
  requests without a period, several senders or a longer flood were not run.
- A refused request is not throttled: each costs the supervisor one ring entry and one printed
  line at priority 40 on CPU 0. That is how the code is; this section records it and proposes
  nothing. The security policy does not close this: any untyped process in the guest can open
  the supervisor's name, and so can the launcher's, hand-sim's, emg-resmgr's and the
  classifier's types, which have a connect rule for it (`docs/security.md`).
- A `lost` range says how many entries were overwritten, not which kinds.
- 50 floods in all, 10 a run, one day, one boot of the guest. "In a flood" has about 9950 force
  samples and ticks, "after a flood" 5000: the largest value of a row is the largest seen in
  that many, nothing more. No worst-case claim and no hardware claim.
- The floods meet the replay's joins as they fall; nothing was aligned and nothing left out.
- During a run the shell loop, its `sleep` and, ten times, `event_flood` run in the guest
  beside the pipeline, started over a second ssh session; and the host reads about 2 MB of
  launcher lines per run through ssh and the stamper instead of the baseline's 0.1 MB.
- "Between floods" is not the baseline: it is the same run with a flood every 10 s. The
  baseline figures quoted are from another boot of the guest earlier that day.
- The class of a launcher line in table F is good to a few milliseconds (see above); the class
  of a launcher line in H2 to H4 is good only to H5's spread, as in "Arrival on the host".
- Host memory: every run had 875 MB of host swap in use, above the standing 500 MB limit and
  inside the 1000 MB limit given for this day; available memory was 3.1 to 3.2 GB. What that
  much swap in use does to the figures was not examined.
- The limits of the baseline section hold here too.
- No limit is chosen from this section (T5ie, T5if).

## Event-request flood at rising rates (2026-12-10)

**Status: full ladder. Eight steps (500, 1000, 1500, 2000, 4000, 8000, 16000 requests a second
and `max`, back to back), each 2 valid runs in 2 attempts, none VOID, none REFUSED, 160 floods,
2739521 requests sent and every one refused. No run Failed at any rate; no flooder was ended by
its timer or its count. Swap limit of the void rule 1000 MB for this day instead of the
standing 500 MB.**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`, or (H1, H2, H4, H5) an arrival time on that laptop of lines from the guest.
None is a hardware figure, none is a worst case, and no limit is chosen here. Nothing in the
supervisor, the launcher or any other program of the pipeline was changed for this ladder.

### How it was measured

`make measure-ladder` (`qnx/flood-ladder.sh`, summary by `tests/flood_ladder.py`): per rate one
series of `qnx/measure.sh events` with `FLOOD_RATE`, that is the series of "Under an
event-request flood" with these differences:

- `event_flood <rate>` sends `rate / 100` requests back to back at the start of every 10 ms
  period for 2000 ms by its own clock (a late period is counted and not made up);
  `event_flood max` sends back to back with no period and reads the clock before every request.
  Its bounds are its own at every rate: the 2000 ms, its timer at 2500 ms, and a count of
  100000 requests. It ran at what the ssh shell gave it (`policy RR priority 10 runmask 0x3`,
  not pinned), as before.
- Every step started on a freshly started guest (eight guest starts) and every run on a fresh
  pipeline. Per step 2 valid runs of 120 s with 10 floods 10 s apart: 20 floods a step, where
  the section above has 50 at the one rate.
- Before each run the guest's free memory was read (`FreeMem` of `pidin info`; 871 to 881 MB
  in all 16 runs) and compared with four times the step's largest possible log; no run was
  held back. After each step the guest was asked for a leftover supervisor, launcher or
  flooder: none after any step.
- A flood's window is the flood and the 1000 ms after its end. The thresholds below were fixed
  before the first run and are constants of `tests/flood_ladder.py`. A step has an **effect**
  in a quantity when the threshold is met in at least 2 of its 20 floods; met in one flood it
  is listed as "once". A Failed run would count at once.

| quantity | threshold, in a flood's window |
|---|---|
| ring loss | any entry in a `lost` range of an `@events` line |
| events lateness (H4) | more than 1% of the window's events lines above 500 ms |
| tick spacing | a spacing above 20 ms, or a timer overrun |
| force age | an age above 5 ms, or fewer than 190 force samples in the flood |
| command-to-application delay (4a) | a delay above 15 ms, or fewer than 38 commands in the flood |
| mode | a change out of ACTIVE not within 10 ms of the replay's 5 s grid |
| run Failed | any |
| flooder | sent below 98% of `rate * 2`, ended by its timer, or an answer other than `EPERM` (`max`: no threshold on the count) |
| launcher and host | `held` grown, `event request FAILED`, `status request FAILED`, launcher exit or stop not clean, an H1 gap above 250 ms, an H2 gap above 1000 ms |

Before the ladder, same day: hand runs of the flooder beside a pipeline (no argument: 4000
requests, lines as before; `500`: 1000; `16000`: 32000 in 1994 ms; `max`: 79062 in 2000 ms,
ended by its clock; `17000`, `150`, `x`, two arguments: usage, exit 2, nothing sent), and a
trial of two steps (`2000` and `max`, one flood in 30 s each, both VALID).

### Environment of the day

Host, QEMU, guest image and pipeline as in "Under an event-request flood"; code at `ce35728`;
ladder started 2026-12-10 16:39:34 UTC, ended 17:14:52 UTC; no other session was working in
the repository; no restart of the laptop that day. Void rule: swap used above 1000 MB (this
day's limit; standing limit 500 MB) or less than 1500 MB available, at either reading.

Host memory per run, from the `Mem:` and `Swap:` lines of `free -m` (MB): swap used / available
before the run, then after it.

| step | run1 started (UTC) | run1 before | run1 after | run2 started (UTC) | run2 before | run2 after |
|---|---|---:|---:|---|---:|---:|
| 500 | 16:39:57 | 890 / 3135 | 890 / 3033 | 16:41:53 | 890 / 3042 | 890 / 3036 |
| 1000 | 16:44:15 | 890 / 3116 | 890 / 3015 | 16:46:13 | 890 / 3016 | 890 / 3011 |
| 1500 | 16:48:35 | 890 / 3085 | 890 / 3018 | 16:50:32 | 890 / 3027 | 890 / 3025 |
| 2000 | 16:52:53 | 890 / 3091 | 890 / 3020 | 16:54:49 | 890 / 3023 | 890 / 3033 |
| 4000 | 16:57:14 | 890 / 3105 | 890 / 3029 | 16:59:11 | 890 / 3046 | 890 / 3025 |
| 8000 | 17:01:37 | 890 / 3095 | 890 / 2939 | 17:03:37 | 890 / 2999 | 890 / 2966 |
| 16000 | 17:06:03 | 890 / 3055 | 890 / 3010 | 17:08:03 | 890 / 3027 | 890 / 2997 |
| max | 17:10:31 | 890 / 3118 | 890 / 2986 | 17:12:33 | 948 / 3019 | 948 / 3047 |

Whole ladder, `free -m` before: `Mem: 7614 4250 604 13 3064 3363`, `Swap: 2048 890 1157`;
after: `Mem: 7614 4568 344 13 3010 3045`, `Swap: 2048 948 1099`. Swap in use rose from 890 to
948 MB between the two runs of the last step.

### Figures

The per-step reports are in `build/measure/events-<rate>/` and the summary in
`build/measure/ladder/` (not kept in the repository).

**Per step. QEMU guest times on a laptop. Figures are of the floods' windows (a flood and the 1000 ms after it); 20 floods a step**

| asked a second | achieved a second, smallest / median flood | valid runs / attempts | ended by clock / count / timer | late periods | ring entries lost | % of requests sent | largest tick spacing ms | largest force age us | largest command delay ms | largest events lateness ms | changes out of ACTIVE off the grid | runs Failed | largest H1 / H2 ms | verdict |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 500 | 502 / 503 | 2 / 2 | 20 / 0 / 0 | 0 | 0 | 0.00 | 12.93 | 152 | 5.92 | 327.8 | 0 | 0 | 23.7 / 259.1 | none |
| 1000 | 1005 / 1005 | 2 / 2 | 20 / 0 / 0 | 0 | 0 | 0.00 | 12.72 | 239 | 6.49 | 96.1 | 0 | 0 | 24.4 / 259.8 | none; once: launcher and host |
| 1500 | 1507 / 1507 | 2 / 2 | 20 / 0 / 0 | 0 | 0 | 0.00 | 11.75 | 330 | 8.49 | 433.9 | 0 | 0 | 25.1 / 271.5 | none; once: launcher and host |
| 2000 | 2008 / 2009 | 2 / 2 | 20 / 0 / 0 | 0 | 1640 | 2.05 | 12.10 | 217 | 8.94 | 861.6 | 0 | 0 | 24.7 / 263.3 | ring loss (20 floods), events lateness (20) |
| 4000 | 4010 / 4018 | 2 / 2 | 20 / 0 / 0 | 0 | 81630 | 51.02 | 11.62 | 403 | 9.79 | 837.9 | 0 | 0 | 64.8 / 260.7 | ring loss (20), events lateness (11) |
| 8000 | 8016 / 8028 | 2 / 2 | 20 / 0 / 0 | 0 | 241807 | 75.56 | 15.28 | 481 | 11.06 | 134.5 | 0 | 0 | 33.8 / 260.1 | ring loss (20) |
| 16000 | 15311 / 16040 | 2 / 2 | 20 / 0 / 0 | 9 | 560174 | 87.72 | 14.18 | 481 | 6.21 | 1836.0 | 0 | 0 | 48.9 / 277.8 | ring loss (20), events lateness (20); once: flooder |
| max | 31131 / 36052 | 2 / 2 | 20 / 0 / 0 | 0 | 1342535 | 94.48 | 42.66 | 799 | 10.65 | 467.3 | 0 | 0 | 66.8 / 262.5 | ring loss (20), tick spacing (2) |

Baseline, unloaded (another boot, "Baseline" section): largest tick spacing 16.47 ms, force
age 1538 microseconds, command delay 6.35 ms. Per flood, at every step, the supervisor handled
199 or 200 force samples and ticks and 39 or 40 commands, except two floods of `max` (below).
No timer overrun was counted in any run, and every launcher exit was 0.

**First rate with an effect, by the fixed thresholds**

| quantity | first step with an effect |
|---|---|
| ring loss | 2000 (and every higher step) |
| events lateness (H4) | 2000; also 4000 and 16000; not at 8000 and not at `max` |
| tick spacing | `max` |
| force age | no step |
| command-to-application delay | no step |
| mode | no step |
| run Failed | no step |
| flooder | no step (once at 16000) |
| launcher and host | no step (once each at 1000 and 1500) |
| overall, any quantity | 2000 |

**Table F totals per step, whole runs of the 2 valid runs. QEMU guest times on a laptop; counts and bytes**

| asked a second | requests sent | requests refused | `REFUSED` lines in the log | entries Refused delivered | entries in `lost` ranges | `lost` ranges | `@status` lines | `@events` lines | growth of `held` | `event request FAILED` | `status request FAILED` | timer overruns | bytes of the log | bytes of `status-lines.txt` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 500 | 20000 | 20000 | 20000 | 20000 | 0 | 0 | 4502 | 3818 | 0 | 0 | 0 | 0 | 1921088 | 1734797 |
| 1000 | 40000 | 40000 | 40000 | 40000 | 0 | 0 | 4510 | 3819 | 2 | 0 | 0 | 0 | 3814089 | 2395428 |
| 1500 | 60000 | 60000 | 60000 | 60000 | 0 | 0 | 4502 | 3945 | 3 | 0 | 0 | 0 | 5707090 | 3059767 |
| 2000 | 80000 | 80000 | 80000 | 78360 | 1640 | 278 | 4514 | 5082 | 0 | 0 | 0 | 0 | 7600088 | 3781020 |
| 4000 | 160000 | 160000 | 160000 | 78370 | 81630 | 2923 | 4519 | 5084 | 0 | 0 | 0 | 0 | 15172489 | 3827589 |
| 8000 | 320000 | 320000 | 320000 | 78193 | 241807 | 3356 | 4547 | 5046 | 0 | 0 | 0 | 0 | 30318175 | 3872054 |
| 16000 | 638560 | 638560 | 638560 | 78386 | 560174 | 3516 | 4479 | 5083 | 0 | 0 | 0 | 0 | 60467290 | 3905188 |
| max | 1420961 | 1420961 | 1420961 | 78426 | 1342535 | 3590 | 4546 | 5090 | 0 | 0 | 0 | 0 | 134519164 | 3937942 |

No `lost` range lay across a run change.

### What the figures say, as facts

- No run Failed, at any rate up to back to back. Every request was refused, logged and
  counted; the three counts agree in all 16 runs.
- Back to back, this one flooder at RR 10 sent 62262 to 74738 requests in a flood of 2000 ms
  (31131 to 37369 a second, median flood 36052); every flood ended by its clock, none by the
  count of 100000 or the timer. That is this flooder's most, not the supervisor's.
- Ring loss begins at the 2000 step and is in every flood from there on: 80 to 96 entries a
  flood at 2000 (2.05%; the section above: 2.0%), about half at 4000, three quarters at 8000,
  94.5% back to back. From 2000 upward the launcher delivered the same number of `Refused`
  entries whatever the rate: 78193 to 78426 in two runs, about 3920 a flood. Below it (500,
  1000, 1500) nothing was lost.
- Tick spacing above 20 ms inside a flood's window was seen only back to back: `max` run1,
  flood 9 (one spacing of 42.66 ms, 1940 ms after that flood's start) and flood 10 (34.38 ms
  at 1329 ms and 26.65 ms at 1956 ms). hand-sim's samples have the same gaps at the same
  moments (42.8, 34.4 and 26.7 ms), and these two floods have 197 and 196 force samples and
  ticks. The other 18 floods of that step have 200 each and no spacing above 20 ms in their
  windows; force age in the two floods stayed at or below 72 microseconds.
- Spacings of that size also occur outside the floods' windows, at lower steps: 29.28 ms in
  2000 run2 (3.8 s after a flood's end), up to 34.84 ms in the first second of 8000 run2 (12 s
  before its first flood), 22.49 ms in 8000 run1 (11 s after its last flood), 23.71 ms in `max`
  run2 (0.97 s before its ninth flood's start). The baseline and the section above have single
  spacings of this kind too. Whether the two floods of `max` run1 are the flood's doing or of
  this kind was not examined here (cases C4 to C9 of "The disturbances"); by the fixed rule
  the step's verdict has it.
- Force age: no flood's window above 0.8 ms at any step. Command-to-application delay: no
  window above 11.06 ms. Outside the windows the largest were 7.23 ms of force age (`max` run2,
  2.6 s after its last flood) and 63.80 ms of command delay (8000 run1, 11 s after its last
  flood, where hand-sim's samples came up to 96.6 ms apart for about 1.5 s); none Failed a run.
- No change of mode out of ACTIVE off the replay's grid in any window.
- Events lateness (H4) carries the movement of the host's arrival clock against the guest's
  (H5), and H5 moved far more at the high steps than before: largest per run 379 and 164 ms at
  500, 84 and 92 at 1000, 372 and 51 at 1500, 185 and 65 at 2000, 150 and 3874 at 4000, 6442
  and 6395 at 8000, 3204 and 3510 at 16000, 3832 and 3536 at `max`. The verdicts of this
  quantity are uneven with it: every flood at 2000 and 16000, the ten of run1 and one of run2
  at 4000, none at 8000 or `max`. Not examined; the H4 column says little about the launcher
  on its own.
- Flooder: at 16000 one flood (run2, the first) came late to 9 periods and sent 30560 of
  32000; the other 19 sent 32000. Nothing else was unusual in that flood's window.
- Launcher: `held` grew by 1 inside a window once at 1000 (run2, flood 10) and once at 1500
  (run1, flood 8), and three more times outside windows at those two steps; never at 2000 or
  above. No `event request FAILED`, no `status request FAILED`, no H1 gap above 250 ms (largest
  in a window 66.8 ms) and no H2 gap above 1000 ms.
- The 2000 step beside the 50 floods of the section above: ring loss 2.05% against 2.0%;
  largest tick spacing in a window 12.10 ms against 12.27; force age 217 microseconds against
  1536 (689 without that section's disturbed flood); command delay 8.94 ms against 21.70 (in
  that disturbed flood); 199 or 200 force samples a flood against 196 to 200; events lateness up to
  862 ms against 1018.
- No flood of the ladder has a disturbance that begins in the 1000 ms before its start with
  the flood then running through it, as run1's fifth flood of the section above did. The
  nearest is the single 23.71 ms spacing 0.97 s before `max` run2's ninth flood (that flood
  sent 62262, the fewest of the step).
- Volume: the launcher's `-l` files of the two `max` runs were 134.5 MB together (about
  6.7 MB a flood); the ladder left about 350 MB under `build/measure/`.

### Limits

- 20 floods a step. Something that happens in one flood of 50 is seen in 20 floods about one
  time in three; a step with none in 20 does not rule out one flood in seven. A "largest" is
  of about 4000 ticks in floods and 6000 in windows.
- Refused requests only, one sender at RR 10 and not pinned, 2 s floods, no CPU load at the
  same time. `max` is what this sender reached, about 36000 a second; a sender at a higher
  priority or several senders were not run.
- The thresholds are this task's own, fixed before the data; "effect" means a threshold was
  met in 2 floods, not that the flood was shown to be the cause.
- No kernel trace was taken; what stood in the way in `max` run1's last two floods is not known
  (what the records show of it: case C8 of "The disturbances").
- One day, one boot of the guest per step, host swap 890 to 948 MB in use (above the standing
  500 MB limit, inside the 1000 MB limit given for this day), available memory 2.9 to 3.1 GB.
- The limits of "Under an event-request flood" and of the baseline section hold here too.
- No limit is chosen from this section and nothing was tuned.

## The disturbances: whole-guest pause or inside the guest (2026-12-10)

**Status: read from the records on disk only. No new run was made for this section, no kernel
trace was taken and no process was added to the guest. Host probe series: made on 2026-12-11
(below): one event in five runs, and at it the probe saw neither the host's loop late nor a
QEMU thread waiting; the 17 events of Dec 10 keep no host record.**

The sections above name short disturbances and leave them unexamined: a flood that was
disturbed from before its own start, single tick spacings of 16 to 43 ms, stretches in which
hand-sim's samples came late. This section says what paused in each of them, as far as the
kept records can say it, counts such events over every run under `build/measure/`, and says
whether the event-request flood can be held to be their cause. It proposes no remedy and
changes no limit and no rule. Every time is a QEMU guest time on a laptop.

### How it was read

- Per run the records give these stamps. On CPU 0: the supervisor's ticks and its force and
  command inputs (priority 40), hand-sim's samples and replies (20), the telemetry lines' `tNs`
  (hand-sim's second thread, 5). From CPU 1 nothing has a stamp of its own: the classifier
  (10) and emg-resmgr (30) write none. What is known of CPU 1 is the supervisor's stamp of
  each command, and the classifier's own figure of how old a window was when it sent it
  (`ageUs`: 60 to 90 microseconds in the median of a run and under 0.7 ms at its 99th
  percentile; a large value means the classifier came late to a completed hop). Not pinned: the launcher (its lines carry its own milliseconds) and
  the flooder (start, end and the number of late periods only). The launcher's lines, the
  flooder's requests and the commands all wait for the supervisor's answer. On the host: the
  arrival of every telemetry and launcher line.
- `tests/stall_cases.py <measure dir>` counts; `tests/stall_cases.py --around <run dir>
  <seconds>` prints every stream of one run in the second before and after a moment. Both use
  the readers of `tests/measure_report.py` and `tests/host_gaps.py`. Output of the count:
  `build/measure/stalls/`.
- An event, fixed before the data was lined up: a tick spacing or a cadence of hand-sim's
  samples above 20 ms; such gaps ending within 500 ms of the one before are one event.
- Four words say what paused in the records. They do not say why.
  - `whole guest`: both streams of CPU 0 (ticks, samples) pause over a shared interval,
    nothing is handled inside it, the classifier on CPU 1 came at least 5 ms late to a window
    in the same event, and arrival on the host pauses with it.
  - `one CPU`: both streams of CPU 0 pause over a shared interval while a command, a refused
    request or a launcher line is stamped inside it (from 10 ms after its start: the last
    stamp before a pause can be one period older than the pause).
  - `one process`: one of the two streams pauses while the other, on the same CPU, goes on
    (no spacing above 15 ms).
  - `not decidable from these records`: anything else, with the reason. The count's table
    says `not decided`.
- What a proven pause of the whole guest looks like was read again from the probe logs of
  Dec 9 (`build/flake2/`, scratch tools: in the guest one thread per CPU at priority 63 that
  sleeps 2 ms and reports a wake-up more than 7 ms late; on the host a 2 ms loop that reports
  its own lateness, and the run-queue waits of QEMU's threads). One freeze has both CPUs'
  probes late together, 214.5 ms and 213.5 ms at the same guest time, with the host's own
  loop 189.9 ms late in those seconds. The three longest lines of those logs, 204, 271 and
  439 ms, are of CPU 0's probe alone: CPU 1's probe reported nothing above 7 ms beside them,
  while the host's loop was 370 and 213 ms late within a few seconds of them. Of the 13 probe
  lines of 20 ms or more in the log with those three, 7 have a line of the other CPU
  overlapping and 6 stand alone.
  They come in clusters of several within a few seconds. So a pause that the host causes can
  show in the guest as both CPUs together or as one CPU alone; the words above cannot tell
  the host from the guest as the cause. (The two probes write through one lock, so a line of
  one can hide a line of the other.)

### The cases

Ten places the sections above name. "Shared pause": the interval in which neither a tick nor
a sample is stamped. Folders are under `build/measure/`; times are seconds after the
supervisor's start.

| | where | what the records show | verdict |
|---|---|---|---|
| C1 | `events` run1, 51.93 to 52.35 s; the fifth flood's window begins at 52.107 | Ticks never more than 12.27 ms apart. Samples 24.74 ms apart at 51.957 to 51.982 and 22.24 ms at 52.202 to 52.224. hand-sim waited up to 7.57 ms for the supervisor's reply, 25 times above 1 ms in this half second (16 times in the rest of the run, at most 2.04 ms). Telemetry lines missing for 170.8 ms (52.184 to 52.355); arrival gap 147.6 ms. Commands on their 50 ms cadence (largest gap 55.15 ms). Five windows 1.3 to 2.5 ms old at the send, of six above 1 ms in the run. No step in arrival minus `tNs` (+1.2 ms). | `one process`: samples paused, ticks went on. Beside the word: also telemetry (same process, lower thread) and, weakly, the classifier on CPU 1 were late; not a pause of the guest and not a pause of CPU 0. |
| C2 | `events` run2, 16.482 s, between floods | Ticks 35.16 ms apart (16.447 to 16.482), samples 29.37 ms (16.453 to 16.482). The supervisor stamped a command at 16.4719, inside both; the commands before and after are 49.8 and 50.1 ms from it. hand-sim was not waiting (reply after 17 microseconds). Arrival gap 45.2 ms. | `one CPU`. Beside the word: the supervisor's own thread ran in the middle of the pause of its ticks, so CPU 0 was not standing throughout; what did not come for 29 ms were the two timed wake-ups on CPU 0. |
| C3 | `baseline-20261210T110041Z` run1, 104.579 s (the documented baseline's 16.47 ms) | One tick 6.5 ms late (spacing 16.47 ms), the sample beside it 3.6 ms late (13.61 ms), the next tick and sample back on their grids. No command due inside. No host stamps in that series. | `not decidable from these records`: below the event rule; both streams of CPU 0 a few ms late together, nothing else was due. |
| C4 | `events-2000` run2, 27.774 s, 3.8 s after a flood's end | Ticks 29.27 ms apart, samples 28.20 ms, nothing of any stream stamped from 27.746 to 27.774. hand-sim not waiting. The command due about 27.761 is stamped at 27.774 with the tick. Arrival gap 43.0 ms, ending at the line stamped at the pause's start; no step in arrival minus `tNs` (-0.1 ms). | `not decidable from these records`: everything stamped on CPU 0 stood for 28 ms; whether CPU 1 ran is not recorded (the command waits for the supervisor either way). |
| C5 | `events-8000` run2, 0.63 to 1.00 s, 11 s before the first flood | 12 gaps in 0.37 s: ticks 20.5 to 34.84 ms apart five times, samples up to 85.21 ms. hand-sim waited up to 13.2 ms for replies. No command for 163.4 ms; two windows 54.9 and 25.6 ms old at the send. Telemetry gap 162 ms, arrival gap 163 ms. | `whole guest`: both streams of CPU 0 paused together (0.732 to 0.766, nothing inside) and the classifier on CPU 1 came 55 ms late in the same event. Beside the word: several pieces in 0.37 s, not one stop. |
| C6 | `events-8000` run1, 115.96 to 116.36 s, 11 s after the last flood; again 117.36 to 117.56 and 125.6 | 12 gaps in 0.40 s: samples up to 96.56 ms apart, ticks 22.48 and 21.25 ms. hand-sim waited up to 31.2 ms for replies. No command for 110.8 ms; three windows 51.9, 38.8 and 26.5 ms old. Telemetry gap 203 ms, arrival gap 198 ms. In the second stretch seven sample gaps of 20 to 30 ms, ticks at most 16.94 ms, windows 8.9 and 20.3 ms old. | `whole guest`, in pieces, as C5. During the 96.56 ms without a sample the ticks went on. |
| C7 | `events-max` run2, 106.89 to 106.96 s, 2.5 s after the last flood | Samples 20.92 and 20.62 ms apart, ticks at most 13.81 ms. hand-sim waited up to 9.76 ms; the force age of 7.23 ms is at 106.949. Windows 3.2 and 4.3 ms old. | `one process`: samples paused, ticks went on. A weaker C1. |
| C8 | `events-max` run1, floods 9 and 10: 94.239, 103.634, 104.261 s | Three times ticks and samples stop together: 42.66 and 42.82 ms, 34.38 and 34.40, 26.65 and 26.69. Nothing of any stream is stamped for 36.96, 30.09 and 20.42 ms; the supervisor's handling of refused requests (about 36 a millisecond before and after) stops 4 to 6 ms after the last tick. hand-sim not waiting (at most 0.68 ms). Windows in the events at most 104 microseconds old. Arrival gaps 66.8, 57.8, 42.0 ms. | `not decidable from these records`: everything stamped on CPU 0, messages and timers, stood; the flooder, the launcher and the commands wait for the supervisor, so whether CPU 1 ran is not recorded. |
| C9 | `events-max` run2, 91.397 s, 0.97 s before flood 9 | Ticks 23.71 ms apart, samples 21.43 ms, nothing stamped for 21.41 ms. hand-sim not waiting. | `not decidable from these records`: as C4. |
| C10 | `events-16000` run2, flood 1 (9 late periods of the flooder) | No tick spacing above 12.16 ms and no sample cadence above 13.78 ms in that flood's window. The flooder writes no stamp per period. Once, at 13.092 s, no refused request is handled for 13.1 ms while two ticks come on time; one reply to hand-sim took 5.04 ms there. | `not decidable from these records`: where the nine late periods lie is not recorded. If the 13.1 ms are among them, the flooder was late while the supervisor ran. |

C1 and C2 were checked against the raw files by hand (`evf1.times`, `evf1.force.1.meas`,
`evf1.evflood`; `evf2.times`, `evf2.trace`): the command of C2 is line kind 1 at 16471936
microseconds between the ticks at 16446838 and 16482002.

Read from these rows, the disturbances are of two kinds.

- **Stops.** C2, C3, C4, C8, C9: one interval of 6 to 43 ms in which the timed wake-ups on
  CPU 0 do not come, with everything on time before and after. In C4, C8 and C9 nothing at
  all is stamped in it. In C2 a message was handled in the middle.
- **Slow stretches.** C1, C5, C6, C7: 0.07 to 0.4 s in which the supervisor's ticks keep
  coming (in the mild ones on time to 2 ms, in the strong ones late by 10 to 25 ms a few
  times) while everything of lower priority on CPU 0 is late or missing, and the classifier
  on CPU 1 is late in the same stretch, by 1 to 4 ms in the mild ones and 25 to 55 ms in the
  strong ones. The seven other events of the count in which only the samples pause are of
  this kind as well, from a single late sample of 21 ms to a stretch of 0.48 s: each has a
  window 1.7 to 20.3 ms old within 100 ms of it.

Inferred, not read: a stretch in which the highest priority is nearly on time and everything
below it starves, on both CPUs at once, is what a guest would show whose two virtual CPUs
get less of the host for a while without being stopped; a guest thread busy above priority
20 on both CPUs would show the same. The records hold nothing that tells the two apart.

### Count over all runs on disk

124 run folders under `build/measure/`: 119 counted, 5 VOID (`baseline-20261210T102240Z`
run4 to run8, swap above their limit of 500 MB), none REFUSED, none that is no run. The
folders with a time in their name are earlier series and trials; the starvation series'
4 s runs are counted with their one load each. 5772 s of guest time, 17 events.

| class | runs with such time | events | seconds | events a minute | largest gap ms | whole guest | one CPU | one process | not decided |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| first 2 s of a run | 119 | 2 | 234.7 | 0.51 | 85.21 | 1 | 0 | 1 | 0 |
| in a flood | 25 | 3 | 426.4 | 0.42 | 42.82 | 0 | 0 | 0 | 3 |
| after a flood (1000 ms) | 25 | 0 | 214.0 | 0.00 | - | 0 | 0 | 0 | 0 |
| between floods | 25 | 10 | 1966.2 | 0.31 | 96.56 | 1 | 1 | 5 | 3 |
| in a load | 58 | 0 | 242.2 | 0.00 | - | 0 | 0 | 0 | 0 |
| after a load (1000 ms) | 58 | 0 | 149.0 | 0.00 | - | 0 | 0 | 0 | 0 |
| between loads | 58 | 1 | 917.0 | 0.07 | 22.26 | 0 | 0 | 1 | 0 |
| unstressed (no flood, no load) | 36 | 1 | 1622.7 | 0.04 | 28.10 | 0 | 0 | 0 | 1 |
| all classes | 119 | 17 | 5772.1 | 0.18 | 96.56 | 2 | 1 | 7 | 7 |

Where the 17 are: `events-8000` 6 (run1 3, run2 3), `events-max` 5 (run1 3, run2 2),
`events` 2 (C1, C2), and one each in `events-2000` run2 (C4), the trial
`events-2000-20261210T161303Z`, `load` run2 and `baseline-20261210T102240Z` run2. C3 and C10
are below the event rule. Six of the 17 are stops, eleven are slow stretches. The event of C1
is classed between floods by the rule (its first gap ends before the window) and is marked in
the list as having begun before a window and lasted into it; it is the only such event.

What this comparison is worth:

- 17 events in 96 minutes. A class's rate rests on 0 to 10 events; none differs from another
  by more than such counts allow.
- They are not spread evenly: 11 of the 17 are in the four runs of two ladder steps made
  within 13 minutes (17:01 to 17:14 UTC), and the three "in a flood" are one run's last two
  floods. Events come in clusters, as the Dec 9 probe lines did.
- "Between floods" has more events a minute than "unstressed", but the flood runs and the
  unstressed runs were made at different hours of one day on a host whose state was not
  recorded beyond `free -m`, and the four runs above carry the difference.
- Host swap in use was 875 to 948 MB in every run with an event but one. The one:
  `baseline-20261210T102240Z` run2, 347 MB before and 371 MB after, under the standing
  500 MB limit, has a slow stretch at 117.96 to 118.44 s (seven sample gaps to 28.1 ms, ticks
  at most 16.0 ms, a window 15.0 ms old). So an event occurred with swap under the limit;
  with one such run, nothing can be said about how the rate depends on swap.
- Arrival on the host comes every 20 ms (every second sample), with unloaded gaps to
  147 ms: a stop of 21 to 40 ms is at the edge of what arrival can show, and "arrival paused
  with it" adds little to the guest's own stamps.

### The clock

Arrival minus `tNs` moves within a run by up to 6456 ms (`events-8000` run1; the two runs of
that step lasted 126.5 and 126.3 s by the guest's stamps for 120 s on the host). The movement
does not come in steps at the events: the steps across all events of a run add up to at most
65 ms (in that same run, whose offset moves about 51 ms in every second anyway), and the
largest change between two consecutive telemetry lines is 28 ms or less in every run with an
event (larger only in two runs with none: 127 and 83 ms). In no event does the offset step by the length of
the pause: the guest's clock ran on through every one of them. Why the two clocks move
against each other is not answered here.

### Host probe series (2026-12-11)

History: on Dec 10 this series was owed and not started, because the host had 1101 MB of swap
in use at the decision (17:41 UTC), above that day's limit of 1000 MB; no run was made with a
host probe on any day but Dec 9, so none of the 17 events above has a host record.

**How it was made.** One `make measure-events` series (5 runs of 120 s, 10 floods a run at 20
requests per 10 ms), started 2026-12-11 04:07:13 UTC, 3 min 42 s after a laptop restart
(`uptime -s`: `2026-12-11 04:03:31`), with a host-side probe running beside it from before the
series' guest start to after its last run. `SWAP_LIMIT_MB=1000` (the project owner's line for
Dec 11; standing limit 500 MB). Two other agent sessions were open on the host. `free -m`
before the series and after it:

```
               total        used        free      shared  buff/cache   available
Mem:            7614        3620         529          15        3772        3993
Swap:           2048           0        2048

Mem:            7614        3786         282          15        3852        3827
Swap:           2048           0        2048
```

Swap in use was 0 MB at both readings of every run. 5 VALID of 5 attempts, none VOID or
REFUSED, 50 floods, 200000 requests sent and refused, no run Failed.

The probe is the Dec 9 host probe (a loop that sleeps 2 ms; kept outside the repository) with
five changes: (1) every stamp is the host's `time.monotonic_ns()`, the clock of the series'
own host stamps; (2) when the QEMU process goes away it reads the pid file again every 200 ms
and writes `P <ns> <pid>` when it names a live process; (3) `A <ns>` every 10 s; (4) once a
second, when not all zero, `M`: the growth of QEMU's major faults and of the host's `pswpin`
and `pswpout`; (5) no load-average line. Unchanged: `S <ns> <late us>` when the loop woke more
than 10 ms after its last wake; `Q <ns> <wait us> ...` when the run-queue wait of a QEMU thread
(`/proc/<pid>/task/<tid>/schedstat`, second field) grew by more than 5 ms in one 50 ms sample.
It reads the pid file and `/proc`, and writes its own log only.

**How it was read** (`tests/stall_cases.py --host-probe`; rules fixed before the series). An
event's interval, first gap's start to last gap's end, is put on the host clock by the run's
own telemetry lines (arrival of the last line stamped at or before its start, of the first
stamped at or after its end; no run-wide offset) and widened by 60 ms on each side: the
event's host window. An `S` line covers its lateness up to its stamp, a `Q` line the 60 ms up
to its stamp. Host word: `host late` (an `S` cover overlaps the window), `QEMU thread waited`
(a `Q` cover does), `both`, `neither seen`, `no probe record` (no probe line within 15 s, or
the probe was not watching that run's QEMU process).

**The probe's log.** 65 `A` lines, 10.000 to 10.002 s apart, from 26 s before run 1's first
telemetry line to 9 s after run 5's stop; `P` for the series' QEMU process 24 s before run 1's
first telemetry line, none after; **0 `S` lines, 0 `Q` lines, 0 `M` lines** in the 599 s of
the five runs' host intervals. Read from `/proc` 4 minutes after the series (some busy loops
of the session's own had run on the host in between): since the guest's start the two vCPU
threads had waited for a CPU 56.0 and 51.4 ms in all, over 435 thousand and 387 thousand
times on a CPU, and QEMU's main thread 6.7 ms.

**1. Every event against the probe** (QEMU guest times on a laptop; host figures are the laptop's own)

| run | at s | class | verdict | largest gap ms | host window ms | host word | largest S lateness ms | largest Q wait ms | M lines within 1 s |
|---|---:|---|---|---:|---:|---|---:|---:|---:|
| run4 | 101.833 | between floods | not decided | 24.68 | 148.1 | neither seen | - | - | - |

The event: one tick spacing of 24.68 ms (101.808 to 101.833 s), 0.20 s before the tenth
flood's start; hand-sim's samples at most 17.69 ms apart across it ("neither paused nor on
time"), its wait for the reply 0.16 ms at most; telemetry arrival gap on the host 28.1 ms at
that line. Checked by hand against the raw files: the window is 705327.8 to 705475.9 ms on the
host clock, and the probe's only lines within 15 s of it are three `A` lines.

**2. Per class, all five runs** (per run: `build/measure/events/host-probe.md`)

| class | events | seconds | S lines | Q lines | S or Q overlapping no event's window |
|---|---:|---:|---:|---:|---:|
| first 2 s of a run | 0 | 10.0 | 0 | 0 | 0 |
| in a flood | 0 | 99.5 | 0 | 0 | 0 |
| after a flood (1000 ms) | 0 | 50.0 | 0 | 0 | 0 |
| between floods | 1 | 435.3 | 0 | 0 | 0 |
| all classes | 1 | 594.7 | 0 | 0 | 0 |

**3. Verdict word against host word, events**

| verdict | host late | QEMU thread waited | both | neither seen | no probe record | all |
|---|---:|---:|---:|---:|---:|---:|
| whole guest | 0 | 0 | 0 | 0 | 0 | 0 |
| one CPU | 0 | 0 | 0 | 0 | 0 | 0 |
| one process | 0 | 0 | 0 | 0 | 0 | 0 |
| not decided | 0 | 0 | 0 | 1 | 0 | 1 |
| all verdicts | 0 | 0 | 0 | 1 | 0 | 1 |

**Against Dec 10.** This series: 1 event in 594.7 s (0.10 a minute) on a host with 0 MB of
swap in use; between floods 1 in 435.3 s, in a flood 0 in 99.5 s. The count over all runs of
Dec 10: 17 in 5772 s (0.18 a minute); in a flood 3 in 426 s, between floods 10 in 1966 s. The
Dec 10 events series of the same kind, renamed by the series script to
`build/measure/events-20261210T133118Z`, was made with 875 MB of swap in use. No stop of
both CPU 0 streams, no slow stretch and no `whole guest` or `one CPU` event occurred in this
series; the largest tick spacings of the five runs were 14.19, 11.29, 17.81, 24.68 and
15.55 ms.

**What it is worth.** One series, one day, one event, and that one of the weakest kind. For
that event the probe saw the Linux host's loop on time and no QEMU thread waiting 5 ms for a
CPU. The series says nothing about what the host did at stops or slow stretches like those of
Dec 10, since none occurred; it does not show that such events need a host short of memory
(one series against one day). `S` sees the WSL2 Linux side standing still, not why, and not
the Windows host beneath it; `Q` sees waiting for a CPU, not a thread blocked inside the host
kernel; a pause with neither is below this probe, which is not proof that it began inside the
guest. That the probe can write an `S` line was checked after the series (stopped for 50 ms
by a signal: `S` with 53.6 ms); a `Q` line was not provoked (32 busy loops for 5 s on the
8-CPU host beside an idle guest gave none); the Dec 9 logs made by the same lines of code hold
`Q` lines. In the log all QEMU threads carry the same name, so a `Q` line would name the
thread by its id only.

### Finding

**cause bounded: not the event-request flood in 14 of the 17 events (13 with no flood running,
and C1, which began before its flooder existed), and not one thing: stops of 20 to 43 ms of
everything stamped on CPU 0, one of them with a message handled in the middle, and slow
stretches of up to 0.5 s in which the ticks keep coming and everything below them is late on
both CPUs; in none did the guest's clock stand still; open: whether the host was late or a
QEMU thread waited at those moments (no host record exists for any of the 17; the probe
series of Dec 11 had one event, a single tick spacing of 24.68 ms, and at it neither was
seen; it had no stop and no slow stretch, so for those the question stays open), what CPU 1 did
during the stops (nothing there has a stamp), and whether the three stops in `max` run1's last
two floods are the flood's doing.**

- **Why the disturbance of run1's fifth flood began before the flood and not during it.**
  Because it was not that flood's: it was a slow stretch that was already running when the
  flooder was started, it made that flooder's own start 93 ms late, and it went on for a
  quarter of a second into the flood. Read from the records: hand-sim's waits for replies
  rise from 51.93 s and its first late sample is at 51.957 to 51.982 s; the flooder's own
  start stamp is 52.107 s, 10.098 s after the fourth flood's, where every other spacing of
  that series' 45 is 9.973 to 10.008 s. Inferred: the loop that starts the floods sleeps 10 s
  between two starts and writes no stamp, so its sleep cannot have ended before about
  52.00 s; the flooder did not exist until then, 50 ms or more after the stretch began.
  Whether the flood made the stretch longer or worse than it would have been cannot be read:
  one case. The other 49 floods of that series and the 20 floods of the ladder's 2000 step
  show no such stretch.
- **Whether any event can be laid to the flood.** None can. Of the fifteen events in flood
  runs eleven have no flood running and C1 began before its flood. The three stops inside floods
  (C8) are all in one run, at the back-to-back rate, in its last two floods; stops of the same
  shape occur with no flood (C2, C4, C9), the other 18 floods of that step have none, and
  the 20 floods at 16000 a second have none. They may be the flood's doing or not.
- If a stop is to be told apart further (`one CPU` in C2; CPU 0 as a whole in C4, C8, C9),
  the kernel trace is the tool that says who ran on which CPU; a pause of the whole guest
  shows in it only as a hole. The probe at priority 63 on each CPU would say whether a CPU
  ran at all, and changes what is measured. Neither was run here.

**For D6** (facts of the Dec 11 host probe series; no proposal). Events with host word
`neither seen` and a verdict of `one CPU`, `one process` or `not decided`, where a kernel
trace could say who ran: 1 (`not decided`; one tick spacing of 24.68 ms between floods).
Events with `host late` or `both`, which a guest trace shows only as a hole: 0. Events in a
flood: 0 in 99.5 s of 50 floods. The 17 events of Dec 10 have no host record and are in
neither count.

### Not examined

- The host at any of the 17 events (above).
- What the guest does in a stop: no trace, no probe in the guest.
- Why a message was handled in the middle of C2's pause while two timed wake-ups on the same
  CPU were not delivered until its end.
- Why the supervisor's ticks come on a shifted grid after a stop of more than two periods
  (C2, C8) and on the old grid after C3.
- Whether the events of the 8000 and `max` steps have to do with those rates: both steps'
  events are mostly outside the floods, the 16000 step between them has none.
- Runs below 30 s were counted like the others; the first 2 s of a run are their own class
  and hold 2 events, both in one run.
- The rule's thresholds (20 ms, 500 ms, 15 ms, 5 ms, 10 ms) were fixed before the count and
  not varied.

## Source receipts: age at admission and registry depth (2026-12-11)

**Status: two full series with the window registration in the pipeline. Baseline: 5 valid runs
of 5 in 5 attempts. Starvation load: 5 valid runs of 5 in 5 attempts, 50 loads, all accepted.
None VOID, none REFUSED, no run Failed. Host swap in use 3 MB at every reading.**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`. None is a hardware figure, none is a worst case, and no limit is chosen
here: `receiptMaxAgeMs` (100) and `receiptCapacity` (16) are as they were, both still marked
PROVISIONAL in `common/params.toml`. (That was the state on the day of the series. Both have
since been set as chosen values: "Limits chosen", "Source receipts".)

### How it was measured

- `make measure` and then `make measure-load`, as in the two sections of 2026-12-10 with those
  names: each restarts the guest, five runs of 120 s; the load series has 10 times `faultctl
  flood` per run (2000 ms at FIFO 15 on CPU 1). Code at `1eb8917` plus the change described
  here (the revision line of both `series.txt` says "uncommitted changes").
- In every one of the 10 runs the supervisor's ready line reads `receipts: required`, and its
  exit line reads `0 registrations not stored`. emg-resmgr registers each window with the
  supervisor before it answers the classifier's read; the classifier cites the id it was
  handed.
- New in the supervisor, for the record only: when the run control checks the receipt a
  command cites, it writes down two numbers that no decision reads (`rc::Effects` in
  `supervisor/run_control.h`): the age of the cited window as the admission rule computes it
  (`now` minus the window's `newestNs`, the moment emg-resmgr completed the window's last
  hop), and how many registrations were stored after the cited one. The wrapper keeps them
  with the step log and writes one line per command input into `<prefix>.meas` at exit.
  `tests/measure_report.py` reads those lines.
  (In the binaries of these two series the command lines stood between the force lines; they
  were moved behind them afterwards, because a scenario's reader walks the force lines. The
  numbers written are the same; the series were not run again.)
- **3e Receipt age at admission**: that age, for every admitted command. It is the quantity
  `receiptMaxAgeMs` is compared with. Beside it: how every command input was answered, and the
  ages of the commands answered `receipt expired`.
- **3f Receipts behind at admission**: registrations stored after the cited one. 0 means the
  command cited the newest receipt in the registry. `receiptCapacity` bears on it: a receipt
  that is `receiptCapacity` or more behind has been evicted and is answered `receipt unknown`.
- **3c** as before: the classifier's own `ageUs`, last hop completed to just before the send.
  3e and 3c of one command start at the same moment (emg-resmgr's `completedNs`); 3e ends
  later, at the supervisor, after the send has been received.
- Under the load both go to the three classes by the supervisor's stamp of the command.
- Reports: `build/measure/baseline/report.md` and `build/measure/load/report.md`, copied as
  `build/measure/baseline-20261211T043812Z` and `build/measure/load-20261211T044819Z`.

### Environment of the day

Guest `QNX 8.0.0 2026/10/30 x86pc x86_64`; QEMU 8.2.2 with KVM, 2 vCPU, 1G; host Linux
5.15.167.4 (WSL2). Baseline series started 2026-12-11T04:38:12Z, load series 04:48:19Z, each
on a fresh boot of the guest. `free -m` on the host, MB:

```
before the baseline series
               total        used        free      shared  buff/cache   available
Mem:            7614        4176         479          15        3265        3437
Swap:           2048           3        2044
after it, before the load series
Mem:            7614        4297         230          15        3394        3316
Swap:           2048           3        2044
after the load series
Mem:            7614        4321         227          15        3373        3292
Swap:           2048           3        2044
```

At the readings before and after each run: swap used 3 MB, available 3261 to 3472 MB. The
void rule was the standing one (swap above 500 MB or less than 1500 MB available). On
2026-12-10 the same two series ran with 801 to 879 MB of swap in use.

### Figures

**3e Receipt age at admission, admitted commands. QEMU guest times on a laptop, microseconds**

| series, class | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| baseline, all 5 runs | 11615 | 157 | 425 | 822 | 2845 | 5535 |
| load, in a load | 0 | - | - | - | - | - |
| load, after a load (the 1000 ms after its end) | 799 | 242 | 429 | 763 | 3355 | 3355 |
| load, between loads | 8599 | 159 | 408 | 821 | 1507 | 6585 |

Per run, the largest: baseline 5535, 3562, 2671, 3150, 3439; between loads 4158, 2405, 6585,
1507, 2425; after a load 3355, 820, 730, 880, 1154. Of the 21013 admitted commands of both
series, 98 had an age above 1 ms, 30 above 2 ms, 2 above 5 ms (5535 and 6585), none above
10 ms.

**3e How the command inputs were answered. QEMU guest times on a laptop; counts**

| series, class | commands | admitted | receipt expired | every other answer |
|---|---:|---:|---:|---:|
| baseline, all 5 runs | 11615 | 11615 | 0 | 0 |
| load, in a load | 0 | 0 | 0 | 0 |
| load, after a load | 849 | 799 | 50 | 0 |
| load, between loads | 8599 | 8599 | 0 | 0 |

"Every other answer": not checked, no receipt cited, receipt unknown, receipt already used,
window stamped in the future, window not later than the last one cited.

**3e The commands answered `receipt expired`. QEMU guest times on a laptop**

| | value |
|---|---:|
| loads | 50 |
| loads with exactly one command answered `receipt expired`, stamped in the load or in the 1000 ms after it | 50 |
| loads whose first command after the load's end was answered `receipt expired` | 50 |
| loads whose first command after the load's end was admitted | 0 |
| receipt age of those 50 commands, smallest | 1953.2 ms |
| the same, largest | 2002.7 ms |
| the same age minus the classifier's own age for that window (3c), smallest, median, largest | 37, 111, 223 microseconds |

**3f Receipts behind at admission. QEMU guest times on a laptop; counts of commands**

| series, class | admitted | 0 behind | 1 or more behind | largest | largest, found and not admitted | `receipt unknown` |
|---|---:|---:|---:|---:|---:|---:|
| baseline, all 5 runs | 11615 | 11615 | 0 | 0 | - | 0 |
| load, after a load | 799 | 799 | 0 | 0 | 0 | 0 |
| load, between loads | 8599 | 8599 | 0 | 0 | - | 0 |

**3c Window age at the send, with and without the registration. QEMU guest times on a laptop,
microseconds**

| series, class | day | count | smallest | median | 99th | 99.9th | largest |
|---|---|---:|---:|---:|---:|---:|---:|
| baseline | Dec 10, no registration | 11627 | 37 | 71 | 192 | 656 | 1173 |
| baseline | Dec 11, with registration | 11615 | 114 | 278 | 566 | 2505 | 3442 |
| load, between loads | Dec 10, no registration | 8748 | 37 | 70 | 160 | 674 | 973 |
| load, between loads | Dec 11, with registration | 8599 | 118 | 267 | 558 | 1328 | 5770 |
| load, after a load | Dec 10, no registration | 788 | 39 | 70 | 1992441 | 2002206 | 2002206 |
| load, after a load | Dec 11, with registration | 849 | 144 | 296 | 1993943 | 2002614 | 2002614 |

After a load on Dec 11: 50 of the 849 samples are the first window after each load, 1953.1 to
2002.6 ms; the largest of the other 799 is 3249 microseconds (Dec 10: 513).

### What the figures say, as facts

- The age the admission rule sees for a command of a scheduled classifier was at most 6.59 ms
  in 21013 admitted commands; its median was 0.41 to 0.43 ms. `receiptMaxAgeMs` is 100 ms.
- Every one of the 50 loads was followed by exactly one command answered `receipt expired`:
  the first command after the load, citing the window the classifier had held through it,
  1953 to 2003 ms old at admission. None was admitted. The owner's condition of Dec 10 (sheet
  D2: the receipts must refuse the 2 s old first window after a load) held in 50 of 50.
- Nothing else was refused in either series: every other command input was admitted. In the
  baseline no command was refused at all.
- Every admitted command, and every expired one, cited the newest receipt in the registry (0
  behind). No command was answered `receipt unknown`. During a load the classifier does not
  read, so emg-resmgr registers nothing for it and the window it held is still the newest
  when it is cited.
- Between the admitted ages (at most 6.59 ms) and the refused ones (at least 1953 ms) no
  receipt age was seen in these two series. T5gd saw 0.97 to 1.00 s for the first window
  after a 1000 ms freeze of the classifier (7 scenario runs, classifier's own age).
- With the registration the classifier's own window age (3c) is larger than on Dec 10: median
  278 against 71 microseconds in the baseline, largest 3.44 against 1.17 ms. The two days
  differ in more than the registration (another boot, 3 MB against 801 to 879 MB of host swap
  in use, code 21 commits apart), so the difference is not shown to be the round trip alone.
- For one command, the supervisor's age is the classifier's age plus the send: 20 to 1548
  microseconds more over the admitted commands of the load series (median 134).

### Limits

- Two series, one laptop, one day, one boot of the guest per series, five valid runs of 120 s
  each. "Largest" is the largest seen in 21013 admitted commands, nothing more. No worst-case
  claim and no hardware claim.
- One load shape only (2000 ms at FIFO 15 on CPU 1). No shorter pause of the classifier was
  measured here: nothing in these series lies between 6.59 ms and 1953 ms, so they do not show
  how the rule answers a window that is, say, 60 or 150 ms old.
- Not rerun with the registration: the event-request flood series (whose 3c went up to
  3.00 ms without it), the ladder, the starvation trace, the host-arrival figures of the flood.
- The receipt age is computed from two readings of the guest's clock in two processes
  (emg-resmgr's `completedNs`, the supervisor's `now` when it handles the command). A freeze
  of the whole guest shows in it only if the guest's clock runs on through the freeze.
- The supervisor's `now` is taken when it handles the command, not when the command was sent;
  time a command waits for the supervisor counts into its receipt age.
- 3f counts registrations of the one source session. Only one classifier read `/dev/emg` in
  these runs; a second reader with `-R` semantics does not exist.
- The limits of the baseline and load sections hold here too.
- No limit is chosen in this section. On the day of the series the two values went to the
  owner for a decision; what was decided is in "Limits chosen", "Source receipts".

## Baseline repeated at the G3 gate (2026-12-11 and 2026-12-14)

**Status: two more baseline series (`make measure`), each 5 valid runs of the 5 wanted in 5
attempts, none VOID, none REFUSED, with the standing 500 MB swap limit. In both, the largest
value of several quantities is above the largest value the sections above give for the
baseline. No limit is changed here.**

Every figure in this section is a QEMU guest time on a laptop, taken from the guest's
`CLOCK_MONOTONIC`. None is a hardware figure and none is a worst case. The series of Dec 10
and Dec 11 in the sections above are left as they were written.

### Environment of the day

| Item | Dec 11 | Dec 14 |
|---|---|---|
| Revision | `0bf3567` | `0bf3567` |
| Series started | gate day, before the gate's check | 03:29 UTC |
| Host | the laptop of the table at the top | the same; last restarted 2026-12-13 16:31 UTC, so not on the day; other agent sessions were open on the host during the series |
| QEMU, guest | as in "Baseline, unloaded pipeline" | QEMU 8.2.2, KVM nested under WSL2, 2 virtual CPUs, 1 GB; QNX 8.0.0 x86_64, started fresh by the series |
| Host memory | not kept | swap 7 MB in use at every reading; 2821 to 3077 MB available |
| Report | written over by the later series; only the four largest values below were recorded at the time | `build/measure/baseline/report.md` of the day (not in the repository) |

### Figures

Largest value over all 5 valid runs of each series. "Documented" is the largest baseline value
in the sections above: Dec 10 for 1, 2a, 2b, 3a, 4a and 5a; Dec 11 (with the window
registration in the pipeline) for 3c and 3e.

| Quantity | Documented | Dec 11 | Dec 14 |
|---|---:|---:|---:|
| 1 Force age, microseconds | 1538 | not recorded | 1137 |
| 2a Force cadence at the source, microseconds | 13610.1 | not recorded | 19276.8 |
| 2b Force cadence at the supervisor, microseconds | 13875 | 19.7 ms (recorded as "force cadence", 2a or 2b not said) | 18967 |
| 3a Command gap, consecutive hops, microseconds | 53245 | 55.9 ms | 55661 |
| 3c Window age at the send, microseconds | 3442 | 4655 | 5880 |
| 3e Receipt age at admission, microseconds | 5535 | 6024 | 7645 |
| 4a Command-to-application delay, every command, microseconds | 6349.9 | not recorded | 9723.2 |
| 5a Tick lateness, spacing minus the period, microseconds | 6474 | not recorded | 3994 |

Dec 14, over all 5 valid runs (microseconds):

| Quantity | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| 1 Force age | 59984 | 1 | 2 | 16 | 167 | 1137 |
| 2a Force cadence at the source | 59984 | 3977.9 | 9998.8 | 10256.1 | 11349.3 | 19276.8 |
| 2b Force cadence at the supervisor | 59979 | 3981 | 9999 | 10261 | 11429 | 18967 |
| 3a Command gap, consecutive hops | 11508 | 42679 | 50001 | 50579 | 51758 | 55661 |
| 3c Window age at the send | 11628 | 96 | 301 | 594 | 1703 | 5880 |
| 3e Receipt age at admission | 11628 | 129 | 450 | 877 | 2433 | 7645 |
| 4a Command-to-application delay, every command | 11628 | 53.1 | 5268.8 | 8879.3 | 9110.0 | 9723.2 |
| 5a Tick lateness, spacing minus the period | 59981 | -3897 | -1 | 204 | 774 | 3994 |

### What the figures say, as facts

- On Dec 14 the largest values of 2a, 2b, 3a, 3c and 3e are all in run 2, the run that also
  has the series' largest force age (1137). The largest 4a is in run 4 (9723.2), whose median
  is 8674.9; the medians of the other four runs are 4417.7 to 6341.4.
- Medians and 99th percentiles of 1, 2a, 2b, 3a and 5a are within a few microseconds to a few
  tens of microseconds of the Dec 10 baseline. The median of 4a is 5268.8 against 3797.7 on
  Dec 10; Dec 10 was taken before the window registration was in the pipeline.
- All 11628 commands of Dec 14 were admitted; none was answered `receipt expired`. No run
  had a timer overrun or a command with no application seen. The largest tick spacing was
  13994, below the 16474 of Dec 10.
- The four quantities recorded on Dec 11 were above the documented value on both days.
  Window age at the send and receipt age were higher on Dec 14 than on Dec 11; force cadence
  and command gap were within 0.8 ms of Dec 11.
- Against "Limits chosen": two rows name a largest figure that Dec 14 exceeds. Window age at
  the send outside a load, 3.00 ms there, was 5.88 ms: 400 / 5.88 = 68 times for
  `kDefaultRingHops` in place of 133. Receipt age at admission, 6.59 ms there, was 7.65 ms:
  100 / 7.65 = 13 times for `receiptMaxAgeMs`. The figures named for `forceMaxAgeMs`
  (29.36 ms and 35.16 ms, in the event-flood series) and for the command-to-application
  delay (21.70 ms) are not exceeded.
- Decided by the project owner on 2026-12-14, after reading the figures above: the higher
  largest values are taken as spread of the QEMU setup and recorded here; their cause is not
  looked for. Every limit keeps its value. For the two rows named above the margins are now
  68 times and 13 times; the tables of "Limits chosen" are left as they were written.

### Limits

- Two series of five runs of 120 s, each on one boot of the guest. The largest of a column is
  the largest seen in those runs, nothing more.
- Of the Dec 11 series only four largest values were kept. Which runs they came from, the
  other quantities and the host's memory that day cannot be read back.
- The Dec 14 host was not a clean one in the sense of the gate rule: it had not been
  restarted that day and other agent sessions were open. What those sessions did to the
  figures was not examined. Swap in use was 7 MB throughout.
- Why the largest values are higher than on Dec 10 and Dec 11 was not examined. Run 2 of
  Dec 14 was not read against the host probe or a kernel trace.
- The limits of "Baseline, unloaded pipeline" apply here as well.

## Limits chosen (2026-12-10)

The project owner set these limits on 2026-12-10 after reading the sections above. Every one
keeps the value it already had; what is new is that each is now a chosen value with its margin
written here. What the margins rest on, and no more than this: QEMU guest times, and arrival
times on the host, on one laptop on one day; five valid runs of 120 s per series; 801 to 879 MB
of host swap in use throughout, above the standing 500 MB mark, with its effect on the figures
not examined. "Largest" is the largest value seen in those runs, never a worst case, and
nothing here is a claim about hardware. The host figures H1 to H5 were taken with no bridge and
no browser running. The event flood was of refused requests only.

| Limit, where it lives | Value | Largest figure seen that bears on it (section) | Margin |
|---|---|---|---|
| `forceMaxAgeMs`, `common/params.toml` | 100 ms | Longest gap between two force samples at the supervisor 29.36 ms (2b); longest tick spacing 35.16 ms (5a plus the 10 ms period). Both between floods in "Under an event-request flood", in different runs. Baseline: 13.88 ms and 16.47 ms. | 100 / 29.36 = 3.4 times, 100 / 35.16 = 2.8 times. Had both met at one moment: 29.36 + 35.16 = 64.52 ms, 35.48 ms under the limit (1.5 times). |
| The same, as the age of a sample when it is handled | 100 ms | Force age 1.54 ms (baseline, quantity 1); 3.04 ms in the later load series named under "Arrival on the host", Limits. | 100 / 3.04 = 33 times. |
| `STALE_AFTER_MS`, `host/dashboard.html`; `RESTART_STATUS_MAX_AGE_MS`, `host/bridge.py` | 1000 ms each | Longest status gap (H2) 292.3 ms, in an event flood; 270.0 ms outside floods; 262.4 ms baseline. No H1, H2 or H3 gap above 500 ms in any series. | 1000 / 292.3 = 3.4 times, 707.7 ms to spare. The status period is 250 ms: with two status lines in a row missing the gap is about 750 ms (810 ms at the longest period seen, 270 ms) and still inside. |
| `LATE_AFTER_MS`, `host/bridge.py` | 500 ms | Events lateness (H4) 123.6 ms baseline, 231.3 ms under the CPU load ("Arrival on the host"). Under the event flood 791.2 ms in a flood, 1017.8 ms after one, 1030.0 ms between floods. | 500 / 123.6 = 4.0 times; 500 / 231.3 = 2.2 times, 268.7 ms to spare. Under the event flood there is no margin and none is wanted: see below. |
| Event ring capacity, `EventRing::kMaxCapacity`; batch size, `kEventBatchMax`; read rate: `kEventReadsPerTick` in the supervisor, one request per 10 ms loop in the launcher | 1024 entries; 16 per request; 4 ring reads per tick allowed, 1 made | Table F: no `lost` range between floods; `event requests throttled` 0 in every run. In a flood 2000 entries a second are made and 16 x 100 = 1600 a second are read: 4030 of 199720 entries lost (about 80 of 4000 a flood, 2.0%). | Outside a flood: nothing lost in the series. The supervisor allows 4 reads per tick and the launcher makes 1, so the supervisor's limit was never what bound (4 times). In a flood of this rate: no margin, by 400 entries a second. |
| `kDefaultRingHops`, `emg-resmgr/replay.h` | 8 hops, 400 ms of signal | Window age at the send (3c) outside a load: at most 1.17 ms baseline, 3.00 ms in the event-flood series. A reader beside the 2000 ms load lost no hop (`docs/scheduling.md`, arms B and C). The starved classifier lost hops in every load: one window marked `overrun` per load. | 400 / 3.00 = 133 times against a classifier that is scheduled. A classifier kept off its CPU for 2000 ms is 5 times the ring behind, and there the ring is meant to run over. |
| Command-to-application delay (quantity 4a) | no limit set | 21.70 ms, one flood of one run; otherwise 12.56 ms (between floods), 9.94 ms (after a CPU load), 6.35 ms (baseline). | None: the figures are a record. No constant and no check exists for this delay. |

Notes to the rows:

- **`forceMaxAgeMs`.** The supervisor applies it twice: to a sample's own age when the sample
  is handled, and on every tick to the time since the last sample. A force signal that stops
  is therefore noticed within the limit plus one 10 ms tick, about 110 ms.
- **The two 1000 ms limits** are kept equal on purpose: the page calls a status stale at the
  same age at which the bridge refuses to pass a restart on. The launcher does not rely on
  either; it checks the age of the status again against its own `kControlStatusMaxAgeMs`.
- **`LATE_AFTER_MS`.** Under the event flood 1910 of 8040 events lines in a flood, 3669 of 3976
  after one and 216 of 673 between floods were above 500 ms. The launcher was then behind with
  the ring, and telling the page so is what the mark is for. Part of the lateness figure is the
  slow movement between the guest's clock and the host's (H5, up to 809 ms within a run in that
  series, 234 ms without a flood); its cause was not examined, so how much of a lateness above
  500 ms is delay is not known.
- **Ring, batch and read rate** stay although a flood overruns them, because every entry that
  was made in a flood was the record of a refused request: no change of mode fell in a flood.
  What kind of entry a `lost` range held cannot be read from the range, and the page is told of
  every range.
- **Guest stalls.** The guest has been seen to stand still on a host short of memory. The
  Dec 9 probe logs show one freeze of 214 ms on both CPUs at once, and pauses of 204, 271
  and 439 ms on CPU 0's probe alone, with nothing beside them on CPU 1 (see "The
  disturbances"). `CLAUDE.md` gives 0.1 to 1.5 s for the whole guest; the logs read here
  support no whole-guest figure above 214 ms. Such a stall is
  longer than `forceMaxAgeMs` and fails the run. The limit is not raised to cover it: the run
  is kept with its logs, said to be a stall, and run again, and it never counts as a pass.

Not covered by any margin above:

- The bridge and the browser. No figure has them in it, so a gap at the page can be longer
  than the gap measured at the host's readers.
- An event-request flood that the supervisor answers, at any rate; a flood of refused requests
  at another rate, from several senders, or together with the CPU load.
- Refused requests are not throttled: each costs the supervisor a ring entry and a log line.
- Why the guest's and the host's clocks move against each other.
- The first window a classifier sends after a 2000 ms load is about 2 s old when sent. Since
  the window registration is in the pipeline its command is refused as expired (see "Source
  receipts" below). The classifier still sends it; nothing on the sender's side skips it.
- The kernel was traced under the CPU load only, not under the event flood.
- Execution time. Every limit is a limit on elapsed time by the guest's or the host's clock;
  none says anything about a supervisor that is not scheduled.

### Source receipts (2026-12-11)

The project owner set the two source-receipt limits on 2026-12-11, a day after the limits
above and on other series. Each keeps the value it already had; what is new is that each is
now a chosen value with its margin written here. What the margins rest on, and no more than
this: QEMU guest times on one laptop on one day; two series with the window registration in
the pipeline (baseline and starvation load), five valid runs of 120 s each, one boot of the
guest per series; 3 MB of host swap in use at every reading. "Largest" is the largest value
seen in the 21013 admitted commands of those runs, never a worst case, and nothing here is a
claim about hardware. The figures are those of "Source receipts: age at admission and registry
depth", tables 3e and 3f.

| Limit, where it lives | Value | Largest figure seen that bears on it (section) | Margin |
|---|---|---|---|
| `receiptMaxAgeMs`, `common/params.toml` | 100 ms | Receipt age at admission (3e), admitted commands: 6.59 ms between loads, 5.54 ms baseline, 3.36 ms after a load. On the other side, the ages the limit has to refuse: the first command after each 2000 ms load, 1953.2 to 2002.7 ms, 50 of 50 answered `receipt expired`, none admitted. | Above the admitted ages: 100 / 6.59 = 15.2 times, 93.41 ms to spare. Below the refused ones: 1953.2 - 100 = 1853.2 ms under the youngest, which is 19.5 times the limit. |
| `receiptCapacity`, `common/params.toml` | 16 receipts | Receipts behind at admission (3f): 0 for every one of the 21013 admitted commands and for the 50 expired ones. `receipt unknown` 0. Registrations not stored 0 in all 10 runs. | No admitted command needed more than the newest receipt. The age limit bounds what can be needed: a window is registered every 50 ms hop, so at most 100 / 50 + 1 = 3 receipts are not yet expired at one moment; 16 / 3 = 5.3 times. 16 receipts are 16 x 50 = 800 ms of windows. |

Notes to the rows:

- **`receiptMaxAgeMs`, the comparison.** It is strict: a receipt is expired when its age is
  above the limit, so an age of exactly 100 ms is admitted and 1 ns more is not. The host test
  of the run control has both cases (`tests/run_control_test.cpp`).
- **What a refusal does.** A command that is not admitted becomes the input `rejected`, the
  same input as a malformed command; `docs/correspondence.md` says what that input does. The
  limit fails no run.
- **The old first window after a load.** The window a classifier held while it was kept off
  its CPU for 2000 ms is refused by this limit and by nothing else. The classifier still sends
  it; nothing on the sender's side skips it. The scenarios also saw a first window 0.97 to
  1.00 s old after a 1000 ms freeze of the classifier (scenario figures, the classifier's own
  age, seven runs): the limit lies about 870 ms below the youngest of those.
- **`receiptCapacity`, what it decides.** With more places than receipts that can be
  unexpired, the capacity does not decide whether a command is admitted. It decides only how
  an old citation is answered: `receipt expired` while the receipt is still held, `receipt
  unknown` once it has been evicted. Both are refusals.
- **What the age is.** It is computed from two readings of the guest's clock in two processes
  (emg-resmgr when the window's last hop is complete, the supervisor when it handles the
  command). The time a command waits for the supervisor counts into it.

Not covered by these two margins:

- Ages between 6.59 ms and 1953 ms. None was seen in the two series, so no run shows how a
  window that is 60 or 150 ms old fares; only the host test stands at the boundary.
- Any load shape other than 2000 ms at FIFO 15 on CPU 1.
- The event-request flood, the ladder and the starvation trace: none was run again with the
  registration in the pipeline.
- More than one reader of `/dev/emg`. The registry held the receipts of one source session
  with one classifier reading.
- Where a command came from. A receipt shows that a fresh window was available to the
  producer, not that the command was computed from it.
