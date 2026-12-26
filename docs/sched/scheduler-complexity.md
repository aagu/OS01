# Scheduler complexity assessment & extension guide

This assessment discusses the trade-offs of EEVDF, load balancing and task reclamation. For current source locations see the [scheduler reading guide](scheduler-reading-guide.md).

## 1. Verdict

The scheduler is **more complex than the workload requires**, but the
excess is concentrated in three *optional* components, not in
preemptive SMP itself:

- **EEVDF** is overkill for 2 CPUs / single-digit task counts.  A
  simple vruntime (min-vruntime pick) or plain round-robin behaves
  almost identically at low load.
- **Work stealing** (`sched_balance`) has no payoff on 2 CPUs.
  Creation-time round-robin placement (skill doc "smp-creating-claim",
  option A, ~5 lines) already balances.  The 99 lines + dual locks are
  pure redundancy at this scale.
- **Zombie reaper + deferred_free** is the largest bug surface — the
  Round-5 double-book race (commit `f58d1a1`) was fixed at 4 layers,
  all around this async-reclaim design.  The classic alternative
  (per-CPU fixed exit stack + self-kfree in do_exit) removes the
  reaper scan, the df-kthread, the deferred queue, and most of the
  on_cpu machinery.

Mandatory complexity (do NOT remove): per-CPU rq locks, `on_cpu`,
`in_schedule`, atomic ACQUIRE/RELEASE visibility — these are the cost
of choosing tick preemption + SMP.  Removing them means dropping
preemption or SMP.

## 2. Impact on planned features

### 🟢 Unaffected (~70% of the roadmap)

- Userspace: dynamic linker (ld.so), TLS, /etc/rc scripts — no
  scheduler involvement.
- FS / drivers / networking (lwIP worktree) — independent subsystems.
- `setsid`/`setpgid` / job control: add fields to `task_t` +
  syscall-layer logic; touches `do_fork` initialization only, not the
  scheduler core.
- Signal / PTY / existing FS enhancements.

### 🟡 Blocked but workable (moderate)

- **More CPUs (`-smp 4/8`)**: the design (address-ordered dual locks,
  EEVDF) scales logically, but only 2 CPUs have ever been validated —
  the cost is *re-validating the races*, not writing code.
- **epoll / multi-fd waiting**: the blocker model is "one task, one
  condition callback".  epoll needs "one task, many events (OR)" —
  extend `blocker_t` or add a waitqueue.  Independent of the scheduler
  core but lives in task.c.

### 🔴 Genuinely at risk (high blast radius)

1. **Priorities / real-time scheduling**: EEVDF is a pure fairness
   scheduler; adding RT priority means reworking the core (61-line
   EEVDF + pick).  A simple vruntime or RR core is *easier* to extend
   with priorities (cf. Linux O(1) priority arrays).  The algorithm
   choice is a liability for this feature.
2. **Anything touching task lifetime** (`exit_group`, richer
   parent/child relationships, exec-failure cleanup): the
   reaper + deferred_free area is the minefield — Round 5's four-layer
   fix lives entirely around it.  Changing it re-walks every race we
   already fixed.

## 3. Risk map / known minefields

| Area | Risk | Before touching, read |
|------|------|----------------------|
| do_exit / zombie reaper / deferred_free | async reclaim races (double-book, on_cpu, double-free) | Hermes skill `os01-dev` → `references/smp-scheduler-races-5-doublebook.md` |
| pick→switch_to window | task_wake/sched_balance re-enqueue → same task on two CPUs | same reference |
| on_rq/on_cpu | non-atomic access = lost update across CPUs | all accesses must be `__atomic_load_n(ACQUIRE)` / `__atomic_store_n(RELEASE)` |
| resume path | diagnostics must not use rbp-relative addressing (rbp may be clobbered) | `cr2 == rbp - 0x270` is the tell-tale |

## 4. When a refactor is worth it (triggers)

Do **not** refactor now — the current code is validated and stable.
Refactor only when one of these actually happens:

1. Adding RT/priorities → first downgrade EEVDF to simple vruntime
   (behaviorally ~identical at low load), then add priorities on the
   simple core.
2. Frequently changing task exit / parent-child semantics → first
   replace reaper/deferred_free with a per-CPU exit stack + self-kfree.
3. Userspace/FS/network features only → do nothing to the scheduler.

Estimated savings if 1+2 are done: task.c ~1947 → ~1500 lines, and
roughly a third of the race-guard code disappears with the reaper.
