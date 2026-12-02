# Scheduler tests (owner: M1): argument checks, binary transfer and caching,
# cache-aware worker choice, fair-share quotas and preemption.
# Run from the repo root after `make scheduler`:
#   python3 tests/m1/test_advanced.py
import hashlib, os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from simlib import *


def sha(data):
    return hashlib.sha256(data).hexdigest()


def sub(c, path, cores, ram, t, prio, preemptible=0):
    """Like submit(), but skips any [Event] messages that arrive before the ack."""
    d = [0] * 32
    send(c, SUBMIT, path.encode().ljust(256, b"\0") +
         struct.pack("!9I32I", cores, ram, t, prio, 0, preemptible, 0, 0, 0, *d))
    while True:
        ty, p = recv(c)
        if ty == S_ACK:
            return struct.unpack("!ii", p)


def make_prog(path, data):
    with open(path, "wb") as f:
        f.write(data)
    os.chmod(path, 0o755)


# ---- bad command lines are rejected ----
for args in (["abc", "FIFO"], ["0", "FIFO"], ["70000", "FIFO"], ["18200", "LIFO"],
             ["18200", "FIFO", "-discovery-port", "xyz"], ["18200", "FIFO", "-bogus"]):
    r = subprocess.run(["./scheduler"] + args, capture_output=True, timeout=3)
    check(r.returncode != 0 and b"Usage" in r.stderr, f"rejects {' '.join(args)}")

# ---- transfer, cache hit, changed byte, cache miss ----
prog = "/tmp/osn_m1_prog"
data = os.urandom(150000)                       # several chunks
make_prog(prog, data)
s = Sched(18201, "FIFO", "adv1")
w, wid = worker(18201, 4, 2048)
c = client(18201, "kg")
v = client(18201, "viewer")                     # gets no events, so replies are next on it

sub(c, prog, 1, 10, 5, 2)
a = assign(w)
check(a["mode"] == 1 and a["size"] == len(data), "first run sends the whole file (mode 1)")
check(binary(w, a["job"], a["size"]) == data, "binary arrives intact")
done(w, a["job"])

sub(c, prog, 1, 10, 5, 2)
a = assign(w)
check(a["mode"] == 2, "second run of the same program: already cached (mode 2)")
check(no_assign(w, 0.5), "no binary data follows a cache hit")
done(w, a["job"])

data2 = bytearray(data); data2[100] ^= 0xFF; data2 = bytes(data2)
make_prog(prog, data2)
sub(c, prog, 1, 10, 5, 2)
a = assign(w)
check(a["mode"] == 1, "one byte changed: new hash, full transfer")
check(binary(w, a["job"], a["size"]) == data2, "changed binary arrives intact")
done(w, a["job"])

sub(c, prog, 1, 10, 5, 2)
a = assign(w)
check(a["mode"] == 2, "changed binary is now cached")
cache_miss(w, a["job"], sha(data2))              # worker lost the file
done(w, a["job"], QUEUED, 0, b"Cached binary missing")
a2 = assign(w)
check(a2["job"] == a["job"] and a2["mode"] == 1, "after a cache miss the full file is re-sent")
binary(w, a2["job"], a2["size"])
check(status(v, a["job"])["attempts"] == 1, "cache miss does not use up an attempt")
done(w, a2["job"])

sub(c, "ls", 1, 10, 5, 2)
check(assign(w)["mode"] == 0, "PATH command is run by name, nothing sent")
s.stop()
t = s.text()
check("already cached" in t and "not sending" in t, "log: already cached, not sending")
check("no longer has" in t, "log: worker reported the missing file")

# ---- worker choice: idle > cached > CPU ----
make_prog(prog, data)
s = Sched(18202, "PRIORITY", "adv2")
w1, id1 = worker(18202, 4, 2048)
w2, id2 = worker(18202, 4, 2048)
cache_report(w1, [sha(data)])                   # w1 already has the program
hb(w1, 50); hb(w2, 5)                           # w1 even has the higher CPU load
c = client(18202, "kg")
sub(c, prog, 1, 10, 30, 2)
a = assign(w1, 2)
check(a["mode"] == 2, "both idle: the worker with the binary cached wins over lower CPU")
sub(c, prog, 1, 10, 30, 2)
a = assign(w2, 2)
check(a["mode"] == 1, "cached worker is busy: idle worker without the binary wins")
binary(w2, a["job"], a["size"])
s.stop()
t = s.text()
check(f"chosen over {id2}: binary cached vs not cached, both idle" in t, "log: cached vs not cached")
check(f"chosen over {id1}: idle vs busy" in t, "log: idle vs busy")

