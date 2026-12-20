# Team report: Priority scheduler for xv6 (CS-333, Module 07)

Written for the three team members, so each of you can understand the project, explain it in the demo and answer the individual viva. It is **not** the 3–5 page PDF for the LMS; take its tables and numbers for that.

Contents: 1 What the project is · 2 Background · 3 What we built · 4 Part-by-part explanation · 5 One scheduling decision, step by step · 6 Tests · 7 Results · 8 Analysis · 9 Limitations · 10 How to demo · 11 Viva questions · 12 Suggested split of work · 13 Honesty and AI declaration · 14 Remaining to-do

---

## 1. What the project is

**xv6** is a small teaching operating system (a clean re-write of Unix v6 for the RISC-V CPU). We run it inside the **QEMU** emulator.

The **scheduler** is the part of the kernel that decides *which process gets the CPU next*. The original xv6 scheduler has no idea that some processes might matter more than others: it walks the process table from the top and runs the first process that is ready.

**Our module (M07)** changes that:

1. Every process has a **priority**, an integer 0..100. **Bigger = more important.** New processes start at **50**.
2. A new system call `setpriority(n)` lets a program change **its own** priority. Bad values (below 0 or above 100) are refused with `-1` and change nothing.
3. The scheduler always runs the **highest-priority ready process**. If several are tied, they **take turns** (round-robin).
4. A child created by `fork()` starts with its parent's priority.

We also built a test program, `prioritytest`, that proves all of this with numbers, and measured the original xv6 for comparison.

---

## 2. Background you need (short)

| Concept | Meaning here |
|---|---|
| Process states | UNUSED, USED, SLEEPING, **RUNNABLE** (ready, waiting for a CPU), **RUNNING**, ZOMBIE. The scheduler only chooses among RUNNABLE ones. |
| Timer interrupt / preemption | A hardware timer fires about every 1 tick (~0.1 s in QEMU). The running process is forced to give up the CPU (`yield`), and control returns to the scheduler, which picks again. This is how a CPU-hog is stopped from keeping the CPU forever. |
| Context switch (`swtch`) | Saves one set of CPU registers and loads another. The scheduler switches *into* a process; the process later switches *back* to the scheduler. |
| `p->lock` | Every process has a spinlock protecting its state. The scheduler takes it before changing the state, then **hands it over** across `swtch`: the scheduler acquires it, the process releases it when it starts, and re-acquires it just before switching back; the scheduler finally releases it. This hand-off is why the lock code was left exactly as in the original. |
| System call path | user code calls `setpriority()` → the stub in `usys.S` loads the syscall number and executes `ecall` → trap into the kernel → `syscall()` looks the number up in a table → `sys_setpriority()` → the real work in `setpriority()`. |
| Strict priority | Higher always beats lower. Consequence: **starvation**: a lower process may never run while a higher one stays ready. |
| Round-robin | Equal processes take turns, one tick each. |
| Aging (not implemented) | The usual cure for starvation: the longer a process waits, the higher its effective priority becomes. |

---

## 3. What we built (overview)

```
user program ── setpriority(n) ──► syscall table ──► sys_setpriority ──► setpriority()
                                                                              │ checks 0..100, takes p->lock,
                                                                              ▼ writes p->priority
 timer tick ─► yield ─► scheduler():  scan 1: highest priority among RUNNABLE   (best)
                                      scan 2: from the "cursor" for that level, first RUNNABLE with priority == best
                                              → swtch → process runs → comes back → start again from scan 1
```

Base: MIT xv6-riscv commit `fa2ddcb7ca87a77af579380a6eafd5aff163b44f`. **The handouts do not name an instructor-approved commit; ask the instructor/TA and write the answer in the README.**

---

## 4. Part-by-part explanation

All paths are inside `xv6/`.

### 4.1 `kernel/param.h`: the three constants
`PRIORITY_MIN 0`, `PRIORITY_MAX 100`, `PRIORITY_DEFAULT 50`. One place for the numbers, so kernel and user test program cannot disagree. *Why:* magic numbers repeated in several files are a classic source of bugs.

### 4.2 `kernel/proc.h`: the new field
`int priority;` added to `struct proc`, in the group of fields protected by `p->lock`. *Why under the lock:* the scheduler reads it while other code may write it; the lock makes the read/write safe.

### 4.3 `kernel/proc.c`: four changes

