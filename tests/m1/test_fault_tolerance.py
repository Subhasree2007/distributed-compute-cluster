# Scheduler tests (owner: M1): heartbeat timeouts and job rescue (4C).
# Run from the repo root after `make scheduler`:  python3 tests/m1/test_fault_tolerance.py   (about 60 s)
import os, sys, time, socket
sys.path.insert(0, os.path.dirname(__file__))
from simlib import *

# ---- a worker that keeps sending heartbeats stays ALIVE ----
s = Sched(18121, "PRIORITY", "ft1")
w, _ = worker(18121, 4, 2048); c = client(18121, "lordz")
for _ in range(10):
    hb(w, 5); time.sleep(0.85)
check(nodes(c)[0]["state"] == W_ALIVE, "heartbeats every ~1 s keep the worker ALIVE for 10 s")
s.stop()

# ---- a worker busy sending output stays ALIVE even if its heartbeats are late ----
s = Sched(18125, "PRIORITY", "ft1b")
w, _ = worker(18125, 4, 2048); c = client(18125, "lordz")
submit(c, "./noisy", 1, 100, 60, 2); assign(w); event(c)
t0 = time.time()
while time.time() - t0 < 9:                            # output only, no heartbeats at all
    progress(w, 1, b"x" * 1000); time.sleep(0.3)
check(nodes(c)[0]["state"] == W_ALIVE, "a worker that keeps sending output stays ALIVE for 9 s without heartbeats")
check(event(c, 6) == (0, "WARNING: Worker 1001 SUSPECTED (missed heartbeat)."), "once it goes quiet the timeout still applies")
s.stop()

# ---- a frozen worker: SUSPECTED, then DEAD, job rescued ----
s = Sched(18122, "PRIORITY", "ft2")
w1, _ = worker(18122, 4, 2048); c = client(18122, "lordz")
hb(w1, 5)
submit(c, "./long", 1, 100, 60, 2); assign(w1)
check(event(c) == (1, "Job 1 RUNNING on Worker 1001."), "job runs on worker 1001")
t0 = time.time()                                       # worker 1001 now goes silent
w2, _ = worker(18122, 4, 2048)
for ping in range(60):                                 # keep worker 1002 healthy while we wait
    hb(w2, 5)
    try:
        ev = event(c, 0.6)
        break
    except socket.timeout:
        continue
t_susp = time.time() - t0
check(ev == (0, "WARNING: Worker 1001 SUSPECTED (missed heartbeat)."), "owner is warned: SUSPECTED")
check(1.5 <= t_susp <= 4.0, f"SUSPECTED after {t_susp:.1f}s of silence")
no_job = nodes(c)[0]["state"]
check(no_job == W_SUSPECTED, "nodes shows SUSPECTED")
for ping in range(60):
    hb(w2, 5)
    try:
        ev = event(c, 0.6)
        break
    except socket.timeout:
        continue
t_dead = time.time() - t0
check(ev == (0, "WARNING: Worker 1001 DEAD."), "owner is warned: DEAD")
check(5.0 <= t_dead <= 8.0, f"DEAD after {t_dead:.1f}s of silence")
check(event(c) == (1, "Job 1 (attempt 1) moved back to QUEUED."), "job moved back to QUEUED")
a = assign(w2)
check(a["job"] == 1 and event(c) == (1, "Job 1 (attempt 2) RUNNING on Worker 1002."), "job restarts on the other worker as attempt 2")
try:
    w1.settimeout(2); data = w1.recv(1)
    check(data == b"", "the scheduler closed the frozen worker's connection")
except (socket.timeout, ConnectionError):
    check(False, "frozen worker's connection was not closed")
txt = s.text()
check("Worker 1001 -> DEAD (3 missed heartbeats)" in txt and "Job 1 RUNNING -> LOST -> QUEUED" in txt, "log lines for DEAD and the rescue")
s.stop()

# ---- a lost connection: SUSPECTED at once, DEAD after the timeout ----
s = Sched(18123, "PRIORITY", "ft3")
w1, _ = worker(18123, 4, 2048); c = client(18123, "lordz")
submit(c, "./j", 1, 100, 60, 2); assign(w1); event(c)
w1.close()
t0 = time.time()
check(event(c, 2) == (0, "WARNING: Worker 1001 SUSPECTED (connection closed)."), "dropped connection: SUSPECTED immediately")
check(event(c, 9) == (0, "WARNING: Worker 1001 DEAD."), "then DEAD when the heartbeat timeout expires")
check(time.time() - t0 <= 7.5, f"DEAD {time.time() - t0:.1f}s after the connection dropped")
check(event(c) == (1, "Job 1 (attempt 1) moved back to QUEUED."), "job is requeued")
s.stop()

# ---- retry limit: three attempts, then FAILED_PERMANENT ----
s = Sched(18124, "PRIORITY", "ft4")
c = client(18124, "lordz")
submit(c, "./doomed", 1, 100, 60, 2)
for attempt in (1, 2, 3):
    w, _ = worker(18124, 4, 2048)
    assign(w, 4)
    ev = event(c, 4)
    check(ev[1].startswith("Job 1") and "RUNNING" in ev[1] and (attempt == 1 or f"attempt {attempt}" in ev[1]),
          f"attempt {attempt} starts: {ev[1]}")
    w.close()
    while True:
        ev = event(c, 10)
        if ev[0] == 1:
            break
check(ev == (1, "Job 1 FAILED_PERMANENT after 3 attempts (worker lost)."), "after 3 attempts the job is FAILED_PERMANENT")
check(status(c, 1)["state"] == FAILED_PERM, "status shows FAILED_PERMANENT")
s.stop()
print("ALL FAULT TOLERANCE TESTS PASSED")