# ---- a reconnecting worker's cache report is used ----
s = Sched(18203, "FIFO", "adv3")
w, _ = worker(18203, 4, 2048)
cache_report(w, [sha(data)])
c = client(18203, "kg")
sub(c, prog, 1, 10, 5, 2)
check(assign(w)["mode"] == 2, "hashes from the cache report count as cached")
s.stop()

# ---- quotas (spec example, single 4-core worker) ----
s = Sched(18204, "FIFO", "adv4")
w, _ = worker(18204, 4, 2048)
m = client(18204, "mdot"); k = client(18204, "kaush")
sub(m, "./big", 3, 10, 60, 2); check(assign(w)["job"] == 1, "mdot's 3-core job runs")
sub(m, "./more", 2, 10, 60, 1)                  # higher priority than kaush's job
sub(k, "./small", 1, 10, 60, 3)
a = assign(w)
check(a["job"] == 3, "mdot over quota (3/4 cores): kaush's job runs instead")
time.sleep(2.2)                                 # a couple more passes
s.stop()
t = s.text()
check(t.count("Skipping Job 2 (user mdot, quota exceeded) in favor of Job 3 (user kaush)") == 1,
      "skip logged once, not on every tick")

s = Sched(18205, "FIFO", "adv5")
w, _ = worker(18205, 4, 2048)
m = client(18205, "mdot"); k = client(18205, "kaush")
sub(m, "./half", 2, 10, 60, 2); assign(w)
sub(m, "./next", 1, 10, 60, 2)
sub(k, "./other", 1, 10, 60, 2)
check(assign(w)["job"] == 2, "exactly 50% is not over quota: mdot's next job runs in order")
s.stop()
check("Skipping" not in s.text(), "no skip at exactly 50%")

# ---- preemption ----
s = Sched(18206, "PRIORITY", "adv6")
w, wid = worker(18206, 4, 2048)
m = client(18206, "mdot"); l = client(18206, "lordz"); v = client(18206, "viewer")
sub(m, "./A", 2, 10, 60, 3, preemptible=1); assign(w)   # job 1, prio 3
sub(m, "./B", 1, 10, 60, 2, preemptible=1); assign(w)   # job 2, prio 2
sub(m, "./C", 1, 10, 60, 3, preemptible=1); assign(w)   # job 3, prio 3, newest
sub(l, "./P", 2, 10, 60, 1)                             # job 4, needs 2 cores, none free
kills = {stop_msg(w), stop_msg(w)}
check(kills == {(S_PREEMPT, 3), (S_PREEMPT, 1)}, "kills C then A (lowest prio, newest first), not B")
check(no_assign(w, 1.5), "no further kills while waiting")
done(w, 3, QUEUED, 0, b"Preempted"); done(w, 1, QUEUED, 0, b"Preempted")
a = assign(w)
check(a["job"] == 4, "the priority 1 job takes the freed cores first")
st = status(v, 1)
check(st["state"] == QUEUED and st["attempts"] == 0, "preempted job is QUEUED again, no attempt used")
a = assign(w)
check(a["job"] == 3, "after it starts, the preempted 1-core job fits again")
s.stop()

# ---- hold released when the priority 1 job is cancelled before starting ----
s = Sched(18207, "PRIORITY", "adv7")
w, wid = worker(18207, 2, 2048)
m = client(18207, "mdot"); l = client(18207, "lordz"); v = client(18207, "viewer")
sub(m, "./A", 2, 10, 60, 3, preemptible=1); assign(w)   # job 1
sub(l, "./P", 2, 4000, 60, 1)                           # job 2: RAM never fits
check(no_assign(w, 1.2), "no preemption when killing cannot free enough")
sub(l, "./Q", 2, 10, 60, 1)                             # job 3
check(stop_msg(w) == (S_PREEMPT, 1), "job 1 preempted for job 3")
cancel(v, 3)                                            # v gets no events
done(w, 1, QUEUED, 0, b"Preempted")
check(assign(w)["job"] == 1, "prio 1 job cancelled before starting: hold released, job 1 runs again")
s.stop()

print("ALL ADVANCED SCHEDULER TESTS PASSED")
