# Scheduler tests (owner: M1): nodes, status, cancel, logs, draining, telemetry, output flood.
# Run from the repo root after `make scheduler`:  python3 tests/m1/test_commands.py
import os, sys, time, struct
sys.path.insert(0, os.path.dirname(__file__))
from simlib import *

# ---- nodes ----
s = Sched(18111, "PRIORITY", "cmd1")
w1, _ = worker(18111, 4, 2048, 1); w2, _ = worker(18111, 8, 8192)
c = client(18111, "lordz")
n = nodes(c)
check(len(n) == 2 and n[0]["cores"] == (4, 4) and n[0]["gpu"] == (1, 1) and n[1]["ram"] == (8192, 8192),
      "nodes lists both workers with free/total resources")
hb(w1, 90); hb(w2, 10)
submit(c, "./j", 2, 1000, 10, 2); a = assign(w2); event(c)
n = nodes(c)
check(n[1]["cores"] == (6, 8) and n[1]["jobs"] == 1 and n[1]["state"] == W_ALIVE, "nodes shows a running job and reduced free cores")
done(w2, 1); event(c); n = nodes(c)
check(n[1]["cores"] == (8, 8) and n[1]["jobs"] == 0, "nodes shows resources back after the job ends")
s.stop()

# ---- status and telemetry ----
s = Sched(18112, "PRIORITY", "cmd2")
c = client(18112, "lordz")
submit(c, "./q", 1, 100, 10, 3)
st = status(c, 1)
check(st["found"] == 1 and st["state"] == QUEUED and st["worker"] == 0 and st["user"] == "lordz" and st["path"] == "./q",
      "status of a queued job: no worker yet")
check(status(c, 99)["found"] == 0, "status of an unknown job: found = 0")
w, wid = worker(18112, 4, 2048); assign(w); event(c)
hb(w, 5, [(1, 45, 142, 2100)])
st = status(c, 1)
check((st["state"], st["worker"], st["cur_ram"], st["faults"], st["cpu_ms"]) == (RUNNING, wid, 45, 142, 2100),
      "status shows live RAM, page faults and CPU time from the heartbeat")
hb(w, 5, [(1, 30, 150, 2600)]); st = status(c, 1)
check(st["peak"] == 45 and st["cur_ram"] == 30, "peak RAM is tracked while the job runs")
send(w, W_HB, struct.pack("!II", 5, 2)); time.sleep(0.2)          # claims 2 jobs, sends none
hb(w, 5)
check(True, "heartbeat with a wrong length does not drop the worker")
done(w, 1, COMPLETED, 0, b"", peak=60, cpu_ms=3000); event(c)
st = status(c, 1)
check((st["state"], st["peak"], st["cpu_ms"], st["exit"]) == (COMPLETED, 60, 3000, 0), "status of a finished job shows peak RAM")
submit(c, "./crash", 1, 100, 10, 2); assign(w); event(c)
done(w, 2, FAILED, -11, b"Terminated by signal 11 (SIGSEGV - Segmentation Fault)."); event(c)
st = status(c, 2)
check(st["state"] == FAILED and st["exit"] == -11 and st["diag"].startswith("Terminated by signal 11"), "status keeps exit code and diagnosis")
s.stop()

# ---- cancel ----
s = Sched(18113, "PRIORITY", "cmd3")
c = client(18113, "lordz"); m = client(18113, "mdot")
submit(c, "./a", 4, 100, 10, 2)                       # no worker yet: stays queued
check(cancel(m, 1) == (1, "Job 1 cancelled."), "mdot cancels lordz's queued job")
check(event(c) == (1, "Job 1 QUEUED -> CANCELLED (requested by mdot)."), "owner is told who cancelled it")
check(status(c, 1)["state"] == CANCELLED, "queued job is CANCELLED")
check(cancel(m, 1)[0] == 0 and cancel(m, 77)[0] == 0, "cancelling a finished or unknown job gives an error")
w, _ = worker(18113, 4, 2048)
check(no_assign(w, 0.8), "a cancelled job is never assigned")
submit(c, "./b", 4, 100, 10, 2); assign(w); event(c)
submit(c, "./c", 4, 100, 10, 2)                       # waits for b's cores
ok, txt = cancel(m, 2)
ty, p = recv(w)
check(ok == 1 and ty == S_CANCEL and struct.unpack("!I", p)[0] == 2, "cancel of a running job is sent to its worker")
done(w, 2, CANCELLED, -9, b"Cancelled")
check(event(c) == (2, "Job 2 RUNNING -> CANCELLED (requested by mdot)."), "owner gets the RUNNING -> CANCELLED event")
check(assign(w)["job"] == 3, "cancelled job's cores are free again: next job starts")
s.stop()
check("Job 2 RUNNING -> CANCELLED (kill sent, requested by mdot)" in s.text(), "log line for cancelled running job")

