// prioritytest: test harness for the priority scheduler (module 07).
//
// usage: prioritytest <api|invalid|equal|unequal|mixed|wake|inherit|boundary|all>
//                     [window_ticks] [runs]
//
// Run with:  make qemu CPUS=1   (strict ordering claims hold for 1 CPU only)
//
// Timed tests: the parent raises itself to 100, forks workers that set
// their own priority and block on a private start pipe, then sends every
// worker the same (start, end) tick pair. Workers spin on fixed-size
// batches of arithmetic and count the batches finished inside the window.
// The "share of completed work" (permille) approximates CPU share.

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/param.h"
#include "user/user.h"

#define MAXW 3
#define BATCH_ITERS 20000
#define SLEEP_TICKS 20
#define BOUNDARY_BATCHES 3000

struct rec {
  int id, prio, first, batches, early, wake, sum, end;
};

struct spec {
  int prio;    // -1 = inherit from the parent (no setpriority call)
  int sleeper; // sleeps SLEEP_TICKS once after the start tick
  int badcalls; // after setting prio, try -1 and 101 (must fail, no effect)
};

struct tcase {
  char *name;
  char *group;
  int n;
  struct spec w[MAXW];
  char *expect;     // per worker: W winner, T tied top, Z loser, E equal share
  int inherit_prio; // if >0 the parent sets this just before forking
  int wake;         // use wake-test checks
};

static struct tcase cases[] = {
  {"equal", "equal", 3, {{50,0,0},{50,0,0},{50,0,0}}, "EEE", 0, 0},
  {"unequal-80-20", "unequal", 2, {{80,0,0},{20,0,0}}, "WZ", 0, 0},
  {"unequal-20-80", "unequal", 2, {{20,0,0},{80,0,0}}, "ZW", 0, 0},
  {"mixed-70-70-30", "mixed", 3, {{70,0,0},{70,0,0},{30,0,0}}, "TTZ", 0, 0},
  {"invalid-70-vs-60", "invalid", 2, {{70,0,1},{60,0,0}}, "WZ", 0, 0},
  {"invalid-70-vs-80", "invalid", 2, {{70,0,1},{80,0,0}}, "ZW", 0, 0},
  {"wake-80sleep-20", "wake", 2, {{80,1,0},{20,0,0}}, "..", 0, 1},
  {"inherit-65-vs-60", "inherit", 2, {{-1,0,0},{60,0,0}}, "WZ", 65, 0},
  {"baseline-equal", "baseline", 3, {{50,0,0},{50,0,0},{50,0,0}}, "EEE", 0, 0},
  {"inherit-65-vs-70", "inherit", 2, {{-1,0,0},{70,0,0}}, "ZW", 65, 0},
};
#define NCASES (int)(sizeof(cases) / sizeof(cases[0]))

static int window = 100;
static int runs = 3;
static int failures = 0;
static int nocalls = 0; // baseline mode: never call setpriority()

static int
setprio(int p)
{
  return nocalls ? 0 : setpriority(p);
}

static void
fail(char *msg)
{
  printf("FAIL: %s\n", msg);
  failures++;
}

static uint
batch(uint sum)
{
  for (int i = 0; i < BATCH_ITERS; i++)
    sum = sum * 1103515245u + 12345u + (sum >> 7);
  return sum;
}

static void
xwrite(int fd, void *buf, int n)
{
  if (write(fd, buf, n) != n) {
    printf("worker: write failed\n");
    exit(1);
  }
}

// Timed worker. Never returns.
static void
worker(int id, struct spec *s, int startfd, int readyfd, int resfd)
{
  char status = 0;
  int msg[2];
  struct rec r;
  uint sum = 1;

  if (s->prio >= 0 && setprio(s->prio) != 0)
    status = 1;
  if (s->badcalls && !nocalls) {
    if (setpriority(-1) != -1 || setpriority(101) != -1)
      status = 2;
  }
  xwrite(readyfd, &status, 1);
  if (read(startfd, msg, sizeof(msg)) != sizeof(msg))
    exit(1);
  int start = msg[0], end = msg[1];

  int first = -1, n = 0, early = 0, wake = -1, slept = 0;
  for (;;) {
    int t = uptime();
    if (t - start < 0)
      continue; // wait for the common start tick
    if (t - end >= 0)
      break; // deadline: never restart relative to own first tick
    if (s->sleeper && !slept) {
      slept = 1;
      pause(SLEEP_TICKS);
      wake = uptime();
      continue;
    }
    sum = batch(sum);
    n++;
    if (first < 0)
      first = t;
    if (t - start < SLEEP_TICKS)
      early++;
  }
  r.id = id;
  r.prio = s->prio;
  r.first = first < 0 ? -1 : first - start;
  r.batches = n;
  r.early = early;
  r.wake = wake < 0 ? -1 : wake - start;
  r.sum = sum;
  r.end = uptime() - start;
  xwrite(resfd, &r, sizeof(r));
  exit(0);
}

