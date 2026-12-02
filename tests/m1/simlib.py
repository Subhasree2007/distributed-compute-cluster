"""Helpers for the scheduler tests (owner: M1): a simulated client and worker.

Everything here speaks the real wire protocol, all integers in network byte order.
Run the tests from the repo root after `make scheduler`.
"""
import atexit
import socket
import struct
import subprocess
import time

# message types (see common/protocol.h)
LOGIN, SUBMIT, STATUS, LOGS, CANCEL, NODES, S_ACK, S_EVENT = 100, 101, 102, 103, 104, 105, 106, 107
MIGRATE, CRONS, CANCEL_CRON, LOGS_STOP, S_NODES, S_STATUS, S_REPLY, S_LOG, S_CRONS = range(108, 117)
REG_ACK, ASSIGN, S_CANCEL, S_PREEMPT, S_MIGRATE, S_BINARY = 200, 201, 202, 203, 204, 205
W_REG, W_HB, W_PROGRESS, W_DONE, W_DRAIN, W_CACHE_REPORT, W_CACHE_MISS = 300, 301, 302, 303, 304, 305, 306

# job and worker states
QUEUED, RUNNING, COMPLETED, FAILED, CANCELLED, LOST, FAILED_PERM = 1, 2, 3, 4, 5, 6, 7
W_ALIVE, W_SUSPECTED, W_DEAD, W_DRAINING = 0, 1, 2, 3
LOG_END = 1


