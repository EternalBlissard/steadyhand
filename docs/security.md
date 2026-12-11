# Security policy: one type per process

What the QNX security policy does in this project today, how it gets into the guest, and what
is not yet shown. Everything here was seen in the QEMU guest on a laptop (2026-12-11).

## The types

The policy source is `qnx/image/secpol/steadyhand.secpol`; the table at its top gives, per
type, what the type may do and why. In short:

| type | program | started by | rules of its own |
|---|---|---|---|
| `default` (type 0) | everything untyped: the guest's services, ssh logins, the scenario runner, the fixtures, `faultctl` | — | what a process may do without a policy; may become `sh_launcher_t` |
| `sh_launcher_t` | `launcher` | itself, at start | start the five types below; attach the name `steadyhand/launcher`; connect to the supervisor's channel and to emg-resmgr's |
| `sh_supervisor_t` | `supervisor` | launcher | attach the name `steadyhand-supervisor` |
| `sh_handsim_t` | `hand-sim` | launcher | connect to the supervisor's channel; io-sock's ability `network/jailroot` (the telemetry socket) |
| `sh_resmgr_t` | `emg-resmgr` | launcher | attach the path `/dev/emg`; connect to the supervisor's channel |
| `sh_classifier_t` | `classifier` | launcher | connect to emg-resmgr's channel and to the supervisor's |
| `sh_load_t` | `cpu-load` | launcher | none |

Every process is root. The type names are also in `launcher/lifecycle.cpp` (`typeFor`,
`kLauncherType`, `kLoadType`), with a host test per name.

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
gives and the name in the table above; real and effective user id are 0; the scenario runner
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
  a type may open is therefore not limited by this policy; file permissions and user ids are
  the later tasks T5hb and T5hd.
- An untyped root process reaches every typed one (signal, connect) without a rule. `kill`
  between two root processes is not denied by types. `posix_spawn` cannot be taken from a type.
- Who may send the devctls of `/dev/emg` (rewind, fault) is not decided by this policy (T5hc).
- The policy is pushed at run time, so a process started between boot and the push is untyped,
  and a guest that was restarted by hand has no policy until `make guest-up`.
- The classifier is root like the others (its own user id: T5hb).
