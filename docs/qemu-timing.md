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
below. No measurement under load and no deadline measurement has been made yet.

Priorities and CPUs of the pipeline's processes and threads, and how they were read back from
the guest's kernel: `docs/scheduling.md`.

## Baseline, unloaded pipeline (2026-12-10)

**Status: INCOMPLETE SERIES. 3 valid runs of the 5 wanted; 5 of 8 attempts were VOID because the
host's swap use rose above the limit during the series. The figures below are from those 3 runs
only and are to be replaced by a full series (`make measure` with memory free on the host).**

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

A run is VOID, and in no figure, if either `free -m` reading shows swap used above 500 MB or
less than 1500 MB available. A run whose records do not agree (sample numbers in `.times`,
`.meas` and hand-sim's `M` lines; command inputs against the classifier's sent windows) is
REFUSED, not repaired; there was none. No sample was removed from a valid run. No run Failed.

Each `make measure` writes its report anew under `build/measure/baseline/` (not committed);
the tables here were copied from that report by hand and change only when someone does so again.

### Environment of the day

| Item | Value |
|---|---|
| Date, revision | 2026-12-10, series started 10:06 UTC; code at `4e6b262` plus this task's changes |
| Host | the laptop of the table above; Linux 5.15.167.4-microsoft-standard-WSL2; another agent session was working on the host during the series |
| QEMU | 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18), KVM nested under WSL2, 2 virtual CPUs, 1 GB |
| Guest | QNX 8.0.0 x86_64, started fresh before the series |
| Pipeline | priorities and CPUs of `docs/scheduling.md`; status lines and telemetry on |
| Run length | 120 s from the launcher's start |

Host memory per run, the `Mem:` and `Swap:` lines of `free -m` as they were (MB; Mem: total
used free shared buff/cache available; Swap: total used free):