static void
killall(int *pids, int n)
{
  for (int i = 0; i < n; i++)
    if (pids[i] > 0)
      kill(pids[i]);
  while (wait(0) > 0)
    ;
}

// Run one timed experiment. Fills recs[]; returns 0 on success.
static int
run_timed(struct tcase *c, struct rec *recs, int *startout)
{
  int sp[MAXW][2], rp[2], resp[2], pids[MAXW] = {0, 0, 0};
  int n = c->n;

  if (pipe(rp) < 0 || pipe(resp) < 0)
    return -1;
  for (int i = 0; i < n; i++)
    if (pipe(sp[i]) < 0)
      return -1;

  if (c->inherit_prio && setprio(c->inherit_prio) != 0)
    return -1;
  for (int i = 0; i < n; i++) {
    int pid = fork();
    if (pid < 0) {
      killall(pids, i);
      return -1;
    }
    if (pid == 0) {
      for (int j = 0; j < n; j++) {
        close(sp[j][1]);
        if (j != i)
          close(sp[j][0]);
      }
      close(rp[0]);
      close(resp[0]);
      worker(i, &c->w[i], sp[i][0], rp[1], resp[1]);
    }
    pids[i] = pid;
    // the inheriting child has been forked; later children set their own
  }
  // parent: close unused ends, then become the coordinator at 100.
  close(rp[1]);
  close(resp[1]);
  for (int i = 0; i < n; i++)
    close(sp[i][0]);
  if (setprio(100) != 0) {
    killall(pids, n);
    return -1;
  }

  for (int i = 0; i < n; i++) {
    char st;
    if (read(rp[0], &st, 1) != 1 || st != 0) {
      printf("setup failure (status %d)\n", st);
      killall(pids, n);
      return -1;
    }
  }
  int msg[2];
  msg[0] = uptime() + 3;
  msg[1] = msg[0] + window;
  *startout = msg[0];
  for (int i = 0; i < n; i++)
    if (write(sp[i][1], msg, sizeof(msg)) != sizeof(msg)) {
      killall(pids, n);
      return -1;
    }
  for (int i = 0; i < n; i++) {
    struct rec r;
    if (read(resp[0], &r, sizeof(r)) != sizeof(r)) {
      killall(pids, n);
      return -1;
    }
    recs[r.id] = r;
  }
  for (int i = 0; i < n; i++)
    wait(0);
  for (int i = 0; i < n; i++)
    close(sp[i][1]);
  close(rp[0]);
  close(resp[0]);
  setprio(PRIORITY_DEFAULT);
  return 0;
}

static int
share_ok(char code, int sh)
{
  switch (code) {
  case 'W': return sh >= 850;
  case 'T': return sh >= 350;
  case 'Z': return sh <= 100;
  case 'E': return sh >= 150;
  }
  return 1;
}

static void
run_case(struct tcase *c)
{
  int tot_min[MAXW], tot_max[MAXW], tot_sum[MAXW];
  int ok_runs = 0;

  for (int i = 0; i < MAXW; i++) {
    tot_min[i] = 1000000;
    tot_max[i] = -1;
    tot_sum[i] = 0;
  }
  printf("== case %s (window=%d ticks)\n", c->name, window);
  for (int run = 1; run <= runs; run++) {
    struct rec recs[MAXW];
    int start = 0, total = 0, pass = 1;
    if (run_timed(c, recs, &start) < 0) {
      fail("run aborted (setup/IPC failure)");
      continue;
    }
    for (int i = 0; i < c->n; i++)
      total += recs[i].batches;
    for (int i = 0; i < c->n; i++) {
      struct rec *r = &recs[i];
      int sh = total ? r->batches * 1000 / total : 0;
      printf("R case=%s run=%d w=%d prio=%d first=%d batches=%d early=%d wake=%d end=%d sum=%x share=%d/1000\n",
             c->name, run, i, r->prio, r->first, r->batches, r->early,
             r->wake, r->end, r->sum, sh);
      if (!c->wake && !share_ok(c->expect[i], sh))
        pass = 0;
      if (sh < tot_min[i]) tot_min[i] = sh;
      if (sh > tot_max[i]) tot_max[i] = sh;
      tot_sum[i] += sh;
    }
    if (total == 0)
      pass = 0;
    if (c->wake) {
      // low worker must progress while high sleeps; high resumes after
      // the sleep and then takes over.
      struct rec *hi = &recs[0], *lo = &recs[1];
      if (lo->early < 1 || hi->early != 0 || hi->wake < SLEEP_TICKS ||
          hi->first < SLEEP_TICKS || hi->first > SLEEP_TICKS + 3 ||
          hi->batches <= lo->batches - lo->early)
        pass = 0;
    }
    printf("%s run %d of %s\n", pass ? "PASS" : "FAIL", run, c->name);
    if (pass) ok_runs++; else failures++;
  }
  for (int i = 0; i < c->n; i++)
    if (tot_max[i] >= 0)
      printf("S case=%s w=%d mean=%d min=%d max=%d (permille)\n", c->name, i,
             tot_sum[i] / runs, tot_min[i], tot_max[i]);
  printf("== %s: %d/%d runs passed\n", c->name, ok_runs, runs);
}