1. **`allocproc()`** sets `p->priority = PRIORITY_DEFAULT` every time a process-table slot is claimed. *Why:* slots are reused; without this a new process could inherit the last owner's priority.
2. **`freeproc()`** resets the priority too (house-keeping convention: freed fields go back to a known state).
3. **`kfork()`** (fork): first it takes the **parent's** lock, copies the priority into a local variable and releases the lock; *then* it calls `allocproc()` (which locks the child), and stores the copied value into the child before the child becomes RUNNABLE. *Why this order:* we never hold the parent's and the child's lock at the same time, so there is no chance of a deadlock; and the child can never be seen by the scheduler with the wrong priority.
4. **`setpriority(int)`** (the helper): reject anything outside 0..100 *before touching anything* (returns -1); otherwise lock the caller's own process, write the value, unlock, return 0. It only ever changes `myproc()`, i.e. the caller.
5. **`scheduler()`** replaced (see §5). Plus a file-level table `next_slot[NCPU][101]`: for each CPU and each priority, "which process-table slot do I start looking at next time?" It stores **slot numbers, not pointers**, so it stays valid however the table changes.

### 4.4 The system-call plumbing (the same pattern for every xv6 syscall)
| File | Change | Role |
|---|---|---|
| `kernel/syscall.h` | `#define SYS_setpriority 23` | the syscall's number (22 was the last used) |
| `kernel/syscall.c` | `extern ... sys_setpriority` and `[SYS_setpriority] = sys_setpriority` | the dispatch table |
| `kernel/sysproc.c` | `sys_setpriority()` reads argument 0 with `argint` and returns `setpriority(arg)` | the kernel-side wrapper |
| `kernel/defs.h` | prototype of `setpriority` | so `sysproc.c` can call into `proc.c` |
| `user/user.h` | `int setpriority(int);` | what user programs `#include` |
| `user/usys.pl` | `entry("setpriority");` | script that generates the assembly stub (`li a7, SYS_setpriority; ecall; ret`) |

### 4.5 `Makefile`
* `$U/_prioritytest` added to `UPROGS` so the test program is built into the file system image.
* `ifdef SCHED_TRACE … -DSCHED_TRACE` switches on the debug trace (below).

### 4.6 Debug trace (only when built with `SCHED_TRACE`)
A ring buffer of the last 1024 dispatch decisions (`seq pid priority`), recorded just before `swtch`. Press **Ctrl-P** in the console and the existing "print process list" key also prints the trace. This is how we prove the *order* of tied processes (totals alone cannot). It is compiled out of normal builds, so it never disturbs the measurements.

### 4.7 `user/prioritytest.c`: the test program
Subcommands: `api`, `invalid`, `equal`, `unequal`, `mixed`, `wake`, `inherit`, `boundary`, `baseline`, `all`, with optional `[window_ticks] [runs]`. Key ideas:

* **Fair race.** The parent raises itself to 100, creates the workers (each sets its own priority, tells the parent "ready" through a pipe, then blocks reading its private start pipe). The parent sends every worker the **same start tick and end tick**, then sleeps waiting for results.
* **What a worker does.** Between start and end it repeats a fixed batch of arithmetic and counts how many batches it finishes; a checksum is kept so the compiler cannot delete the work. No printing in the loop. A worker that only gets the CPU *after* the end tick reports **0 batches**, it does not start its own new window.
* **Share of completed work** = a worker's batches ÷ total batches in the same run, in permille (‰). This approximates CPU share because every batch is identical.
* **Pass/fail rules** are encoded per case (W = winner ≥ 85 %, T = tied top ≥ 35 %, Z = loser ≤ 10 %, E = equal share ≥ 15 %). Every run prints `PASS`/`FAIL`; nothing is silently discarded.
* **boundary** uses a single shared start pipe and writes two tokens in one `write`, so both workers wake together; with fixed finite work, the one that finishes first must be the higher number.

### 4.8 `scripts/run_xv6.py`
Boots QEMU, types the commands for you, waits for the shell prompt, saves the whole console log, and always shuts QEMU down. This makes every result in `results/` reproducible.

---

## 5. One scheduling decision, step by step

This is the most likely thing to be asked in the viva. Code is in `scheduler()` in `kernel/proc.c`.

