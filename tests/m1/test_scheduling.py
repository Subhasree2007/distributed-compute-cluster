# Scheduler tests (owner: M1): submit, queue limits, FIFO/PRIORITY order, aging, load-aware choice.
# Uses a simulated client and worker. Run from the repo root after `make scheduler`:  python3 tests/m1/test_scheduling.py
import socket, struct, subprocess, time, sys, os, signal

LOGIN, SUBMIT, S_ACK, S_EVENT = 100, 101, 106, 107
REG_ACK, ASSIGN = 200, 201
W_REG, W_HB, W_DONE = 300, 301, 303
COMPLETED, FAILED, QUEUED = 3, 4, 1

def recvn(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: raise EOFError
        b += c
    return b
def send(s, t, p=b""): s.sendall(struct.pack("!II", t, len(p)) + p)
def recv(s, timeout=3):
    s.settimeout(timeout)
    t, l = struct.unpack("!II", recvn(s, 8))
    return t, (recvn(s, l) if l else b"")

class Sched:
    def __init__(self, port, algo, tag):
        self.port = port
        self.log = open(f"/tmp/sched_{tag}.log", "w")
        self.p = subprocess.Popen(["./scheduler", str(port), algo, "-discovery-port", str(port + 1000)],
                                  stdout=self.log, stderr=subprocess.STDOUT)
        time.sleep(0.5)
    def stop(self):
        self.p.kill(); self.p.wait(); self.log.close()
    def text(self):
        return open(self.log.name).read()

def client(port, user):
    c = socket.create_connection(("127.0.0.1", port))
    send(c, LOGIN, user.encode().ljust(32, b"\0")); time.sleep(0.1); return c
def worker(port, cores, ram, gpu=0):
    w = socket.create_connection(("127.0.0.1", port))
    send(w, W_REG, struct.pack("!III", cores, ram, gpu))
    t, p = recv(w); assert t == REG_ACK
    return w, struct.unpack("!I", p)[0]
def hb(w, cpu, jobs=0): send(w, W_HB, struct.pack("!II", cpu, jobs)); time.sleep(0.15)
def submit(c, path, cores, ram, t, prio, gpu=0):
    send(c, SUBMIT, path.encode().ljust(256, b"\0") + struct.pack("!IIIII", cores, ram, t, prio, gpu))
    ty, p = recv(c); assert ty == S_ACK
    return struct.unpack("!ii", p)
def event(c, timeout=3):
    ty, p = recv(c, timeout); assert ty == S_EVENT, ty
    jid, txt = struct.unpack("!I256s", p); return jid, txt.split(b"\0")[0].decode()
def assign(w, timeout=3):
    ty, p = recv(w, timeout); assert ty == ASSIGN, ty
    f = struct.unpack("!8I256s65s3x", p)
    return dict(job=f[0], cores=f[1], ram=f[2], time=f[3], gpu=f[4], mode=f[5], size=f[6], ckpt=f[7],
                path=f[8].split(b"\0")[0].decode())
def no_assign(w, secs=1.3):
    try: recv(w, secs); return False
    except socket.timeout: return True
def done(w, job, state=COMPLETED, code=0, diag=b""):
    send(w, W_DONE, struct.pack("!IIiII128s", job, state, code, 5, 100, diag)); time.sleep(0.15)

ok = lambda m: print("PASS:", m)
def check(cond, m):
    if not cond: print("FAIL:", m); sys.exit(1)
    ok(m)

# ---- 1. submit, assign, events, resources freed ----
s = Sched(18101, "PRIORITY", "1")
w, wid = worker(18101, 4, 2048); check(wid == 1001, "worker id 1001")
c = client(18101, "lordz")
check(submit(c, "./matrix", 2, 1024, 10, 1) == (1, 0), "submit ack job 1 status OK")
a = assign(w)
check((a["job"], a["cores"], a["ram"], a["time"], a["gpu"], a["mode"], a["path"]) == (1, 2, 1024, 10, 0, 0, "./matrix"), "assign fields correct")
check(event(c) == (1, "Job 1 RUNNING on Worker 1001."), "owner gets RUNNING event")
check(submit(c, "./big", 4, 100, 5, 2) == (2, 0), "submit job 2 (needs 4 cores)")
check(no_assign(w), "job 2 waits: only 2 cores free")
done(w, 1)
check(event(c) == (1, "Job 1 COMPLETED successfully."), "COMPLETED event")
a = assign(w); check(a["job"] == 2, "after job 1 ends its cores are free and job 2 starts")
check(event(c) == (2, "Job 2 RUNNING on Worker 1001."), "RUNNING event for job 2")
done(w, 2, FAILED, 127, b"Exited with code 127 (command not found).")
check(event(c) == (2, "Job 2 FAILED. Reason: Exited with code 127 (command not found)."), "FAILED event has diagnosis")
# other user must not get lordz's events
k = client(18101, "kaush"); submit(k, "./x", 1, 10, 5, 3); assign(w)
c.settimeout(0.8)
try: c.recv(1); check(False, "kaush job leaked to lordz")
except socket.timeout: ok("events go only to the owner")
s.stop()
check("Job 1 SUBMITTED by lordz" in s.text(), "log: Job 1 SUBMITTED by lordz")

# ---- 2. FIFO blocks, PRIORITY skips ----
s = Sched(18102, "FIFO", "2"); w, _ = worker(18102, 2, 1024); c = client(18102, "a")
submit(c, "./a", 4, 10, 5, 1); submit(c, "./b", 1, 10, 5, 1)
check(no_assign(w), "FIFO: small job does not skip the blocked oldest job"); s.stop()
s = Sched(18103, "PRIORITY", "3"); w, _ = worker(18103, 2, 1024); c = client(18103, "a")
submit(c, "./a", 4, 10, 5, 1); submit(c, "./b", 1, 10, 5, 1)
check(assign(w)["job"] == 2, "PRIORITY: small job runs while the big one waits"); s.stop()

# ---- 3. priority order, then aging ----
s = Sched(18104, "PRIORITY", "4"); c = client(18104, "a")
submit(c, "./p3", 1, 10, 5, 3); submit(c, "./p1", 1, 10, 5, 1); submit(c, "./p2", 1, 10, 5, 2)
w, _ = worker(18104, 1, 1024)
order = []
for _ in range(3):
    a = assign(w); order.append(a["job"]); done(w, a["job"])
check(order == [2, 3, 1], f"priority order 1,2,3 -> jobs {order}"); s.stop()
s = Sched(18105, "PRIORITY", "5"); c = client(18105, "a")
submit(c, "./old3", 1, 10, 5, 3); time.sleep(10.6); submit(c, "./new2", 1, 10, 5, 2)
w, _ = worker(18105, 1, 1024)
check(assign(w)["job"] == 1, "aging: prio-3 job waited 10s so it ties with prio 2 and is older"); s.stop()

# ---- 4. load-aware choice ----
s = Sched(18106, "PRIORITY", "6")
w1, _ = worker(18106, 4, 2048); w2, _ = worker(18106, 4, 2048)
hb(w1, 61); hb(w2, 8); c = client(18106, "a"); submit(c, "./j", 1, 10, 5, 2)
check(assign(w2)["job"] == 1 and no_assign(w1, 0.5), "job goes to the less busy worker 1002")
time.sleep(0.2); s.stop()
check("Job 1 -> Worker 1002 (chosen over 1001: CPU 8% vs 61%)" in s.text(), "log shows decision and reason")

# ---- 5. queue full + invalid ----
s = Sched(18107, "FIFO", "7"); c = client(18107, "a")
for i in range(1024): 
    r = submit(c, "./j", 1, 10, 5, 2); assert r[1] == 0, (i, r)
ok("1024 jobs accepted")
check(submit(c, "./j", 1, 10, 5, 2) == (-1, 1), "1025th submit gets QUEUE_FULL")
check(submit(c, "./j", 1, 10, 5, 9)[1] == 2, "invalid priority gets INVALID")
s.stop()
print("ALL TESTS PASSED")