// api: argument checking only
static void
test_api(void)
{
  int vals[] = {0, 50, 100, 100, 50};
  printf("== api\n");
  for (int i = 0; i < 5; i++) {
    int r = setpriority(vals[i]);
    printf("setpriority(%d) = %d (expect 0)\n", vals[i], r);
    if (r != 0) fail("valid priority rejected");
  }
  int bad[] = {-1, 101, -1000, 1000};
  for (int i = 0; i < 4; i++) {
    int r = setpriority(bad[i]);
    printf("setpriority(%d) = %d (expect -1)\n", bad[i], r);
    if (r != -1) fail("invalid priority accepted");
  }
  setpriority(PRIORITY_DEFAULT);
  printf("== api done\n");
}

// boundary: shared start pipe, one token each, fixed finite work.
static void
boundary_pair(int a, int b)
{
  int prios[2] = {a, b};
  int sp[2], rp[2], resp[2], pids[2];
  printf("== boundary %d vs %d (creation order %d then %d)\n", a, b, a, b);
  if (pipe(sp) < 0 || pipe(rp) < 0 || pipe(resp) < 0) {
    fail("pipe");
    return;
  }
  for (int i = 0; i < 2; i++) {
    int pid = fork();
    if (pid < 0) {
      fail("fork");
      return;
    }
    if (pid == 0) {
      close(sp[1]);
      close(rp[0]);
      close(resp[0]);
      if (setpriority(prios[i]) != 0)
        exit(1);
      char one = 0, tok;
      xwrite(rp[1], &one, 1);
      if (read(sp[0], &tok, 1) != 1) // exactly one byte
        exit(1);
      uint sum = 1;
      for (int k = 0; k < BOUNDARY_BATCHES; k++)
        sum = batch(sum);
      int out[3] = {i, prios[i], sum};
      xwrite(resp[1], out, sizeof(out));
      exit(0);
    }
    pids[i] = pid;
  }
  close(sp[0]);
  close(rp[1]);
  close(resp[1]);
  // parent stays at its default priority until both workers have blocked
  for (int i = 0; i < 2; i++) {
    char st;
    if (read(rp[0], &st, 1) != 1) {
      fail("worker setup");
      killall(pids, 2);
      return;
    }
  }
  char toks[2] = {'a', 'b'};
  if (write(sp[1], toks, 2) != 2) { // one write wakes both readers
    fail("token write");
    killall(pids, 2);
    return;
  }
  int order[2];
  for (int i = 0; i < 2; i++) {
    int out[3];
    if (read(resp[0], out, sizeof(out)) != sizeof(out)) {
      fail("result read");
      killall(pids, 2);
      return;
    }
    order[i] = out[1];
    printf("finished #%d: priority %d\n", i + 1, out[1]);
  }
  while (wait(0) > 0)
    ;
  close(sp[1]);
  close(rp[0]);
  close(resp[0]);
  int hi = a > b ? a : b;
  if (order[0] == hi)
    printf("PASS boundary %d vs %d: higher value finished first\n", a, b);
  else
    fail("boundary: lower value finished first");
}

static void
test_boundary(void)
{
  for (int r = 0; r < runs; r++) {
    boundary_pair(0, 1);
    boundary_pair(1, 0);
    boundary_pair(99, 100);
    boundary_pair(100, 99);
  }
}

static void
run_group(char *group)
{
  for (int i = 0; i < NCASES; i++)
    if (strcmp(cases[i].group, group) == 0)
      run_case(&cases[i]);
}

int
main(int argc, char *argv[])
{
  if (argc < 2) {
    fprintf(2, "usage: prioritytest api|invalid|equal|unequal|mixed|wake|inherit|boundary|baseline|all [window] [runs]\n");
    exit(1);
  }
  if (argc > 2) window = atoi(argv[2]);
  if (argc > 3) runs = atoi(argv[3]);
  if (window < 10 || runs < 1) {
    fprintf(2, "bad window/runs\n");
    exit(1);
  }
  char *t = argv[1];
  int all = strcmp(t, "all") == 0;
  int known = 0;

  if (strcmp(t, "baseline") != 0)
    setpriority(PRIORITY_DEFAULT); // known starting point
  if (all || strcmp(t, "api") == 0) { known = 1; test_api(); }
  if (all || strcmp(t, "boundary") == 0) { known = 1; test_boundary(); }
  if (strcmp(t, "baseline") == 0) { // original kernel: no priority calls at all
    nocalls = 1;
    known = 1;
    run_group("baseline");
  }
  char *groups[] = {"invalid", "equal", "unequal", "mixed", "wake", "inherit"};
  for (int i = 0; i < 6; i++)
    if (all || strcmp(t, groups[i]) == 0) { known = 1; run_group(groups[i]); }
  if (!known) {
    fprintf(2, "unknown test %s\n", t);
    exit(1);
  }
  printf("%s: %d failure(s)\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
  exit(failures != 0);
}