1. `intr_on(); intr_off();` (kept from the original): let pending interrupts run, then disable them so we can't miss a wake-up between deciding "nothing to run" and executing `wfi` (sleep until interrupt).
2. **Scan 1**: for every slot, lock it, if it is RUNNABLE remember the highest `priority` seen, unlock. Result: `best`. (If nothing was RUNNABLE, `best` stays at −1.)
3. If `best < 0`: nothing to run → `wfi` (the idle path; **no process lock held**) and start over.
4. **Scan 2**: look at the cursor for `(this CPU, best)`, say it is slot 7. Visit slots 7, 8, … 63, 0, … 6 (modulo NPROC). For each: lock it; if it is **not** RUNNABLE *or* its priority is not `best` (it may have changed since scan 1, other CPUs exist), unlock and continue.
5. First match found at slot *i*: set the cursor to `i+1` (mod 64), mark it RUNNING, set `c->proc`, `swtch` into it. Everything between "set RUNNING" and the `release` is the original code's lock hand-off, unchanged.
6. When the process comes back (timer tick, sleep, exit), clear `c->proc`, `release` the lock, **`break`**, and go back to step 1.
   *Why start over every time:* otherwise we might continue an old scan and run a low-priority process although a high-priority one just became ready.
7. If scan 2 found no match at all (rare race with another CPU) we simply retry from scan 1.

**Why the cursor?** If every scan began at slot 0, two tied workers in slots 5 and 9 would always select slot 5. With the cursor, after running slot 5 the next scan starts at 6 and finds 9; then it starts at 10, wraps and finds 5: they alternate. **One cursor per priority level** means that when a higher-priority process interrupts, the lower group's rotation is still where it was. We have a trace that shows it (§7.3).

**Worked example:** A, B at 70 and C at 30 all ready → A, B, A, B … (C waits). If A and B block, C runs. If B wakes while C runs, B wins at the next decision (within one tick).

**Cost:** two passes over 64 slots per decision (O(NPROC)), instead of one. Memory for cursors: NCPU × 101 integers.

---

## 6. Tests

| Test | Setup | What it shows |
|---|---|---|
| `api` | set 0, 50, 100, 100 again, then −1, 101, −1000, 1000 | valid → 0 (also when unchanged); invalid → −1 |
| `invalid` | worker sets 70, then tries −1 and 101 (must fail), competes against 60 and against 80 | invalid calls leave 70 intact: still beats 60, still loses to 80 |
| `equal` | 3 workers at 50 | all progress ≈ ⅓ each |
| `unequal` | 80 vs 20, and reversed creation order | 80 dominates whichever is created first |
| `mixed` | 70, 70, 30 | the two 70s split ≈ 50/50; the 30 waits |
| `wake` | 80 sleeps 20 ticks, 20 computes | low progresses during the sleep; high resumes on the first tick after waking |
| `inherit` | parent at 65 forks a child that never calls `setpriority`; vs explicit 60, and vs explicit 70 | child behaves as 65 (beats 60, loses to 70); parent later going to 100 doesn't move the child |
| `boundary` | 0 vs 1, 99 vs 100 (both creation orders) | higher number always finishes first; 0, 1, 99, 100 all valid |
| `baseline` | 3 workers, no priority calls | the same race on the **original** kernel |

---

## 7. Results (measured on this machine, QEMU, `CPUS=1`, window 100 ticks, 3 runs each)

Raw logs: `results/priority_full_cpus1.log`, `results/baseline_original_kernel_equal_cpus1.log`, `results/trace_mixed_cpus1.log`.

### 7.1 Work shares (permille of completed work; mean [min–max])

| Case | Priorities | Worker 0 | Worker 1 | Worker 2 | Verdict |
|---|---|---|---|---|---|
| **Baseline** (original kernel) | – / – / – | 337 [336–340] | 329 [327–331] | 330 [330–331] | ≈ fair, as expected |
| Equal | 50/50/50 | 331 [328–337] | 333 [328–341] | 334 [329–342] | 3/3 pass, same as baseline |
| Unequal | 80/20 | 1000 | 0 | | 3/3 pass |
| Unequal (reversed) | 20/80 | 0 | 1000 | | 3/3 pass |
| Mixed | 70/70/30 | 498 [496–502] | 500 [497–503] | 0 | 3/3 pass |
| Invalid | 70*/60 | 1000 | 0 | | 3/3 pass |
| Invalid | 70*/80 | 0 | 1000 | | 3/3 pass |
| Inherit | 65(inherited)/60 | 1000 | 0 | | 3/3 pass |
| Inherit | 65(inherited)/70 | 0 | 1000 | | 3/3 pass |
| Wake | 80 (sleeps 20 ticks)/20 | 806 [794–815] | 193 [184–205] | | 3/3 pass |

\* worker also tried −1 and 101 after setting 70.

`api`: 9/9 calls returned the expected value. `boundary`: all 12 pairs (4 pairs × 3 repetitions) finished in the expected order.

