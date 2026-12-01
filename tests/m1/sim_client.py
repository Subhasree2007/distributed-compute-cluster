#!/usr/bin/env python3
"""Simulated client for scheduler integration tests (owner: M1).

Speaks the real client protocol (login, submit, [Event] stream), so the scheduler
and a real worker can be exercised without the interactive client.

    python3 tests/m1/sim_client.py <port> <user> <path> <cores> <ram_mb> <time_s> <prio> [gpu]
    python3 tests/m1/sim_client.py 8080 lordz /bin/ls 1 100 10 2

Prints the submit result, then every [Event] line until the job ends or Ctrl+C.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from simlib import client, submit, recv, S_EVENT, struct   # noqa: E402

STATUS = {0: "OK", 1: "QUEUE_FULL", 2: "INVALID", 3: "INTERNAL"}
END_WORDS = ("COMPLETED", "FAILED", "CANCELLED")


def main():
    if len(sys.argv) < 8:
        print(__doc__)
        return 1
    port, user, path = int(sys.argv[1]), sys.argv[2], sys.argv[3]
    cores, ram, tsec, prio = (int(x) for x in sys.argv[4:8])
    gpu = int(sys.argv[8]) if len(sys.argv) > 8 else 0

    c = client(port, user)
    job_id, status = submit(c, path, cores, ram, tsec, prio, gpu)
    print(f"[submit] job_id={job_id} status={STATUS.get(status, status)}")
    if status != 0:
        return 1
    try:
        while True:
            t, p = recv(c, None)
            if t != S_EVENT:
                continue
            jid, txt = struct.unpack("!I256s", p)
            txt = txt.split(b"\0")[0].decode()
            print("[Event]", txt)
            if jid == job_id and any(w in txt for w in END_WORDS):
                return 0
    except KeyboardInterrupt:
        return 0
    except EOFError:
        print("scheduler closed the connection")
        return 1


if __name__ == "__main__":
    sys.exit(main())
