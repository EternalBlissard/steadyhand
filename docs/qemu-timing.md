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

No latency, jitter or deadline measurement has been made yet.

Priorities and CPUs of the pipeline's processes and threads, and how they were read back from
the guest's kernel: `docs/scheduling.md`.
