# Security policy: one type per process

What the QNX security policy does in this project today, how it gets into the guest, what a
process of the classifier's type and user id is refused, and what is not shown. Everything here was seen in the QEMU guest on a laptop (2026-12-11).

## The types

The policy source is `qnx/image/secpol/steadyhand.secpol`; the table at its top gives, per
type, what the type may do and why. In short:

| type | program | started by | rules of its own |
|---|---|---|---|
| `default` (type 0) | everything untyped: the guest's services, ssh logins, the scenario runner, the fixtures | — | what a process may do without a policy; may become `sh_launcher_t` or `sh_faultctl_t` |
| `sh_launcher_t` | `launcher` | itself, at start | start the five types below; attach the name `steadyhand/launcher`; connect to the supervisor's channel and to emg-resmgr's; for the non-root classifier: start a process as user and group 2001 only, read the memory of a process of user 2001 only, give a file to another user (any user), send signals 0, 9 and 23 to a process of another user (any user) |
| `sh_supervisor_t` | `supervisor` | launcher | attach the name `steadyhand-supervisor` |
| `sh_handsim_t` | `hand-sim` | launcher | connect to the supervisor's channel; io-sock's ability `network/jailroot` (the telemetry socket) |
| `sh_resmgr_t` | `emg-resmgr` | launcher | attach the path `/dev/emg`; connect to the supervisor's channel |
| `sh_classifier_t` | `classifier` | launcher | connect to emg-resmgr's channel and to the supervisor's |
| `sh_load_t` | `cpu-load` | launcher | none |
| `sh_faultctl_t` | `faultctl` | itself, before it opens the launcher's name | connect to the launcher's channel, nothing else (`secpolmonitor -apun` named nothing more beside an accepted `faultctl noise 1`) |

The type names are also in `launcher/lifecycle.cpp` and `lifecycle.h` (`typeFor`, `kLauncherType`,
`kLoadType`, `kFaultctlType`), with a host test per name.

## Who may send the devctls of `/dev/emg`

The kernel's policy has no rule per devctl code: a type that may connect to emg-resmgr's
channel may send any devctl. So emg-resmgr decides, at each devctl, from the type id the
kernel puts into the message (`ctp->info.type_id`), compared with ids it found by name in the
policy file when it started. The two lists are a table in `steadyhand.secpol`, not rules the
kernel enforces:

| devctl | served to | refused (`EPERM`, nothing changed, one line `emg-resmgr: <what> refused: pid <n> type <id>`) |
|---|---|---|
| `DCMD_EMG_REWIND` | `default` | every pipeline type, the launcher's included |
| `DCMD_EMG_FAULT` | `default`, `sh_launcher_t` | `sh_supervisor_t`, `sh_handsim_t`, `sh_resmgr_t`, `sh_classifier_t`, `sh_load_t` |
| `DCMD_EMG_INFO`, `read` | every opener | — |

With no policy file every process has type id 0 and both devctls are served as before.
Shown by hand on Dec 11 for all six pipeline types (`docs/qnx-feature-check.md`); scenario
`policy-denied` checks the rewind refused to the classifier's type, no other row. Named abilities (`steadyhand/emg_rewind`, `steadyhand/emg_fault`, checked with
`ConnectClientInfoAble`) were tried first and not built: an ability a policy names must
still be created by a process, and for that `sh_resmgr_t` would need `able_create`, which has
no range and lets it create any ability.

## User ids

Every process is root except the classifier. The launcher starts it under user id 2001 and
group id 2001 (`launch::credFor`, `kClassifierUid`, `kClassifierGid`), as a `posix_spawn`
attribute (`posix_spawnattr_setcred`) beside its type and its scheduling row. The attribute is
read back before the spawn; ids that cannot be set are a failed spawn, never a classifier
started as root. The number has no name in the guest: the image has no `/etc/passwd` line for
it and is not rebuilt. The supervisor does not learn or check the user id.

What had to change for it (QEMU guest, Dec 11):

- **Run directories.** The kernel resolves the program's path with the child's ids, and
  `/data/home/root` is mode 0710. The spawn failed with `Permission denied` and
  `secpolmonitor` said `type sh_classifier_t lacks ability iofunc/exec as non-root`. The
  classifier's type got no rule; the guest run directories moved to `/data/steadyhand`,
  `/data/steadyhand-run` and `/data/steadyhand-measure` (mode 0755, made by root).
- **Record files.** In an audit run (`-o`) the launcher creates the classifier's two record
  files empty, mode 0644, and gives them to 2001 just before each spawn
  (`launch::ownedRecordFiles`); a file that cannot be made or given is a failed spawn. No
  directory is writable for others on the classifier's account.