```
run1  started 2026-12-10T10:06:30Z  VALID
  before Mem:            7614        5033         531          15        2355        2580
  before Swap:           2048         347        1700
  after Mem:            7614        5115         399          15        2406        2498
  after Swap:           2048         347        1700
run2  started 2026-12-10T10:08:31Z  VALID
  before Mem:            7614        5110         401          15        2409        2503
  before Swap:           2048         347        1700
  after Mem:            7614        5053         350          14        2516        2560
  after Swap:           2048         371        1676
run3  started 2026-12-10T10:10:32Z  VALID
  before Mem:            7614        5093         307          14        2519        2520
  before Swap:           2048         371        1676
  after Mem:            7614        5178         174          14        2567        2435
  after Swap:           2048         371        1676
run4  started 2026-12-10T10:12:34Z  VOID: swap used 556 MB after the run (limit 500)
  before Mem:            7614        5177         172          14        2571        2436
  before Swap:           2048         371        1676
  after Mem:            7614        4904         493          13        2525        2709
  after Swap:           2048         556        1491
run5  started 2026-12-10T10:14:35Z  VOID: swap used 556 MB before the run (limit 500); swap used 592 MB after the run (limit 500)
  before Mem:            7614        4905         489          13        2529        2708
  before Swap:           2048         556        1491
  after Mem:            7614        4825         530          13        2564        2788
  after Swap:           2048         592        1455
run6  started 2026-12-10T10:16:36Z  VOID: swap used 592 MB before the run (limit 500); swap used 591 MB after the run (limit 500)
  before Mem:            7614        4854         497          13        2567        2759
  before Swap:           2048         592        1455
  after Mem:            7614        4863         478          13        2577        2750
  after Swap:           2048         591        1456
run7  started 2026-12-10T10:18:37Z  VOID: swap used 591 MB before the run (limit 500); swap used 589 MB after the run (limit 500)
  before Mem:            7614        4856         482          13        2580        2757
  before Swap:           2048         591        1456
  after Mem:            7614        4858         476          13        2585        2755
  after Swap:           2048         589        1458
run8  started 2026-12-10T10:20:38Z  VOID: swap used 589 MB before the run (limit 500); swap used 589 MB after the run (limit 500)
  before Mem:            7614        4858         472          13        2588        2755
  before Swap:           2048         589        1458
  after Mem:            7614        4870         455          13        2594        2743
  after Swap:           2048         589        1458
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
   the timer and the clock. Timer overruns reported by the kernel: 0 in every valid run.
6. **Clock**: what `clock_probe` saw at FIFO 20 on CPU 0 with no pipeline running.

The supervisor's stamps are in whole microseconds (truncated), hand-sim's in nanoseconds.

### Figures

**1 Force age (the wrapper's ageUs of every force input). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11997 | 1 | 3 | 35 | 229 | 535 |
| run2 | 11981 | 1 | 3 | 105 | 447 | 1328 |
| run3 | 11995 | 1 | 2 | 31 | 333 | 929 |
| all 3 valid runs | 35973 | 1 | 2 | 47 | 353 | 1328 |

**2a Force cadence at the source (hand-sim's timestamps). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11997 | 6020.1 | 9998.9 | 10297.1 | 11725.5 | 18877.3 |
| run2 | 11981 | 2402.2 | 9998.8 | 10603.0 | 16909.3 | 28096.5 |
| run3 | 11995 | 5929.3 | 10000.1 | 10321.9 | 11603.0 | 14787.3 |
| all 3 valid runs | 35973 | 2402.2 | 9999.2 | 10355.5 | 12912.8 | 28096.5 |

**2b Force cadence at the supervisor (its stamps). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11996 | 6231 | 9999 | 10307 | 11860 | 18829 |
| run2 | 11980 | 2354 | 9999 | 10669 | 16343 | 28298 |
| run3 | 11994 | 5944 | 10000 | 10326 | 11822 | 14643 |
| all 3 valid runs | 35970 | 2354 | 9999 | 10369 | 13108 | 28298 |

**3a Command gap, windows of consecutive hops. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2302 | 43429 | 50000 | 51863 | 53269 | 55838 |
| run2 | 2301 | 33205 | 50000 | 50385 | 57055 | 65141 |
| run3 | 2301 | 44966 | 50002 | 50322 | 51024 | 53824 |
| all 3 valid runs | 6904 | 33205 | 50001 | 50941 | 53269 | 65141 |

**3b Command gap across a dropped window (join, wrap, overrun). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 23 | 199751 | 199982 | 200516 | 200516 | 200516 |
| run2 | 23 | 199790 | 199981 | 200222 | 200222 | 200222 |
| run3 | 23 | 199626 | 199991 | 200104 | 200104 | 200104 |
| all 3 valid runs | 69 | 199626 | 199987 | 200516 | 200516 | 200516 |

**3c Window age at the send (classifier's ageUs). QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2326 | 39 | 66 | 502 | 1367 | 4712 |
| run2 | 2325 | 38 | 57 | 279 | 1320 | 14972 |
| run3 | 2325 | 38 | 59 | 161 | 813 | 1842 |
| all 3 valid runs | 6976 | 38 | 60 | 377 | 1367 | 14972 |

The command figures were measured with emg-resmgr as `docs/scheduling.md` describes it: it
serves the classifier's reads at the classifier's priority 10, and its timer pulse arrives at
30. Whether that matters under load is open (T5ic).

**4a Command-to-application delay, every command. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 2326 | 2651.8 | 5807.2 | 6852.2 | 8117.0 | 11410.8 |
| run2 | 2325 | 340.3 | 8566.0 | 9173.7 | 13538.5 | 18695.9 |
| run3 | 2325 | 293.9 | 809.0 | 1118.5 | 10437.0 | 15107.0 |
| all 3 valid runs | 6976 | 293.9 | 4370.4 | 9024.6 | 11410.8 | 18695.9 |

**4b Command-to-application delay, commands that changed the target. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 18 | 3744.2 | 5767.0 | 6300.9 | 6300.9 | 6300.9 |
| run2 | 18 | 550.6 | 840.6 | 9782.5 | 9782.5 | 9782.5 |
| run3 | 18 | 503.3 | 826.9 | 1033.9 | 1033.9 | 1033.9 |
| all 3 valid runs | 54 | 503.3 | 1033.9 | 9782.5 | 9782.5 | 9782.5 |

In each run 99 of 100 delays lie no more than about 1.1 ms above the run's median; between
runs the median differs (5.8 ms, 8.6 ms, 0.8 ms). That is what a fixed offset between the classifier's 50 ms hops and hand-sim's
10 ms grid, set at start, would give; the cause was not examined. The row over all runs mixes
three such offsets.

**5a Tick lateness: spacing minus the tick period. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11997 | -3497 | -1 | 227 | 670 | 3511 |
| run2 | 11993 | -6095 | -1 | 277 | 1261 | 6004 |
| run3 | 11993 | -6360 | -2 | 250 | 844 | 6522 |
| all 3 valid runs | 35983 | -6360 | -1 | 246 | 893 | 6522 |

**5b Tick lateness: stamp minus a grid from the run's first tick. QEMU guest times on a laptop, microseconds**

| run | count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|---:|
| run1 | 11997 | -12 | 48 | 315 | 797 | 3587 |
| run2 | 11993 | -54 | 4 | 481 | 1503 | 6315 |
| run3 | 11993 | -75 | -11 | 279 | 885 | 6880 |
| all 3 valid runs | 35983 | -75 | 16 | 351 | 1180 | 6880 |

**Per run. QEMU guest times on a laptop; largest force age and largest tick spacing in microseconds**

| run | supervisor runs | inputs | force samples | ticks | commands | windows dropped | timer overruns | commands with no application seen | largest force age | largest tick spacing |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| run1 | 1 | 26322 | 11997 | 11998 | 2326 | 23 | 0 | 0 | 535 | 13511 |
| run2 | 1 | 26301 | 11981 | 11994 | 2325 | 23 | 0 | 0 | 1328 | 16004 |
| run3 | 1 | 26315 | 11995 | 11994 | 2325 | 23 | 0 | 0 | 929 | 16522 |

**6 Clock, from clock_probe with no pipeline up. QEMU guest times on a laptop**

| item | value |
|---|---:|
| priority | 20 |
| cpu | 0 |
| getres_ns | 1000000 |
| clock_period_ns | 1000000 |
| cycles_per_sec | 1896491835 |
| calls | 1000000 |
| nonzero_steps | 980642 |
| step_smallest_ns | 1 |
| step_median_ns | 10 |
| step_largest_ns | 96268 |
| call_cost_ns | 10.7 |
| sleeps | 1000 |
| sleep_period_ns | 10000000 |

**6 Lateness of absolute 10 ms sleeps (clock_probe). QEMU guest times on a laptop, nanoseconds**

| count | smallest | median | 99th | 99.9th | largest |
|---|---:|---:|---:|---:|---:|
| 1000 | 518620 | 617380 | 1133491 | 1254864 | 1316743 |

`clock_getres` and the kernel's clock period both say 1 ms, while back-to-back readings of the
clock differ by 1 ns at the least and 10 ns in the median, and one reading costs about 11 ns.
So a stamp is far finer than 1 ms; a sleep to an absolute time returned 0.5 to 1.3 ms late.
On an earlier boot of the same day (a 20 s trial) the same 1000 sleeps were 0.2 to 1.1 ms late.

### Limits

- Incomplete series: 3 valid runs, about 12000 samples and ticks each. Five were wanted.
- 2 virtual CPUs under nested KVM on a shared laptop, with another session working on the
  host. No hardware claim and no worst-case claim: the largest value of a column is the
  largest seen in 3 runs of 120 s, nothing more.
- Baseline only: no load, no starvation, no flood, no fault. Those are T5ic and T5id.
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
- Runs 2 and 3 are valid by the rule, but the host's swap use was already rising (347 to
  371 MB) while they ran.
