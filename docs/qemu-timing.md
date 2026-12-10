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
below. Force age under the classifier starvation load: the section "Under the starvation load"
below it. The other quantities under load, and any deadline measurement, have not been made yet.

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
with another (`SWAP_LIMIT_MB`); the script writes the limit into every run's record and the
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
- Baseline only: no load, no starvation, no flood, no fault. Force age under the starvation
  load is in the next section; everything else under load is T5id.
- Resolution of the stamps: see the clock table. The timer behind the tick and behind
  hand-sim's sleep is as late as the sleep figures show.
- A freeze of the whole guest (up to 439 ms was seen on Dec 9) shows in these figures only if
  the guest's clock runs on through it. That was not examined.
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

## Under the starvation load (2026-12-10): force age only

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
full distributions under load are T5id. In arms B and C the reader and, in all arms, the
5 ms watcher at FIFO 35 run on CPU 0 beside the supervisor and hand-sim.