- **The launcher's type** got five abilities, each after `secpolmonitor -apun` named it:
  `iofunc/chown`, `spawn_setuid:2001`, `spawn_setgid:2001`, `signal:0,9,23`,
  `xprocess_mem_read:2001`. Three are limited to 2001. Two are not (owner's decision, Dec 11):
  `iofunc/chown` with the range `:2001` compiled but the chown was still refused, so it has
  no range; the range of `signal` is the signal number, not a user id. `sh_launcher_t` may
  therefore give a file to any user and send signal 0, SIGKILL and SIGSTOP to a process of
  any user. SIGCONT to the stopped classifier was not denied and has no rule.
- `/dev/emg` (mode 0666) and the connect to the supervisor needed nothing.

## How the policy gets into the guest

The image carries the policy and pushes it at boot (since Dec 14; images built before that had
none). `qnx/build-image.sh` compiles the source with the SDP's `secpolcompile -m` and places
the result in the boot image as `/proc/boot/secpol.bin` (the only place libsecpol reads type
names from), with the SDP's `secpolpush` beside it. `mkqnximage`'s own `--policy` and `--secpol`
stay at `none` and `no`: no generated types, no type for any system service. The compiled
policy lives in the image work directory, never in the repository.

At boot, one snippet of ours (`qnx/image/post_start.custom`) runs after the system's services
and sshd are started and before the self-test: it starts the USB driver, runs `secpolpush`,
and, only if that succeeded, makes the mark `/proc/boot/steadyhand-secpol.boot` and prints
`---> steadyhand security policy pushed at boot` on the console. A guest started by hand
(`qnx/run-guest.sh start`) therefore has the policy in force; `launch-types` and
`policy-denied` pass in it with no push (seen Dec 14, QEMU guest).

Why not earlier, and why the USB driver is there: pushed from the boot script before the
services, the system did not come up (Dec 14: pci-server, the disk driver and the mounts
failed, no `/system`, no ssh; the cause in the policy was not looked for). And `mkqnximage`
starts `io-usb-otg` after our snippet, where the policy refuses it (`type default failed to
attach to path /dev/usb/io-usb-otg: no rule`); so the snippet starts it first with the stock
arguments, and the stock start that follows fails and changes nothing. The guest runs the same
23 processes as before the rebuild.

`make guest-up`, and so `make check`, `make run` and the measure targets, still calls
`qnx/secpol-push.sh` once the guest answers:

1. the host compiles the source with the same `secpolcompile -m` call into
   `build/secpol/steadyhand.bin` (never committed);
2. if the guest's `/proc/boot/secpol.bin` has that file's checksum and so has the boot mark, or
   the mark of a completed push, nothing is done: "policy already in force from boot", or
   "already in force, pushed earlier";
3. otherwise the source has changed since the image was built (or the image has no policy):
   both marks are removed, the policy and the SDP's `secpolpush` are copied to the guest's
   `/tmp`, the policy is linked over `/proc/boot/secpol.bin` (`ln -sP`) and pushed; a new ssh
   login must then answer. The line says what it was pushed over. Seen Dec 14 with one unused
   type added to the source: pushed over the boot policy, logins answered, `launch-types`
   passed after the source was put back and pushed again. A change of comments alone compiles
   to the same bytes and pushes nothing.

A failed push makes `make guest-up` fail. A pushed policy, its link and its mark are gone at
the next boot: the guest then has its image's policy again, and `make guest-up` pushes the
changed source again until the image is rebuilt. `make scenarios` alone does not push.

## What the launcher does

- At start, before it attaches its name or starts anything, the launcher takes the type
  `sh_launcher_t` itself (`secpol_transition_type`). With no policy in force, or a policy that
  does not let it, it prints one `policy:` line and exits 1; nothing is started.
- Every child gets its type as a `posix_spawn` attribute, beside policy, priority and run mask
  (`docs/scheduling.md`). The attribute is read back before the spawn; a type that is not set
  is a failed spawn. No child is started untyped.
- The spawn lines name the type: `spawn supervisor pid <n> type sh_supervisor_t: ...`.

## What `make check` shows

Scenario `launch-types` (`make scenarios SCENARIO=launch-types`): for the launcher, its four
children, the CPU load and the classifier started after a kill, the type id the kernel reports
(`DCMD_PROC_INFO` on `/proc/<pid>/as`) has, in the policy file, the name the launcher's line
gives and the name in the table above; real and effective user id and group id are 2001 for
the two classifiers, as their spawn lines say (`uid 2001`), and 0 for the others; the scenario runner
itself is type 0. `launch-kill-recover` prints classifier 2's type as an info line.

Scenario `policy-denied` (`make scenarios SCENARIO=policy-denied`): beside a launcher's
pipeline that is ACTIVE, the scenario runner starts `rogue` (`fixtures/rogue.cpp`) with the
type `sh_classifier_t` and user and group id 2001 as spawn attributes, held, reads type id
and ids from the kernel (the type id must be classifier 1's), and lets it run. `rogue` is not
the classifier and is not authorized as a producer. Its lines are in
`build/qnx/run/policy-denied/policy-denied.rogue`. What it tries, and who refuses:

| attempt | result | refused by |
|---|---|---|
| open `/dev/emg`, read one hop | succeeds (the control: the type's one connect rule beside the supervisor's) | — |
| `kill(hand-sim, SIGTERM)` | `-1`, `Operation not permitted` | the kernel, because of the user id: 2001 against root, and the type has no `signal` ability. Monitor by hand: `lacks ability SIGNAL(15) as non-root`. Between two root processes of different types a kill is not refused (toy probe) |
| `name_attach("steadyhand/rogue")` | `-1`, `Permission denied` | the kernel, because of the type. Monitor by hand: `failed to attach to path /dev/name/local/steadyhand/rogue: no rule` |
| `name_open("steadyhand/launcher")` | `-1`, `Operation not permitted` | the kernel, because of the type. Monitor by hand: `lacks ability CHANNEL_CONNECT(1) (sh_launcher_t) as non-root`. Control: the same call by the untyped runner connects |
| `DCMD_EMG_REWIND` on `/dev/emg` | `EPERM` | emg-resmgr itself, by the sender's type id; not the kernel. Its one line `rewind refused: pid <n> type <id>` must name `rogue`'s pid |
| `posix_spawn` of a copy of `rogue` with mode 0700, owner root | `Permission denied` | file permissions against user 2001, not the type. Monitor by hand: `lacks ability iofunc/exec as non-root` (the ability that would let it pass the permission). Control: the root runner starts the same file |
| `posix_spawn` of `rogue` itself (0755) | succeeds, the child runs | nobody: an info line, see the limits |

Afterwards the scenario requires: the supervisor ACTIVE in run 1 on status lines newer than
`rogue`'s end, its refused count unchanged (and `0 refused messages` on its exit line: a
refusal by the kernel or by emg-resmgr never reaches the supervisor), hand-sim alive and
still typed, the launcher's log without a change of mode, a request line or an ended child,
and classifier 1's windows going forward through the file only. The monitor lines above are
from the hand run of Dec 11 (`secpolmonitor -apun`); the scenario does not run the monitor
and checks the calls' results only.

The whole check passes with the policy in force: every `launch-*` scenario and `policy-denied`
run the typed pipeline; the other scenarios start their fixtures untyped, as before.

## Fault requests

Every fault is asked for with `faultctl <word> <runId> [<classifier>]`, a client of the
launcher's control name (`launcher/control.h`). The launcher checks the request against the
supervisor's newest status and its own record, answers `accepted` or `rejected: <reason>`,
and only then acts; the caller names no program, pid, signal, length or seed.

Who may ask (T5hf, Dec 14). `faultctl` takes the type `sh_faultctl_t` itself before it opens
the name; with no policy in force or the type refused it prints one line, sends nothing and
exits 3. The kernel lets an untyped root process connect to the launcher without a rule, so
the launcher compares: the type id the kernel puts into the message against the id of
`sh_faultctl_t`, which it looks up in the policy file once, at its start (not found: nothing
started, exit 1). A well-formed request from any other type is answered `rejected: caller's
type is not faultctl's` (reason 13) before any other rule, and nothing is done. Every request
line of the launcher names `pid <n> type <id>`. Scenario `launch-kill-recover` checks this:
the six `faultctl` calls carry the policy file's id for `sh_faultctl_t` (7 in the QEMU guest),
and a kill request for the current classifier that the untyped runner sends itself is
refused with type 0, the pipeline unchanged. A message of the wrong size is rejected first,
whatever the type. Through ssh (`qnx/run.sh restart`, `fault`) the answers and exit statuses
are as before (by hand, Dec 14). The six fault names of the plan, and what stands for each:

| plan's name | `faultctl` word | launcher action (`control.h`) | what the launcher does | scenario of its own | in `launch-all-faults` |
|---|---|---|---|---|---|
| kill | `kill-classifier <runId> <n>` | `KillClassifier` (2) | SIGKILL to the classifier it spawned; starts and authorizes the next one | `launch-kill-recover`, `launch-wrist-respawn` | first, in the middle of a grip: hand-close trial, supervisor ACTIVE with target hand close and a force above `holdThreshold` |
| hang | `freeze-classifier <runId> <n>` | `FreezeClassifier` (3) | SIGSTOP to that classifier, SIGCONT by itself after its fixed time (1000 ms) | `launch-freeze-recover` | second |
| flood | `flood <runId>` | `CpuLoad` (6) | starts `cpu-load` above the classifier on the classifier's CPU; the load ends itself after 2000 ms | `launch-starve`, `load-alone` | third |
| noise | `noise <runId>` | `SensorNoise` (4) | one devctl to emg-resmgr: 40 hops of noise with a fixed seed | `launch-sensor-faults`, `emg-fault` | fourth; what the supervisor does under it is recorded, not judged |
| flatline | `flatline <runId>` | `SensorFlatline` (5) | one devctl to emg-resmgr: 40 flat hops | `launch-sensor-faults`, `emg-fault` | fifth |
| rogue | `rogue <runId>` | `Rogue` (7) | starts `rogue` (`fixtures/rogue.cpp`) with the classifier's type, user id, group id and scheduling row, hand-sim's pid and a fixed name as its only arguments; SIGKILL if it is not collected after 1000 ms | `policy-denied` (there the scenario runner starts `rogue`, with the `posix_spawn` probe) | sixth |
| dropout | — | — | **not built**: no request, no launcher action, no emg-resmgr mode. `faultctl dropout 1` is a usage error (exit 2; checked in `launch-kill-recover`) | — | — |

`faultctl restart <runId>` (action 1) is not a fault: it asks for a new run after a Failed
one (`launch-kill-recover`). There is no `hang` or `kill` word: the plan's names are the
words in the table.

Scenario `launch-all-faults` (`make scenarios SCENARIO=launch-all-faults`) sends the six
requests in the table's order in one launcher run on the demo replay, each once, the
classifier's number taken from the launcher's `@status` line. Each request is placed 1.0 s
to 1.5 s into a trial of the replay, after the supervisor is ACTIVE again in run 1, so that
the replay's join every 5 s (which by itself makes the pipeline leave ACTIVE for about 0.3 s)
is not taken for the fault's effect. Required, by the rules of each fault's own scenario and
with no limit of its own: after the kill HOLD_SAFE, then classifier 2 authorized and ACTIVE;
under the freeze, the load and the flatline a safe mode (within the deadline plus 150 ms of
the load's start; between stop and continue; inside the flat hops) and ACTIVE again with the
same classifier; after the rogue the mode and the supervisor's refused count as before.
Throughout: six request lines and no other, each accepted; run 1 never Failed; hand-sim
alive; the launcher's exit 0 and none of the seven started processes left.

The rogue as a request. The launcher is the one that starts it, so the request shows the
same refusals as `policy-denied` from inside a demo or audit run, without the scenario
runner: `rogue`'s lines (`<prefix>.rogue.<n>` in an audit run,
`build/qnx/run/launch-all-faults/launch-all-faults.rogue.1` for the scenario) must show the
permitted read of `/dev/emg` and four refusals: `kill` of hand-sim (`Operation not
permitted`, the kernel, by user id), `name_attach("steadyhand/rogue-attempt")` (`Permission
denied`, the kernel, by type), `name_open("steadyhand/launcher")` (`Operation not
permitted`, the kernel, by type) and the rewind (`EPERM`, emg-resmgr's own, with its one
`rewind refused` line naming the rogue's pid). The launcher neither reads nor judges those
lines: its own outcome line is `rogue ended: exit 0 after <N> ms`. The launcher needed no
new policy rule: it already starts a process of that type and user id (the classifier).

## Not shown, and limits

- **One type's denials are shown, the classifier's.** `policy-denied` tries four things as
  `sh_classifier_t` with user id 2001. That the kernel refuses the launcher's control name to
  hand-sim's type (the launcher's start line says so), and to the supervisor's, emg-resmgr's
  and the load's, is claimed from the policy table (no connect rule), not tested. No scenario
  tries anything as another type.
- **The type for `faultctl` does not keep out root.** Any untyped process may still open the
  launcher's control name (the kernel needs no rule for it); the launcher refuses its request
  by comparing type ids, not the kernel. And `default` may take `sh_faultctl_t` the way
  `faultctl` does, or simply start `faultctl`: an untyped root process (an ssh login, the
  scenario runner, a fixture) can therefore still ask for faults and a restart. What the type
  keeps out is the pipeline's own types and an untyped sender that does not take the type.
  That the kernel refuses `sh_faultctl_t` the supervisor's channel, emg-resmgr's and
  `/dev/emg` is claimed from the policy table (no rule), not tested; no fixture runs as that
  type. The launcher looks the type id up once: a policy pushed while it runs that numbers
  the types differently is not noticed. `faultctl` has no user id of its own (root).
  Not run on a target, and for lack of time possibly never: `faultctl`'s exit 3 when no policy
  is in force or the type is refused, and the launcher's exit 1 on a policy without the type
  (two short branches each). The page's fault and restart buttons were not pressed after the
  change; the two ssh routes they use (`qnx/run.sh restart`, `fault`) were tried by hand.
- **The rogue request** starts a real process of the classifier's kind beside the pipeline. It
  is one more reader of `/dev/emg` for one hop, at the classifier's priority on the
  classifier's CPU; in `launch-all-faults` the mode did not change. It is not written to the
  launcher's record of started children: a launcher killed in the rogue's lifetime (about
  0.1 s as seen, at most 1000 ms by the launcher's bound) leaves it to end by itself. The pid
  it is given is hand-sim's at the moment of the request. Repeated requests are not throttled.
  The launcher's SIGKILL at its bound was seen once, by hand, with emg-resmgr stopped by an
  ssh login so that the rogue hung: the signal was sent at 1000 ms and did not end the rogue
  while emg-resmgr stood still (it ended with emg-resmgr, at the launcher's stop; nothing was
  left). A rogue ended by the bound was not seen; `make check` shows only one that ends itself.
  The page has no button for it and the bridge no route. `dropout` is not built.
- **The kill is refused because of the user id.** A root process of the classifier's type
  would not be refused it. Whether an untyped process of user 2001 would be refused the
  `name_attach` and the connect was not tried: the monitor names the type's missing rule.
- **The classifier's type and user can start any program others may execute.** `posix_spawn`
  cannot be taken from a type; only file permissions refuse it (the 0700 copy). The started
  child was seen to run; its type and what it can do were not examined.
- All rules except `network/jailroot` were written from the toy-policy probe's findings
  (`docs/qnx-feature-check.md`) before the first run; that one was added after
  `secpolmonitor -apun` named it. No rule was removed again to show that it is needed.
- What `network/jailroot` allows beyond hand-sim's outgoing TCP connection was not looked up.
- Typed processes opened their record files, the replay file and stdout without any rule. What
  a type may open is therefore not limited by this policy. Of what file permissions refuse the
  classifier's user id, one case is shown: executing a file of mode 0700, owner root.
- An untyped root process reaches every typed one (signal, connect) without a rule. `kill`
  between two root processes is not denied by types. `posix_spawn` cannot be taken from a type.
- The rewind and the fault devctl of `/dev/emg` are refused by emg-resmgr's own comparison of
  type ids, not by the kernel. An untyped root process (the scenario runner, its fixtures,
  an ssh login) sends both. `faultctl` sends neither, and its type has no rule to connect to
  emg-resmgr (from the table, not tested). emg-resmgr looks the two type ids up once, at its
  start: a policy pushed while it runs that numbers the types differently is not noticed.
  Of the refusals, the rewind refused to the classifier's type is a check in `make check`
  (`policy-denied`); the fault devctl's refusals and the other types' are shown by hand only.
- The policy is pushed at boot, but after the system's own services and sshd: those are
  started without a policy in force (pushed before them, the system did not boot). They are
  type `default` like every login and fixture; what differs for them is only that their start
  was not subject to the policy. Everything started after the push, the pipeline included, is.
  A guest restarted by hand has the policy its image was built with, which is the source's
  only if the image was rebuilt after the last change; `make guest-up` compares and pushes.
- The USB driver is started by our boot snippet because the stock start after the push is
  refused; that refused start still happens at every boot. Nothing in the project uses USB.
- The classifier's user id is shown to be set and to leave the pipeline working; what user
  2001 is refused is shown for a kill of hand-sim and for the 0700 file, nothing else.
  `iofunc/chown` and `signal` of the launcher's
  type are wider than the one user they are needed for (above).
- With `-o` pointing into a directory user 2001 cannot search, or programs under one, the
  classifier does not start; the launcher says so per attempt and tries again every `-c` ms.
- Whether `xprocess_mem_read:2001` could be avoided by reading the start time through
  `/proc/<pid>/ctl` (the guest has that file) was not tried.