### 7.2 The wake test in detail
In all three runs the 80-worker's first batch was at tick **+20** (exactly when it woke up; it did none before), and **all** of the 20-worker's batches were done *before* that moment (e.g. run 1: 35 706 of 35 706 batches in the "early" interval). So: while the high process sleeps, the low one gets the whole CPU; the moment the high process is ready again it takes the CPU back and the low one gets nothing for the rest of the window.

### 7.3 Dispatch trace (debug build, `mixed` test, last decisions)
```
T seq pid prio
...  4/70 5/70 4/70 5/70 4/70 5/70 ... 5/70 3/100 4/70 3/100 6/30 3/100 2/50
```
(pids 4 and 5 are the two priority-70 workers, pid 3 the coordinator at 100, pid 6 the priority-30 worker.) Alternation 4,5,4,5 is the round-robin; when the coordinator (100) interrupts, the next tied worker (4 after 5) is still the right one: the cursor survived. The priority-30 worker (6) appears only once the 70s have finished. Full excerpt: `results/trace_mixed_excerpt.txt`.

### 7.4 Regression: `usertests`
The full xv6 `usertests` suite (including the slow tests, which create and destroy thousands of processes and so exercise process-slot reuse) was run on the modified kernel:

| CPUs | Result | Log |
|---|---|---|
| 1 | `ALL TESTS PASSED` | `results/usertests_modified_cpus1.log` |
| 3 (default) | `ALL TESTS PASSED` | `results/usertests_modified_cpus3.log` |

Messages such as `unexpected scause 0xf` and `balloc: out of blocks` in the logs are printed by the tests on purpose. We did **not** run `usertests` on the unmodified kernel, so there is no side-by-side comparison; the original suite is known to pass on a clean xv6, and ours passes too. (To add it: build the original in a separate folder and run `scripts/run_xv6.py "usertests"`.)

---

## 8. Analysis (what to say about *why*)

