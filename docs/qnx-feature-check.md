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
| Security policy pushed into the running guest | Enforced; ssh and the whole check survive it when the policy names sshd's derived type and the policy file is linked into `/proc/boot` (Dec 11, T5h step 1c) | Dec 10: a toy policy without `default` pushed, every new ssh login failed. Dec 11: `qnx/image/secpol/toy.secpol` (`default` with `default_priv`, `nonroot_priv`; `derive_type default privsep default;`), `ln -sP /tmp/toy.bin /proc/boot/secpol.bin`, `secpolpush`: new logins work, their commands run as type 0; `make check` PASS with the policy loaded (46 scenarios, all untyped, none changed). Denied by the kernel for a typed process without a rule: `name_attach`, a connect to a typed channel, `kill` across two user ids. Not denied: `kill` between two root processes of different types; `posix_spawn` (no way found to take `spawn` from a type). An untyped root process reaches every typed one. Details under Observations |
| Security policy inside the image, pushed at boot | Yes, after the system's services; not before them (Dec 14, T5he; QEMU guest) | `qnx/build-image.sh` puts the policy (`secpolcompile -m`) and the SDP's `secpolpush` into the boot image through `ifs_files.custom`; `--policy=none`, `--secpol=no` unchanged. Push from `ifs_start.custom` (before `startup.sh`): the push succeeds, then `Unable to access /dev/pci/server_id_1`, `Unable to access /dev/hd0`, the three mounts fail with `Invalid argument`, `No system file system, giving up`, no ssh. Push from `post_start.custom` (after sshd, before the self-test): boot and logins as before, but `io-usb-otg`, which `mkqnximage` starts after that snippet, exits 1; `secpolmonitor -apun`: `system/bin/io-usb-otg ... of type default failed to attach to path mount+:/dev/usb/io-usb-otg: no rule`. With `io-usb-otg` started by the snippet before the push: 23 processes as on the old image, `pidin -f an_` shows type `-` for all (sshd, its sessions and the shell included), `/proc/boot/secpol.bin` has the checksum of `build/secpol/steadyhand.bin`, a second login answers, `secpolmonitor -apun` prints nothing in 3 s, `launch-types` and `policy-denied` (21 checks) pass with no run-time push. A path-space link (`ln -sPf`) over the image's own `/proc/boot/secpol.bin` takes its place and a changed policy pushes over the boot policy (one unused type added; logins answer); `rm` removes the boot mark. Toybox `ln -sP` works from the boot image |
| A child under its own user id, set at spawn, with a type and a scheduling row | Yes, for the classifier (Dec 11, T5hb) | `posix_spawnattr_setcred(attr, 2001, 2001)` with `POSIX_SPAWN_SETCRED` beside `secpol_posix_spawnattr_settypeid`, SCHED_FIFO, priority and run mask: the kernel reports uid, euid, gid and egid 2001, the type and the row. The typed launcher needed `spawn_setuid:2001` and `spawn_setgid:2001` (`EPERM` without). The program path is resolved with the child's ids: under `/data/home/root` (0710) the spawn fails with `EACCES`, monitor line `lacks ability iofunc/exec as non-root`. To a non-root child a typed root parent needs `signal:<number>` per signal (0, 9, 23 named; range is the signal number, not the user; SIGCONT not denied), `xprocess_mem_read:<uid>` to open `/proc/<pid>/as` read-only, and `iofunc/chown` to give it a file (a range `:2001` on it compiled and did not help). Details: `docs/security.md` |
| The project's policy, typed pipeline | Yes (Dec 11, T5ha); denials to the classifier's type: row below | `qnx/image/secpol/steadyhand.secpol`, six types beside `default`, pushed by `make guest-up` (`qnx/secpol-push.sh`). The launcher takes `sh_launcher_t` itself (`secpol_transition_type` with `SECPOL_TYPE_NAME`) and types each child with `secpol_posix_spawnattr_settypeid` after `posix_spawnattr_setxflags`; scheduling attributes and the supervisor's parent check are unchanged. `make check` PASS with it, 47 scenarios; scenario `launch-types` reads type id and user id of seven processes from `/proc/<pid>/as`. Seen on the way: hand-sim's `connect()` failed with `EPERM` until its type had io-sock's ability `network/jailroot`, which must be declared (`ability network/jailroot;`) before the compiler accepts it; `secpol_get_type_name(NULL, id)` returned no name, with a handle from `secpol_open(NULL, 0)` it did; a `/tmp/secpolpush` that just ran could not be written over by `scp`; files and stdout needed no rule. Details: `docs/security.md` |
| Who may send the rewind and the fault devctl of `/dev/emg` | Decided by emg-resmgr from the sender's type id; shown by hand (Dec 11, T5hc); the rewind refused to the classifier's type also by scenario `policy-denied` | The policy language has no rule per devctl code. Tried first: two abilities named in the policy (`ability steadyhand/emg_rewind;`) and checked with `ConnectClientInfoAble`. A name in a pushed policy only reserves an id (`procmgr_ability_lookup` gave 91 and 92); until a process creates it every sender fails the check, monitor line `type default references uncreated ability steadyhand/emg_fault as root`, also for a type the policy allows it. `procmgr_ability_create` from a process of `sh_resmgr_t` returned `-EPERM`, monitor line `type sh_resmgr_t lacks ability ABLE_CREATE as root`; `able_create` has no range, so it was not given and the abilities were dropped. Built instead: `ctp->info.type_id` compared with ids from `secpol_open(NULL, 0)` and `secpol_get_type_id` at emg-resmgr's start. Hand probe in the guest, policy in force, synthetic replay file, senders `on -T <type> emg_reader -w 10` and `-F 10:1`, once with emg-resmgr untyped and once started `on -T sh_resmgr_t`, the same result both times: as `sh_classifier_t` the rewind fails (`emg_reader: rewind devctl failed`, exit 1) and the fault is answered errno 1, `EPERM` (`F 10 1 refused 1`); emg-resmgr prints `rewind refused: pid <n> type 5` and `sensor fault refused: pid <n> type 5`, one line per attempt; an untyped reader that read 81 hops across both attempts got the file's pattern in every hop and no source jump but the file's own wrap. Untyped: rewind served (the reader's `W` line, a jump to source 0 seen by a second reader), fault served (`hops 165 to 204`, 40 hops not the file's pattern at the second reader). Against the untyped emg-resmgr all six pipeline types were tried once: rewind refused to all six, fault refused to five and served to `sh_launcher_t`. `secpolmonitor -apun` printed nothing during the probes: the refusals are emg-resmgr's, not the kernel's. On a guest restarted without a push (no `/proc/boot/secpol.bin`) both devctls were served to a root reader. `emg_reader` does not print the errno of a failed rewind; `EPERM` there is read from emg-resmgr's line and the code |
| What a process of the classifier's type and user id is refused; `posix_spawn` against file permissions | Kill, `name_attach`, connect to the launcher's name: refused by the kernel. `posix_spawn`: refused only where file permissions refuse user 2001 (Dec 11, T5hd) | `fixtures/rogue.cpp`, started `on -T sh_classifier_t -u 2001:2001` beside a launcher run by hand, and by the scenario runner with the type and the ids as spawn attributes (untyped root needed no rule for either). `kill(hand-sim, SIGTERM)`: `EPERM`, monitor `type sh_classifier_t lacks ability SIGNAL(15) as non-root`. `name_attach`: `EACCES`, monitor `failed to attach to path /dev/name/local/steadyhand/rogue: no rule`. `name_open("steadyhand/launcher")`: `EPERM`, monitor `lacks ability CHANNEL_CONNECT(1) (sh_launcher_t) as non-root`. Rewind of `/dev/emg`: `EPERM` from emg-resmgr, no monitor line. Probe: `posix_spawn` of a copy of the program with mode 0700, owner root: `EACCES`, monitor `lacks ability iofunc/exec as non-root`; the root runner starts the same file; the program itself (0755) and `/proc/boot/toybox` are started (toybox ran and said `Unknown command rogue`). A copy in `/dev/shmem` keeps no execute bit after `chmod 700` (`-rw-------`), so it is no probe of permissions. Open `/dev/emg` and one read succeed. Scenario `policy-denied` in `make check`; details: `docs/security.md` |

## Observations

- The `hello_msg` server handled every message at priority 10, the client's priority.
  A receiving thread takes the sender's priority by default, so the supervisor has to
  set and keep its own priority; it does not get one from this mechanism.
- `mkqnximage --run` expects a host network bridge and root rights. `qnx/run-guest.sh`
  uses QEMU user-mode networking with loopback-only forwards instead and needs neither.
- The stock image has no `nc`; `net_probe` exists for that reason.
- The guest takes around 10 s after "Startup complete" before DHCP has finished and SSH
  answers.

- Toy policy pushed into the running guest (Dec 10, T5h step 1c; QEMU guest, all root over
  ssh). Probe programs `fixtures/secpol_target.cpp` (name_attach, counts SIGUSR1, replies
  with the count) and `fixtures/secpol_actor.cpp` (name_open plus MsgSend, `kill SIGUSR1`,
  MsgSend again, name_attach, posix_spawn of `/proc/boot/echo`), built by `make qnx`.
  Baseline before the push, both untyped, no policy:
  ```
  self pid 32862230 uid 0 type 0
  name_open -> 0
  MsgSend before kill -> 0 target SIGUSR1 count 0
  kill SIGUSR1 -> 0
  MsgSend after kill -> 0 target SIGUSR1 count 1
  name_attach -> 0
  posix_spawn -> 0
  ```
  The push, in one ssh session: `cd /tmp; ./secpolpush /tmp/toy.bin` printed nothing, exit
  status 0, and the session returned normally. The next login (`qnx/run-guest.sh ssh ...`)
  exited 255; `ssh -v` twice, 3 s apart: `Connection established`, then
  `kex_exchange_identification: Connection closed by remote host`. The serial console showed
  nothing after `Startup complete`. No other way into the guest exists (the console is a file,
  no input), so no typed process was started and nothing under the policy was observed: not
  whether a typed `kill` between two root processes is denied, not how untyped processes and
  typed ones reach each other, not the scenarios under the policy. The only fact gained: with
  this image, pushing any policy (this one names three types used by no process and grants
  nothing to type 0) stops sshd from accepting new connections; the session that pushed kept
  running. Which part of the policy sshd's per-connection child runs into is not known. One
  lead, not checked: the SDP guide numbers types from 0 in declaration order and also reserves
  the name `default` for id 0, the id untyped processes show; the toy declares `toy_unused_t`
  first and no `default`, so whether untyped processes then count as a type with no rules
  (no abilities, no channel connects) is open.
  `make guest-down`, `make guest-up` at 22:46 UTC: login works, `pidin -f an_` shows no
  typed process, the baseline probe gives the same lines as above. Then the probe files were
  removed from the guest's `/tmp`, which survives a restart.
  Consequence for the routes in T5h's brief: a push after sshd is up (route B, the push in
  `post_start.custom`) would lock ssh out as this push did, unless a rule for sshd's untyped
  children is found first; a push with ssh as the only way in cannot be explored from a
  session. A way that keeps a channel open (the push and the probes in the same ssh command,
  with a guest restart at the end) was not tried: the brief says stop when ssh is lost.

