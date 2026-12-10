# QNX feature check

Checked on 2026-11-22 against an installed QNX SDP 8.0 (guest reports
`QNX 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64`), host `qcc` GCC 12.2.0.
Each row was checked by running the command, not by finding the tool on PATH.
All steps on this page were run by an AI coding agent on the developer's machine,
under the developer's own SDP install and login.

| Item | Result | Evidence |
|---|---|---|
| Cross-compile for x86_64 | Yes | `qcc -Vgcc_ntox86_64` builds `qnx/hello-msg/*.c`; output is an ELF with interpreter `/usr/lib/ldqnx-64.so.2` |
| QEMU image tool | Yes | `mkqnximage --type=qemu --arch=x86_64` builds `output/ifs.bin` and `output/disk-qemu.vmdk` |
| Custom image content | Yes | `local/snippets/system_files.custom` adds files to the system partition; `post_start.custom` adds boot commands. Used by `qnx/build-image.sh` |
| Buildfile syntax | Partly | Generated `output/build/*.build` files use `target=host-path` lines. A hand-written `mkifs` buildfile has not been tried |
| Guest boot | Yes | `qnx/run-guest.sh`: "Startup complete" on the serial console about 5 s after start |
| Message passing and timer pulse | Yes | `hello_msg` runs at boot from the custom image: 4 messages, 8 pulses from a 100 ms timer, output on the serial console |
| Network stack in custom image | Yes | `io-sock -m phy -m pci -m usb -d vtnet_pci`, interface `vtnet0`, address 10.0.2.15 by DHCP from QEMU |
| Guest to host telemetry | Yes | `net_probe 10.0.2.2 9200 <text>` from the custom image; a host listener on 127.0.0.1:9200 received the line and its reply reached the guest |
| Host to guest control route | Partly | SSH over the forward 127.0.0.1:2222 to guest 22 works. The 9100 forward is configured; no steadyhand service listens on it yet |
| Kernel trace capture | Yes | `tracelogger -n 1 -f t.kev` in the guest wrote a 23 kB file |
| Trace reading on the host | Yes | host `traceprinter -f t.kev` printed the header and 1,359 lines |
| Security policy compiler | Yes | host `secpolcompile` compiled a two-line policy to a 240-byte binary |
| Security policy use in the guest | Not enforced (probed Dec 10, read-only) | Image built with `--policy=none` and `--secpol=no`: no `/proc/boot/secpol.bin`, no `secpolpush` in the guest, so nothing is pushed to the kernel. `pidin -f an_` shows type `-` for all 22 processes (type id 0 from `DCMD_PROC_INFO`); `on -T classifier_t /proc/boot/echo hello` fails with `on: Unable to open policy file /proc/boot/secpol.bin: No such file or directory`; `secpol_open(NULL, 0)` gives `ENOENT`; `secpolmonitor -apu` reported nothing in 3 s on the idle guest. Present in the guest: `libsecpol.so.1`, `secpolmonitor`, `on` (has `-T`). Present only in the SDP on the host: `secpolpush`, `secpol`, `secpolgenerate`, `secpollaunch`, `pam_secpol.so`. Enforcement needs a policy file and `secpolpush` in the image and a push at boot: an image rebuild, not done (owner's decision) |

## Observations

- The `hello_msg` server handled every message at priority 10, the client's priority.
  A receiving thread takes the sender's priority by default, so the supervisor has to
  set and keep its own priority; it does not get one from this mechanism.
- `mkqnximage --run` expects a host network bridge and root rights. `qnx/run-guest.sh`
  uses QEMU user-mode networking with loopback-only forwards instead and needs neither.
- The stock image has no `nc`; `net_probe` exists for that reason.
- The guest takes around 10 s after "Startup complete" before DHCP has finished and SSH
  answers.

## Not established

- Whether the SDP licence permits this agent-driven use, and whether a built image may
  be redistributed. Both need the licence holder's reading of the terms.
- Any timing property. See `qemu-timing.md`.
