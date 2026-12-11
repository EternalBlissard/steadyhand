# Security policy: one type per process

What the QNX security policy does in this project today, how it gets into the guest, and what
is not yet shown. Everything here was seen in the QEMU guest on a laptop (2026-12-11).

## The types

The policy source is `qnx/image/secpol/steadyhand.secpol`; the table at its top gives, per
type, what the type may do and why. In short:

| type | program | started by | rules of its own |
|---|---|---|---|
| `default` (type 0) | everything untyped: the guest's services, ssh logins, the scenario runner, the fixtures, `faultctl` | — | what a process may do without a policy; may become `sh_launcher_t` |
| `sh_launcher_t` | `launcher` | itself, at start | start the five types below; attach the name `steadyhand/launcher`; connect to the supervisor's channel and to emg-resmgr's; for the non-root classifier: start a process as user and group 2001 only, read the memory of a process of user 2001 only, give a file to another user (any user), send signals 0, 9 and 23 to a process of another user (any user) |
| `sh_supervisor_t` | `supervisor` | launcher | attach the name `steadyhand-supervisor` |
| `sh_handsim_t` | `hand-sim` | launcher | connect to the supervisor's channel; io-sock's ability `network/jailroot` (the telemetry socket) |
| `sh_resmgr_t` | `emg-resmgr` | launcher | attach the path `/dev/emg`; connect to the supervisor's channel |
| `sh_classifier_t` | `classifier` | launcher | connect to emg-resmgr's channel and to the supervisor's |
| `sh_load_t` | `cpu-load` | launcher | none |

The type names are also in `launcher/lifecycle.cpp` (`typeFor`, `kLauncherType`, `kLoadType`),
with a host test per name.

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
Shown by hand on Dec 11 (`docs/qnx-feature-check.md`), not by a scenario; the scenario is
T5hd. Named abilities (`steadyhand/emg_rewind`, `steadyhand/emg_fault`, checked with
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

The image has no policy and no `secpolpush` (it was built without them; a rebuild is a later
task). `make guest-up`, and so `make check`, `make run` and the measure targets, calls
`qnx/secpol-push.sh` once the guest answers:

1. the host compiles the source with the SDP's `secpolcompile -m` into
   `build/secpol/steadyhand.bin` (never committed);
2. if the guest's `/proc/boot/secpol.bin` and the mark of a completed push both have that
   file's checksum, nothing is done: "policy already in force";
3. otherwise the policy and the SDP's `secpolpush` are copied to the guest's `/tmp`, the policy
   is linked to `/proc/boot/secpol.bin` (`ln -sP`; the only place libsecpol reads type names
   from) and pushed; a new ssh login must then answer.

A failed push makes `make guest-up` fail. The pushed policy, the link and the mark are gone at
the next boot; `make guest-up` pushes again. `make scenarios` alone does not push.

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

The whole check passes with the policy in force: every `launch-*` scenario runs the typed
pipeline; the other scenarios start their fixtures untyped, as before.

## Not shown yet, and limits

- **No denial is shown.** No test here makes a typed process try something its type lacks.
  The rogue scenario and the denied connect to the launcher's control name are a later task
  (T5hd). Until then the launcher's start line still says that any guest process may open its
  name, and for an untyped process that stays true.
- All rules except `network/jailroot` were written from the toy-policy probe's findings
  (`docs/qnx-feature-check.md`) before the first run; that one was added after
  `secpolmonitor -apun` named it. No rule was removed again to show that it is needed.
- What `network/jailroot` allows beyond hand-sim's outgoing TCP connection was not looked up.
- Typed processes opened their record files, the replay file and stdout without any rule. What
  a type may open is therefore not limited by this policy; what file permissions refuse the classifier's
  user id is the later task T5hd.
- An untyped root process reaches every typed one (signal, connect) without a rule. `kill`
  between two root processes is not denied by types. `posix_spawn` cannot be taken from a type.
- The rewind and the fault devctl of `/dev/emg` are refused by emg-resmgr's own comparison of
  type ids, not by the kernel. An untyped root process (the scenario runner, its fixtures,
  `faultctl`, an ssh login) sends both. emg-resmgr looks the two type ids up once, at its
  start: a policy pushed while it runs that numbers the types differently is not noticed.
  The refusals are not yet a check in `make check` (T5hd).
- The policy is pushed at run time, so a process started between boot and the push is untyped,
  and a guest that was restarted by hand has no policy until `make guest-up`.
- The classifier's user id is shown to be set and to leave the pipeline working. Nothing
  here shows what user 2001 is refused (T5hd). `iofunc/chown` and `signal` of the launcher's
  type are wider than the one user they are needed for (above).
- With `-o` pointing into a directory user 2001 cannot search, or programs under one, the
  classifier does not start; the launcher says so per attempt and tries again every `-c` ms.
- Whether `xprocess_mem_read:2001` could be avoided by reading the start time through
  `/proc/<pid>/ctl` (the guest has that file) was not tried.
