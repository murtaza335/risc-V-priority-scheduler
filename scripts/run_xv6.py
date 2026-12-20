#!/usr/bin/env python3
"""Boot xv6 under QEMU, run shell commands, save the raw console log.

usage: scripts/run_xv6.py [--cpus N] [--timeout SEC] [--log FILE] [--ctrl-p] CMD [CMD ...]

Each CMD is typed at the xv6 shell prompt and the script waits for the next
"$ " prompt (or the timeout) before sending the following one. With --ctrl-p
a Ctrl-P is sent after the last command (dumps the dispatch trace in a
SCHED_TRACE build). QEMU is always terminated at the end (by process id).
"""
import argparse, os, subprocess, sys, time, select

ap = argparse.ArgumentParser()
ap.add_argument("--cpus", type=int, default=1)
ap.add_argument("--timeout", type=int, default=300, help="per command, seconds")
ap.add_argument("--log")
ap.add_argument("--ctrl-p", action="store_true")
ap.add_argument("cmds", nargs="+")
a = ap.parse_args()

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
p = subprocess.Popen(["make", "-s", "qemu", f"CPUS={a.cpus}"], cwd=root,
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT, bufsize=0)
buf = b""

def wait_for(marker, timeout):
    global buf
    end = time.time() + timeout
    start = len(buf)
    while time.time() < end:
        r, _, _ = select.select([p.stdout], [], [], 1)
        if r:
            d = os.read(p.stdout.fileno(), 65536)
            if not d:
                return False
            buf += d
            sys.stdout.buffer.write(d); sys.stdout.flush()
            if marker in buf[start:]:
                return True
    return False

ok = wait_for(b"init: starting sh\n$ ", 120)
for c in a.cmds:
    if not ok:
        break
    p.stdin.write(c.encode() + b"\n")
    start_len = len(buf)
    # wait for the prompt that follows the command's output
    end = time.time() + a.timeout
    ok = False
    while time.time() < end:
        if wait_for(b"\n$ ", 2) and buf.count(b"$ ") >= 1:
            ok = True
            break
if ok and a.ctrl_p:
    p.stdin.write(b"\x10")
    wait_for(b"--- end trace", 20)
time.sleep(0.5)
p.terminate()          # only the make/qemu process group we started
try:
    p.wait(10)
except subprocess.TimeoutExpired:
    p.kill()
subprocess.run(["pkill", "-P", str(p.pid)], check=False)
if a.log:
    os.makedirs(os.path.dirname(a.log) or ".", exist_ok=True)
    open(a.log, "wb").write(buf)
sys.exit(0 if ok else 1)
