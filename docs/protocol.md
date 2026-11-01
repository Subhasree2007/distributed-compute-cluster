# Course Project: Distributed Compute Cluster

Operating Systems and Networks, Deadline: 2 December 2026
Team: Kernelchaos

## Team roles

| Member | Role | Folders owned |
|---|---|---|
| Member 1 | Scheduler | `src/scheduler/` |
| Member 2 | Worker | `src/worker/` |
| Member 3 | Client and integration | `src/client/`, `common/`, `tests/m3/` |

---

## Member 3: Client and Integration

### Responsibility
The client program (login, commands, events), the shared networking and logging
code in `common/`, UDP discovery on the client side, and integration testing of
the three programs together.

### Work by project section

| Project section | Marks | Milestone | Status | Files |
|---|---|---|---|---|
| 2C. Scheduler Discovery (UDP), client side | 10 (scheduler responder is Member 1) | 1 | In progress | `common/discovery.h`, `common/discovery.c`, `tests/m3/` |
| 3. The Client: Login | 10 | 1 | Planned | `src/client/main.c` |
| 3. The Client: Commands, submit flags, events | 15 | 1 | Planned | `src/client/commands.c`, `src/client/events.c` |
| 7. Logging (`log_line()` integration) | 10 (shared) | 1 | Planned | `common/log.c` |
| 6. Streaming Logs (`logs -f`, client side) | 20 (shared) | 2 | Planned | `src/client/commands.c` |
| 13. Executable Caching (hashing, transfer protocol) | 35 (shared) | 3 | Planned | `common/sha.c` |
| 8, 10, 12. Client flags `-depends-on`, `-group`, `-preemptible`, `-every`, `crons`, `cancel-cron` | shared | 3 | Planned | `src/client/commands.c` |
| 14. Checkpoints and Migration (`migrate` command) | 30 (shared) | 4 | Planned | `src/client/commands.c` |

### Section 2C: Scheduler Discovery (client side)

Implemented by Member 3, used by both the client and the worker.

- `discover_scheduler()` broadcasts a UDP request, waits up to 2 s for a reply,
  and retries up to 3 times (about 6 s in the worst case).
- `resolve_scheduler()` runs discovery first and uses the command-line address
  only after every retry has failed.
- Discovery runs at startup and again on every reconnect.

**Wire format**


The scheduler's IP is not in the reply. The receiver takes it from the source
address of the datagram. The scheduler's responder socket (Member 1) binds
`0.0.0.0:<discovery_port>` (default 9999) with `SO_REUSEADDR` and `SO_REUSEPORT`.

**Tests**: `sh tests/m3/test_discovery.sh` checks four cases: no responder
(gives up after about 6 s), normal reply, reply only on the third attempt
(about 4 s), and a responder on a different discovery port (not found).

---