- Toy policy, second day (Dec 11, T5h step 1c; QEMU guest). Three pushes, each as one
  detached command in the guest (`nohup sh /tmp/toy-probe.sh`, source
  `qnx/image/secpol/toy-probe.sh`) whose record is read after a guest restart if ssh is lost.
  Records kept under `build/kept/T5h-run3/` (not committed).
  - Why ssh was lost. Push 1: the toy with `default` granted `default_priv` and
    `nonroot_priv`; push 2: the same with `unlock`. New logins failed as on Dec 10. The
    guest's log names the cause: `sshd-session: fatal: unable to resolve privilege separation
    type:No such file or directory [preauth]`. With a policy in force, `sshd-auth` asks
    libsecpol (`secpol_resolve_name`) for the type derived from its own type and the name
    `privsep`; libsecpol reads names only from `/proc/boot/secpol.bin`, which this image does
    not have. `secpolmonitor -apun` reported nothing for it.
  - What keeps ssh. Push 3: `derive_type default privsep default;` in the policy and, before
    the push, `ln -sP /tmp/toy.bin /proc/boot/secpol.bin` (a path-space link, gone at boot).
    New logins then work (three in a row, `Accepted publickey` in the log); a command run over
    ssh shows type 0. Which of the two is needed alone was not separated. A variant deriving
    to an own type (`toy_sshd_t` with `default_priv`) worked as well. One login that was open
    across the push returned only after 68 s; not examined.
  - Rows of the probe under `toy.secpol` (target `secpol_target`, actor `secpol_actor`; the
    same in all three pushes):

    | target | actor | name_open, MsgSend | kill SIGUSR1 | name_attach | posix_spawn |
    |---|---|---|---|---|---|
    | toy_target_t, root | toy_actor_t, root | 0 | 0 (arrived) | Permission denied | 0 |
    | toy_target_t, root | untyped, root | 0 | 0 (arrived) | 0 | 0 |
    | untyped, root | toy_actor_t, root | 0 | 0 (arrived) | Permission denied | 0 |
    | toy_target_t, uid 1000 | toy_actor_t, root | 0 | Operation not permitted | Permission denied | 0 |
    | toy_target_t, root | toy_actor_t, uid 1001 | 0 | Operation not permitted | Permission denied | 0 |
    | toy_target_t, uid 1000 | toy_actor_t, uid 1001 | 0 | Operation not permitted | Permission denied | 0 |
    | toy_target_t, uid 1000 | toy_actor_t, uid 1000 | 0 | 0 (arrived) | Permission denied | 0 |
    | untyped, root | untyped, uid 1001 | 0 | Operation not permitted | 0 | 0 |

    The target's own `name_attach toy_target` succeeded in every row (its rule); the untyped
    shell's `kill -TERM` of the target succeeded in every row. `secpolmonitor` lines for the
    denials: `type toy_actor_t lacks ability SIGNAL(16) as root` (row 4; a root process
    without a policy may signal any user id), `... as non-root`, and `failed to attach to
    path /dev/name/local/toy_rogue: no rule`.
  - (a) `kill` between two root processes of different types is not denied. With different
    user ids it is, also from a typed root process to a non-root one.
  - (b) An untyped root process signals, `name_open`s and messages a typed one; a typed one
    signals (same user id), `name_open`s and messages an untyped one. `make check` with
    `toy.secpol` loaded: PASS, host 592, 46 scenarios, 0 failed checks, 38 logs agree with the
    model, parity 2.9e-06; the policy id was the same after the check. No scenario changed.
  - (c) ssh: as above.
  - (d) Controls: the typed target attaches its name; the typed actor connects and gets a
    reply.
  - A second policy pushed over the first (`qnx/image/secpol/toy-deny.secpol`, ssh kept):
    a type with no connect rule at all (`toy_closed_t`): `name_open` from `toy_actor_t` and
    from a second process of `toy_closed_t` itself gives `Operation not permitted`
    (`lacks ability CHANNEL_CONNECT(3) (toy_closed_t) as root`); from an untyped root process
    it succeeds, though `default` has no rule for that type. `-spawn` in the actor's rule
    compiles without a message and changes nothing: the compiled policy still lists `SPAWN
    allow` for every type and `posix_spawn` succeeds. No way to deny `posix_spawn` to a type
    was found; the SDP guide names none.
  - After `make guest-down`, `make guest-up`: no policy, no `/proc/boot/secpol.bin`; the
    probe files were removed from the guest's `/tmp`.

## Not established

- Whether the SDP licence permits this agent-driven use, and whether a built image may
  be redistributed. Both need the licence holder's reading of the terms.
- Any timing property. See `qemu-timing.md`.
