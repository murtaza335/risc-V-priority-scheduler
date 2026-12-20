# CS-333 Module 07: Priority scheduler for xv6-RISC-V

Group ID / section / module: **Gp-__ / __ / M07** (fill in)
Members (name, CMS ID): **1.** ______ **2.** ______ **3.** ______

xv6's default scheduler runs the first RUNNABLE process it finds. This project
replaces it with a **strict-priority scheduler with round-robin among equals**
and adds a system call `int setpriority(int)`.

## Base revision and environment

| Item | Value |
|---|---|
| Base source | https://github.com/mit-pdos/xv6-riscv `master`, commit `fa2ddcb7ca87a77af579380a6eafd5aff163b44f` ("usertests: bound the zero-length pipe read regression test") |
| Instructor-approved commit | **Not given in the handouts; confirm with the instructor.** The commit above is the one we used. |
| Host OS | Fedora Linux 43 (kernel 7.1.3), x86-64 |
| Compiler | riscv64-linux-gnu-gcc (GCC) 15.2.1 |
| Emulator | QEMU 10.1.5 (`qemu-system-riscv64`) |
| Build tool | GNU Make |

## Build and run

```sh
make qemu CPUS=1        # boot xv6 with ONE cpu (use this for every scheduling experiment)
make qemu               # default CPU count (3), for stability / usertests
# leave QEMU: Ctrl-A then X
```

## Priority contract

| Decision | Behaviour |
|---|---|
| Range | integers 0..100 (`PRIORITY_MIN`, `PRIORITY_MAX` in `kernel/param.h`); **larger wins** |
| Default | 50 (`PRIORITY_DEFAULT`) |
| API | `int setpriority(int priority)`; affects only the caller. 0 on success (also if unchanged); -1 and no change if out of range |
| fork | child copies parent's priority; later changes are independent |
| exec / sleep / wakeup | priority preserved; a sleeping process is not eligible |
| Timing | a change takes effect at the next scheduling decision; no forced switch inside the syscall; existing 1-tick timer quantum unchanged |
| Ties | processes at the same priority rotate through process-table slots (per-CPU, per-priority cursor) |
| Starvation | strict priority can starve lower levels forever. Aging is *not* implemented (discussed in the report) |

## Tests

Run inside xv6: `prioritytest <api|invalid|equal|unequal|mixed|wake|inherit|boundary|all> [window_ticks=100] [runs=3]`

Unattended (boots QEMU, types the commands, saves the raw log):

```sh
scripts/run_xv6.py --cpus 1 --log results/my_run.log "prioritytest api" "prioritytest equal 100 3"
```

Dispatch trace (debug build, one CPU): build with `make clean; make SCHED_TRACE=1 qemu CPUS=1`,
run a test, then press **Ctrl-P** in the console. It prints the last dispatches as `T seq pid prio`.
Never use this build for throughput numbers.

Original-kernel baseline: `prioritytest baseline 100 3` (never calls `setpriority`) run on an unmodified xv6.

Results are in [results/](results/) (raw logs) and summarised in `TEAM_REPORT.md`.

## Changed files

`kernel/param.h`, `kernel/proc.h`, `kernel/proc.c`, `kernel/defs.h`, `kernel/syscall.h`,
`kernel/syscall.c`, `kernel/sysproc.c`, `user/user.h`, `user/usys.pl`, `Makefile`;
new: `user/prioritytest.c`, `scripts/run_xv6.py`.

## Known limitations

* Strict ordering is claimed for **one CPU only**. With several CPUs the two scans in the scheduler are not an atomic snapshot (another CPU can take a process in between), so a lower-priority process may run while a higher one is being dispatched elsewhere.
* Starvation is possible by design (no aging).
* Any process can raise its own priority to 100 (no permission check).
* "Share of completed work" approximates CPU share; time is measured in 1-tick units and the workers' bookkeeping (`uptime()` calls) costs a little.
* Each scheduling decision scans the process table twice (O(NPROC)); the original scheduler scanned once.

## References / AI declaration

Course handouts (CS333 project handout, Assignment 1), xv6-riscv source and the xv6 book. An AI assistant (Claude) was used to draft the implementation plan, the code and this documentation; the team must record here how each member verified it. (fill in)