def recvn(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise EOFError
        b += c
    return b


def send(s, t, p=b""):
    s.sendall(struct.pack("!II", t, len(p)) + p)


def recv(s, timeout=3):
    s.settimeout(timeout)
    t, n = struct.unpack("!II", recvn(s, 8))
    return t, (recvn(s, n) if n else b"")


class Sched:
    """Starts ./scheduler on a port and collects its log."""

    def __init__(self, port, algo, tag):
        self.log = open(f"/tmp/sched_{tag}.log", "w")
        self.p = subprocess.Popen(["./scheduler", str(port), algo, "-discovery-port", str(port + 1000)],
                                  stdout=self.log, stderr=subprocess.STDOUT)
        self.port = port
        atexit.register(self._kill)
        time.sleep(0.5)

    def _kill(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()

    def stop(self):
        self._kill()
        if not self.log.closed:
            self.log.close()

    def text(self):
        if not self.log.closed:
            self.log.flush()
        return open(self.log.name).read()


# ---------- client side ----------
def client(port, user):
    c = socket.create_connection(("127.0.0.1", port))
    send(c, LOGIN, user.encode().ljust(32, b"\0"))
    time.sleep(0.1)
    return c


def submit(c, path, cores, ram, t, prio, gpu=0, preemptible=0, group=0, every=0, deps=()):
    d = list(deps) + [0] * (32 - len(deps))
    send(c, SUBMIT, path.encode().ljust(256, b"\0") +
         struct.pack("!9I32I", cores, ram, t, prio, gpu, preemptible, group, every, len(deps), *d))
    ty, p = recv(c)
    assert ty == S_ACK, ty
    return struct.unpack("!ii", p)


def event(c, timeout=3):
    ty, p = recv(c, timeout)
    assert ty == S_EVENT, ty
    jid, txt = struct.unpack("!I256s", p)
    return jid, txt.split(b"\0")[0].decode()


def reply(c, timeout=3):
    ty, p = recv(c, timeout)
    assert ty == S_REPLY, ty
    ok, txt = struct.unpack("!i256s", p)
    return ok, txt.split(b"\0")[0].decode()


def nodes(c):
    send(c, NODES)
    ty, p = recv(c)
    assert ty == S_NODES, ty
    n = struct.unpack("!I", p[:4])[0]
    out = []
    for i in range(n):
        f = struct.unpack("!9I", p[4 + 36 * i: 4 + 36 * (i + 1)])
        out.append(dict(id=f[0], state=f[1], cores=(f[3], f[2]), ram=(f[5], f[4]), gpu=(f[7], f[6]), jobs=f[8]))
    return out


def status(c, job_id):
    send(c, STATUS, struct.pack("!I", job_id))
    ty, p = recv(c)
    assert ty == S_STATUS, ty
    f = struct.unpack("!17Ii32s256s128s", p)
    z = lambda b: b.split(b"\0")[0].decode()
    return dict(found=f[0], job=f[1], state=f[2], worker=f[3], attempts=f[4], prio=f[5], cores=f[6],
                ram=f[7], gpu=f[8], time=f[9], cur_ram=f[10], faults=f[11], cpu_ms=f[12], peak=f[13],
                exit=f[17], user=z(f[18]), path=z(f[19]), diag=z(f[20]))


def cancel(c, job_id):
    send(c, CANCEL, struct.pack("!I", job_id))
    return reply(c)


def logs(c, job_id, follow=0):
    send(c, LOGS, struct.pack("!II", job_id, follow))


def log_chunk(c, timeout=3):
    """Returns (data, ended)."""
    ty, p = recv(c, timeout)
    assert ty == S_LOG, ty
    jid, n, flags = struct.unpack("!III", p[:12])
    return p[12:12 + n], bool(flags & LOG_END)


def read_log_until_end(c, timeout=3):
    data = b""
    while True:
        d, end = log_chunk(c, timeout)
        data += d
        if end:
            return data


# ---------- worker side ----------
def worker(port, cores, ram, gpu=0):
    w = socket.create_connection(("127.0.0.1", port))
    send(w, W_REG, struct.pack("!III", cores, ram, gpu))
    t, p = recv(w)
    assert t == REG_ACK
    return w, struct.unpack("!I", p)[0]


def hb(w, cpu, tele=()):
    """Heartbeat with optional telemetry entries (job, cur_ram_mb, page_faults, cpu_ms)."""
    body = struct.pack("!II", cpu, len(tele))
    for t in tele:
        body += struct.pack("!4I", *t)
    send(w, W_HB, body)
    time.sleep(0.15)


def assign(w, timeout=3):
    ty, p = recv(w, timeout)
    assert ty == ASSIGN, ty
    f = struct.unpack("!8I256s65s3x", p)
    return dict(job=f[0], cores=f[1], ram=f[2], time=f[3], gpu=f[4], mode=f[5], size=f[6], ckpt=f[7],
                path=f[8].split(b"\0")[0].decode())


def binary(w, job, size, timeout=5):
    """Reads the MSG_S_BINARY_DATA chunks that follow a mode 1 ASSIGN. Returns the bytes."""
    data = b""
    while len(data) < size:
        ty, p = recv(w, timeout)
        assert ty == S_BINARY, ty
        jid, n = struct.unpack("!II", p[:8])
        assert jid == job and n == len(p) - 8, (jid, n, len(p))
        data += p[8:]
    return data


def cache_report(w, hashes):
    body = struct.pack("!I", len(hashes))
    for h in hashes:
        body += h.encode().ljust(65, b"\0")
    send(w, W_CACHE_REPORT, body)
    time.sleep(0.15)


def cache_miss(w, job, h):
    send(w, W_CACHE_MISS, struct.pack("!I", job) + h.encode().ljust(65, b"\0") + b"\0" * 3)
    time.sleep(0.05)


def stop_msg(w, timeout=3):
    """Next scheduler -> worker message, expected to be CANCEL, PREEMPT or MIGRATE. Returns (type, job)."""
    ty, p = recv(w, timeout)
    return ty, struct.unpack("!I", p[:4])[0]


def no_assign(w, secs=1.3):
    try:
        recv(w, secs)
        return False
    except socket.timeout:
        return True


def done(w, job, state=COMPLETED, code=0, diag=b"", peak=5, cpu_ms=100):
    send(w, W_DONE, struct.pack("!IIiII128s", job, state, code, peak, cpu_ms, diag))
    time.sleep(0.15)


def progress(w, job, data):
    send(w, W_PROGRESS, struct.pack("!II", job, len(data)) + data)


def draining(w):
    send(w, W_DRAIN)
    time.sleep(0.15)


# ---------- reporting ----------
def check(cond, msg):
    if not cond:
        print("FAIL:", msg)
        raise SystemExit(1)
    print("PASS:", msg)