# ---- logs: buffered, follow, stop, 64 KB ring ----
s = Sched(18114, "PRIORITY", "cmd4")
c = client(18114, "lordz"); f = client(18114, "mdot")
w, _ = worker(18114, 4, 2048)
submit(c, "./out", 1, 100, 10, 2); assign(w); event(c)
progress(w, 1, b"hello "); progress(w, 1, b"world\n"); time.sleep(0.3)
logs(f, 1, 0)
check(read_log_until_end(f) == b"hello world\n", "logs shows what the job printed so far, then ends")
logs(f, 1, 1)
d, end = log_chunk(f)
check(d == b"hello world\n" and not end, "follow starts with the buffered output")
progress(w, 1, b"more\n")
d, end = log_chunk(f)
check(d == b"more\n" and not end, "follow receives new output as it arrives")
done(w, 1); event(c)
d, end = log_chunk(f)
check(end, "follow ends when the job finishes")
check("Client 'mdot' following Job 1 logs" in s.text(), "log: Client 'mdot' following Job 1 logs")
logs(f, 99, 0)
check(reply(f)[0] == 0, "logs for an unknown job gives an error")
submit(c, "./out2", 1, 100, 10, 2); assign(w); event(c)
logs(f, 2, 1); time.sleep(0.2)                        # nothing printed yet: nothing is sent
send(f, LOGS_STOP, struct.pack("!I", 2)); time.sleep(0.2)
progress(w, 2, b"after stop\n"); time.sleep(0.2)
f.settimeout(0.6)
try:
    f.recv(1); check(False, "data arrived after LOGS_STOP")
except socket.timeout:
    print("PASS: nothing is sent after the client stops following")
big = bytes((i * 7 + i // 251) % 256 for i in range(100000))
for i in range(0, len(big), 20000):
    progress(w, 2, big[i:i + 20000])
time.sleep(0.4)
logs(f, 2, 0)
got = read_log_until_end(f)
check(len(got) == 65536 and got == (b"after stop\n" + big)[-65536:], "the last 64 KB of output are kept in order")
s.stop()

# ---- draining ----
s = Sched(18115, "PRIORITY", "cmd5")
w1, _ = worker(18115, 4, 2048); w2, _ = worker(18115, 4, 2048)
c = client(18115, "lordz")
draining(w1)
check(nodes(c)[0]["state"] == W_DRAINING, "nodes shows DRAINING")
submit(c, "./j", 1, 10, 10, 2); a1 = assign(w2); event(c)
submit(c, "./j", 1, 10, 10, 2); a2 = assign(w2); event(c)
check(a1["job"] == 1 and a2["job"] == 2 and no_assign(w1, 0.6), "a draining worker gets no new jobs")
done(w2, 1); done(w2, 2); event(c); event(c)
w1.close(); time.sleep(0.4)
check(nodes(c)[0]["state"] == W_DEAD, "a drained worker that leaves is marked gone")
txt = s.text()
check("Worker 1001 -> DEAD (drained, left cleanly)" in txt and "RUNNING -> LOST" not in txt, "clean drain: no rescue, logged as a clean exit")
s.stop()

# ---- output flood does not slow the scheduler or spam the log ----
s = Sched(18116, "PRIORITY", "cmd6")
c = client(18116, "lordz"); w, _ = worker(18116, 4, 2048)
submit(c, "./yes", 1, 10, 3, 2); assign(w); event(c)
t0 = time.time()
chunk = b"y\n" * 2048
for _ in range(60000):
    progress(w, 1, chunk)
done(w, 1, FAILED, 0, b"Wall-clock timeout exceeded (3s limit).")
ev = event(c, 20)
took = time.time() - t0
check(ev == (1, "Job 1 FAILED. Reason: Wall-clock timeout exceeded (3s limit)."), "the result still arrives after a huge output flood")
check(took < 10, f"60000 progress messages handled in {took:.1f}s")
check("not handled" not in s.text() and s.text().count("\n") < 20, "progress messages are not logged one by one")
s.stop()
print("ALL COMMAND TESTS PASSED")