* **Equal priorities take turns** because the cursor moves past the process just run, so the next scan finds the next tied slot, and the 1-tick timer returns control to the scheduler. Baseline and equal results are within noise → we didn't make ordinary scheduling worse.
* **Strict priority can starve.** `unequal` shows one worker with 100 % and the other with 0 batches in a 100-tick window. That is a *finite* demonstration; the *rule* (a higher RUNNABLE process always wins) means the delay could continue forever if the high process never blocks. Mitigation: **aging**: raise the effective priority of a process the longer it waits (or lower a process's priority as it uses CPU); it would turn the policy from strict priority into "priority plus fairness", at the cost of more bookkeeping and weaker priority guarantees. Not implemented (the plan says leave it disabled).
* **A sleeping high-priority process lets lower ones run** because sleeping processes aren't RUNNABLE, so scan 1 never counts them. This is why I/O-bound high-priority processes don't starve everybody.
* **Cost:** two scans of 64 slots per decision; negligible here but linear in NPROC. A run queue per priority would be O(1) but is more invasive (the plan said unnecessary).
* **Measurement limits:** time is in 1-tick units (≈ 0.1 s), so a "share" has about ±1 % granularity per run; "work share" equals CPU share only because the batches are identical; the workers call `uptime()` per batch (a small system-call overhead, the same for all workers); QEMU time is host time and may jitter (visible as the 328–342 spread).
* **Security/ethics trade-off:** any process may raise itself to 100. A real OS would restrict that (root/capabilities, or `nice` that only lowers).

---

## 9. Limitations (state them yourselves; it earns marks)

1. Strict ordering is only claimed for `CPUS=1`. On several CPUs the two scans are not one atomic snapshot (another CPU may take the process between scans), so a lower-priority process may run on CPU 2 while a higher one is being dispatched on CPU 1. We run `usertests` with 3 CPUs to check stability only.
2. Starvation is possible (no aging).
3. No permission check on `setpriority`; no getter, no PID argument (deliberately minimal).
4. Priority changes apply at the next decision, not immediately.
5. The trace is a debug build only, and holds the last 1024 decisions.
6. Instructor-approved xv6 revision unknown; we used the commit in §3.

---

## 10. How to demo (about 5 minutes)

```sh
cd xv6
make qemu CPUS=1
# inside xv6:
prioritytest api                 # valid/invalid calls
prioritytest equal 100 1         # three workers, shares ≈ 1/3
prioritytest unequal 100 1       # 80 vs 20 → 100% / 0%
prioritytest mixed 100 1         # 70,70 split, 30 waits
prioritytest wake 100 1          # sleeping high lets low run
# leave: Ctrl-A then X
```
For the trace: `make clean; make SCHED_TRACE=1 qemu CPUS=1`, run `prioritytest mixed 30 1`, press **Ctrl-P**, and point at the alternating pids. Then explain one decision using §5. (`window 100` takes ≈ 10 s of real time per run.)

---

## 11. Likely viva questions and short answers

**Q. What does `setpriority` do, and what if the value is wrong?** Sets the caller's own priority (0..100, larger wins). Wrong value → returns −1 and the old value stays, because the check is done before any state is touched.

**Q. How does the call get from the user program into the kernel?** `user.h` declaration → generated stub in `usys.S` puts 23 in a7 and runs `ecall` → trap into the kernel → `syscall()` indexes the table → `sys_setpriority` → `setpriority` in `proc.c`.

**Q. Why take the lock in `setpriority` and in `fork`?** The scheduler reads `priority` under the same `p->lock`; unlocked writes could race.

**Q. Why not hold the parent's and child's lock together in fork?** Avoids lock-order deadlock; the priority is copied to a local first.

**Q. How do tied processes take turns? What if the scan always began at 0?** The per-CPU, per-priority cursor. Without it the same process would always win.

**Q. Why one cursor per priority?** So a higher-priority interruption doesn't reset the rotation of a lower group.

**Q. Why restart the scan after every dispatch?** A higher-priority process might have become ready while the previous one ran; continuing an old scan could run a lower one.

**Q. How does a timer interrupt lead to another decision?** The timer interrupt arrives in `usertrap`/`kerneltrap`, which calls `yield()`: it marks the process RUNNABLE and `sched()` switches back to the scheduler, which starts at step 1.

**Q. Why do you check the process's state again in scan 2?** Another CPU can change it between scans.

**Q. Why `wfi` with interrupts off?** To avoid missing a wake-up that arrives between the "nothing runnable" decision and going to sleep. That ordering is from the original code and we kept it.

**Q. Can a process starve? Prove it.** Yes. Test `unequal`: the 20 worker did 0 batches. The rule is strict priority; aging would fix it.

**Q. Can you prove they take turns and not just get equal totals?** The dispatch trace: 4,5,4,5… with the cursor preserved across a priority-100 interruption.

**Q. What does your measurement not tell you?** Tick granularity; work share ≈ CPU share; QEMU timing jitter; single-CPU only.

**Q. Why does the baseline matter?** It shows that for equal priorities our scheduler behaves like the original (≈ ⅓ each), so we did not make the common case worse.

**Q. Who used AI and how did you check it?** See §13: be ready to say what *you* personally checked.

---

## 12. Suggested split (adapt to what each of you *really* did)

| Member | Own and explain | Evidence |
|---|---|---|
| A: kernel | `param.h`, `proc.h`, `proc.c`: allocproc/freeproc/fork/setpriority/scheduler, cursor, locks | §4.3, §5 |
| B: syscall + user side | syscall.h/.c, sysproc.c, defs.h, user.h, usys.pl, Makefile; syscall path; `prioritytest api/invalid/inherit/boundary` | §4.4, §6 |
| C: experiments + docs | `prioritytest` timed harness, `run_xv6.py`, baseline, trace, results table, README, PDF | §6–§8 |

The marking scheme asks for a **contribution table with actual work done**: don't copy this one blindly; write what each of you did.

---

## 13. Honesty and AI declaration

The plan, code, tests and these documents were produced with an AI assistant (Claude). The handout requires you to **declare** this, to **verify** the assisted work, and to **record how you checked it** (viva marks depend on it). Suggested verification each of you can honestly do: build and boot, run `prioritytest all` yourself, read your own part line by line against §4, change a number (e.g. the default priority) and predict then observe the effect, and run the trace yourself. Write what you did in the README and the report.

---

## 14. Remaining to-do (cannot be done by the AI)

* [ ] Fill in group ID, section, module, names and CMS IDs in README and PDF; name files `CS333_Gp-XX_M07.zip/.pdf`.
* [ ] Confirm the instructor-approved xv6 commit.
* [ ] Re-run the demo yourselves (and `usertests`) and keep your own logs.
* [ ] Write the 3–5 page PDF (problem, concept, design, files/functions, results table/trace, analysis, limitations, references, contribution table).
* [ ] Fill the AI-use and verification statement truthfully.
* [ ] `make clean`, zip `xv6/` (source, tests, scripts, README), unzip somewhere else and check a clean build and demo; exclude `.git` if the instructor prefers.
