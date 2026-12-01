# Scheduler tests (owner: M1): submit, queue limits, FIFO/PRIORITY order, aging, load-aware choice.
# Uses a simulated client and worker. Run from the repo root after `make scheduler`:
#   python3 tests/m1/test_scheduling.py
import os, sys, time, socket
sys.path.insert(0, os.path.dirname(__file__))
from simlib import *

# ---- submit, assign, events, resources freed ----
s = Sched(18101, "PRIORITY", "sch1")
w, wid = worker(18101, 4, 2048)
check(wid == 1001, "worker id 1001")
c = client(18101, "lordz")
check(submit(c, "./matrix", 2, 1024, 10, 1) == (1, 0), "submit ack job 1 status OK")
a = assign(w)
check((a["job"], a["cores"], a["ram"], a["time"], a["gpu"], a["mode"], a["path"]) ==
      (1, 2, 1024, 10, 0, 0, "./matrix"), "assign fields correct")
check(event(c) == (1, "Job 1 RUNNING on Worker 1001."), "owner gets RUNNING event")
check(submit(c, "./big", 4, 100, 5, 2) == (2, 0), "submit job 2 (needs 4 cores)")
check(no_assign(w), "job 2 waits: only 2 cores free")
done(w, 1)
check(event(c) == (1, "Job 1 COMPLETED successfully."), "COMPLETED event")
check(assign(w)["job"] == 2, "after job 1 ends its cores are free and job 2 starts")
check(event(c) == (2, "Job 2 RUNNING on Worker 1001."), "RUNNING event for job 2")
done(w, 2, FAILED, 127, b"Exited with code 127 (command not found).")
check(event(c) == (2, "Job 2 FAILED. Reason: Exited with code 127 (command not found)."), "FAILED event has diagnosis")
k = client(18101, "kaush"); submit(k, "./x", 1, 10, 5, 3); assign(w)
c.settimeout(0.8)
try:
    c.recv(1); check(False, "kaush job leaked to lordz")
except socket.timeout:
    print("PASS: events go only to the owner")
check(submit(c, "./x", 1, 10, 5, 2, deps=[1])[1] == 2, "dependencies are refused until Section 8 exists")
s.stop()
check("Job 1 SUBMITTED by lordz" in s.text(), "log: Job 1 SUBMITTED by lordz")

# ---- FIFO blocks, PRIORITY skips ----
s = Sched(18102, "FIFO", "sch2"); w, _ = worker(18102, 2, 1024); c = client(18102, "a")
submit(c, "./a", 4, 10, 5, 1); submit(c, "./b", 1, 10, 5, 1)
check(no_assign(w), "FIFO: small job does not skip the blocked oldest job"); s.stop()
s = Sched(18103, "PRIORITY", "sch3"); w, _ = worker(18103, 2, 1024); c = client(18103, "a")
submit(c, "./a", 4, 10, 5, 1); submit(c, "./b", 1, 10, 5, 1)
check(assign(w)["job"] == 2, "PRIORITY: small job runs while the big one waits"); s.stop()

# ---- priority order, then aging ----
s = Sched(18104, "PRIORITY", "sch4"); c = client(18104, "a")
submit(c, "./p3", 1, 10, 5, 3); submit(c, "./p1", 1, 10, 5, 1); submit(c, "./p2", 1, 10, 5, 2)
w, _ = worker(18104, 1, 1024)
order = []
for _ in range(3):
    a = assign(w); order.append(a["job"]); done(w, a["job"])
check(order == [2, 3, 1], f"priority order 1,2,3 -> jobs {order}"); s.stop()
s = Sched(18105, "PRIORITY", "sch5"); c = client(18105, "a")
submit(c, "./old3", 1, 10, 5, 3); time.sleep(10.6); submit(c, "./new2", 1, 10, 5, 2)
w, _ = worker(18105, 1, 1024)
check(assign(w)["job"] == 1, "aging: prio-3 job waited 10s so it ties with prio 2 and is older"); s.stop()

# ---- load-aware choice ----
s = Sched(18106, "PRIORITY", "sch6")
w1, _ = worker(18106, 4, 2048); w2, _ = worker(18106, 4, 2048)
hb(w1, 61); hb(w2, 8); c = client(18106, "a"); submit(c, "./j", 1, 10, 5, 2)
check(assign(w2)["job"] == 1 and no_assign(w1, 0.5), "job goes to the less busy worker 1002")
time.sleep(0.2); s.stop()
check("Job 1 -> Worker 1002 (chosen over 1001: CPU 8% vs 61%)" in s.text(), "log shows decision and reason")

# ---- queue full and invalid submits ----
s = Sched(18107, "FIFO", "sch7"); c = client(18107, "a")
for i in range(1024):
    r = submit(c, "./j", 1, 10, 5, 2); assert r[1] == 0, (i, r)
print("PASS: 1024 jobs accepted")
check(submit(c, "./j", 1, 10, 5, 2) == (-1, 1), "1025th submit gets QUEUE_FULL")
check(submit(c, "./j", 1, 10, 5, 9)[1] == 2, "invalid priority gets INVALID")
s.stop()
print("ALL SCHEDULING TESTS PASSED")
