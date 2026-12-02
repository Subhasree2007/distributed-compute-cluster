# Distributed Compute Cluster (Team Kernelchaos)

Three C programs that together behave like a tiny cloud: a **scheduler** that owns the job
queue, **workers** that run the jobs inside a sandbox, and a **client** where a person types
commands. Everything talks over plain TCP; UDP is used only so that workers and clients can
find the scheduler without typing an address.

```
 client (lordz)  ─┐                              ┌─ worker 1001
 client (kaush)  ─┼── TCP ──  scheduler  ── TCP ──┼─ worker 1002
                  ┘     (UDP discovery)           └─ ...
```

| Part | Folder | Written by |
| --- | --- | --- |
| Part 1: Client and integration | `src/client/`, `common/`, `tests/m3/` | Member 3 |
| Part 2: Scheduler | `src/scheduler/` | Member 1; dependencies, cron and the executable cache by Member 3; checkpoints and migrate by Member 2 |
| Part 3: Worker and checkpoints | `src/worker/` | Member 2 |

Build everything with `make clean && make` (no warnings expected). The makefile picks up every
`.c` file in `common/` and in each program's folder, so a new source file needs no makefile edit.
The message formats are in `common/protocol.h`.

---

# Part 1: Client and integration (Member 3)

The client is where a person logs in, submits jobs and watches them. Besides the client, this
part owns the code all three programs share (networking, logging, discovery, hashing) and the
integration tests that run the whole system together.

---

## 1. Files

| File | What it does |
| --- | --- |
| `src/client/main.c` | Parses `[ip port] [-user name] [-discovery-port P]`, connects, logs in, runs the loop |
| `src/client/session.c` | Discovery, fallback address, TCP connect, login, `session_reconnect()`, the Ctrl+C handler |
| `src/client/repl.c` | The `client>` loop: one `select()` over stdin and the scheduler socket |
| `src/client/commands.c` | Parsing and validation of every command and flag, and printing of every reply |
| `src/client/events.c` | Keeps `[Event]` lines from landing in the middle of `client> ` |
| `common/net.c` | Message framing and send/receive with byte-order-safe headers |
| `common/log.c` | The single `log_line()` function, `[HH:MM:SS] [COMPONENT] text` |
| `common/discovery.c` | UDP discovery (client and worker side) |
| `common/sha.c` | SHA-256 of a file, used for the executable cache |
| `common/protocol.h` | Shared message structs and constants |
| `tests/m3/` | Discovery probes, the counting job, unit test and end-to-end scenarios |

---

## 2. Building and running

```sh
# terminal 1: scheduler (FIFO or PRIORITY)
./scheduler 8080 PRIORITY -discovery-port 19999

# terminal 2: worker (sudo, so the sandbox can drop to the "nobody" user)
sudo ./worker -cores 4 -ram 2048 -gpu 1 -discovery-port 19999

# terminal 3: client
./client -user lordz -discovery-port 19999
```

If discovery gets no answer (some networks block broadcast, and WSL often does), give the
fallback address; it is used only after three failed discovery attempts of 2 s each:

```sh
./worker 192.168.1.20 8080 -cores 4 -ram 2048
./client 192.168.1.20 8080 -user lordz
```

- Use a private `-discovery-port` so other teams on the same network do not answer you, and use
  the same one for all three programs.
- On a hotspot, put every machine on it. The scheduler can be killed and restarted; the client
  and workers find it again by themselves.

### Client commands

After logging in (1 to 31 letters, digits, `_ - .`, or `-user name` to skip the prompt) you get a
`client>` prompt. Events such as `[Event] Job 3 RUNNING on Worker 1001.` appear even while the
prompt is idle.

| Command | What it does |
| --- | --- |
| `nodes` | Every worker: state, free/total cores, RAM, GPUs, running jobs |
| `submit <binary> -cores N -ram MB -time S -prio 1-3 [-gpu N]` | Submit a job |
| `... -depends-on 1,2,g3` | Wait for jobs 1 and 2 and every job that was in group 3 at submit time |
| `... -group 3`, `... -preemptible` | Put the job in a group, allow it to be preempted |
| `... -every 30` | Register a recurring template instead of a job |
| `status <id>` | State, worker, live RAM / page faults / CPU time, peak RAM, checkpoint, failure reason |
| `logs <id>` | What the job has printed so far |
| `logs <id> -f` | Follow live. Ctrl+C returns to the prompt, it does not quit the client |
| `cancel <id>` | Cancel a queued, waiting or running job |
| `migrate <id>` | Move a running job to another worker, resuming from its checkpoint |
| `crons`, `cancel-cron <id>` | List or stop recurring templates |
| `help`, `exit` | |

`<binary>` can be a bare command (`ls`, found in `PATH` on the worker) or a path. Relative paths
such as `./prog` are turned into full paths by the client, because the scheduler runs in another
directory and could not find them.

---

## 3. How it works

### 3.1 Startup and discovery

1. Parse the arguments. A `-user` name that is not valid is ignored and the prompt asks instead.
2. Broadcast a UDP request on the discovery port. Each attempt waits 2 s and there are 3
   attempts. If no reply comes, use the fallback `<ip> <port>`; if there is none, print an
   error and exit.
3. Connect over TCP and send the username as the first message ("Logged in as lordz.").

If the connection drops later, `session_reconnect()` closes the socket, runs discovery again and
logs in again with the saved name, without asking. It keeps trying until it works or the user
presses Ctrl+C.

### 3.2 The loop (`repl_run`)

One `select()` over stdin and the scheduler socket, so scheduler events appear even when the
user is idle at the prompt. Keyboard input is buffered and run line by line.

After a command that expects an answer, the prompt is held back (and stdin is not read) until
the reply arrives, with a 5 s timeout. `logs -f` waits without a timeout. Ctrl+C is handled by
a signal handler installed **without** `SA_RESTART`, so `select()` returns and the loop can:
stop following and return to the prompt, stop waiting for a reply, or clear the half-typed line.

### 3.3 Commands

`commands.c` has one function per command and a small table to dispatch them. Every flag is
checked on the client (required flags, number ranges, `-prio` 1 to 3, a dependency list such as
`1,2,g3`) and a bad command is explained and never sent. `-every` together with `-depends-on` is
rejected on the client as well. Every number goes on the wire in network byte order.

Replies are printed in one place each: a text reply (cancel, migrate, cancel-cron), the worker
table, the job status, the cron list, the submit result (including `QUEUE_FULL`) and chunks of
job output. The end of a followed log prints `-- Job N finished --`.

### 3.4 Events

`MSG_S_EVENT` lines are printed as `[Event] <text>`. Before printing, `events.c` erases the
prompt if it is on screen and the loop redraws it afterwards, so text never ends up in the middle
of `client> `.

### 3.5 Shared code and integration

- `net.c` sends and receives whole messages (an 8 byte header with type and length, then the
  payload). The client ignores SIGPIPE, so writing to a closed socket gives an error that triggers
  a reconnect instead of killing the program.
- `log.c` is the only place that writes log lines, so every program has the same format.
- `sha.c` hashes a file with SHA-256; the scheduler uses it to recognise a program by content.
- Integration: we run the three programs together with `tests/m3/e2e/run.py`, and check
  the logs of all three.

---

## 4. Messages (client side)

| Direction | Message | When |
| --- | --- | --- |
| client -> scheduler | `MSG_C_LOGIN` | first message after every connect |
| client -> scheduler | `MSG_C_SUBMIT` | `submit`, with flags, dependencies, group, preemptible, every |
| client -> scheduler | `MSG_C_STATUS` / `MSG_C_CANCEL` / `MSG_C_MIGRATE` | `status`, `cancel`, `migrate` (a job id) |
| client -> scheduler | `MSG_C_NODES` / `MSG_C_CRONS` | `nodes`, `crons` (no payload) |
| client -> scheduler | `MSG_C_CANCEL_CRON` | `cancel-cron` |
| client -> scheduler | `MSG_C_LOGS` / `MSG_C_LOGS_STOP` | `logs`, `logs -f`, and Ctrl+C while following |
| scheduler -> client | `MSG_S_SUBMIT_ACK` | job id (or cron template id) and a status code |
| scheduler -> client | `MSG_S_EVENT` | a state change of one of your jobs, or a worker warning |
| scheduler -> client | `MSG_S_REPLY` | text answer for cancel, migrate, cancel-cron and errors |
| scheduler -> client | `MSG_S_NODES` / `MSG_S_STATUS` / `MSG_S_CRONS` | tables and details |
| scheduler -> client | `MSG_S_LOG_DATA` | a chunk of output; the last chunk has `LOG_END` set |

---

## 5. Assumptions

- The client and the scheduler can read the same files, so the scheduler reads the binary and
  ships it to the worker. A path with a `/` that exists is sent as a file; a bare name is run from
  `PATH` on the worker.
- Relative paths are resolved on the client with `realpath()`. If the file does not exist, a
  warning is printed and the path is sent as typed, so the job fails with the normal
  "command not found" explanation.
- Two clients logged in with the same name are two sessions but one user: they share quotas and
  both receive events for that user's jobs.
- A username is 1 to 31 characters from letters, digits, `_`, `-`, `.`.
- The terminal is a normal Linux terminal (we tested on Ubuntu under WSL).

---

## 6. Limitations

- **Typing while waiting.** While the client waits for a reply, anything typed is kept in the
  terminal's buffer and only runs after the reply arrives.
- **Ctrl+C at the prompt** only clears the line; leave with `exit` or Ctrl+D.
- **Reconnect is silent about lost replies.** If the scheduler goes away right after a command,
  the client says it may or may not have been processed.
- **No macOS testing** of the client; the code avoids Linux-only calls where it can.

---

## 7. Problems we faced and how we fixed them

1. **Branches that built alone but not together.** The client's message constants and event struct
   were never pushed with the protocol change, so `main` failed to compile after a merge.
   **Fix:** shared definitions go in first; everyone rebases on `main` and runs `make clean &&
   make` before pushing.
2. **Files that only existed on one laptop.** `events.h`, `sha.c` and `sha.h` were never
   committed, so `main` had an empty `events.c` and builds failed with "no such file".
   **Fix:** check `git status` before every push.
3. **Rebase conflicts in `session.c`, `main.c` and `repl.h`.** Two versions of the same reconnect
   code collided and one conflict left `repl.h` damaged. **Fix:** resolve by hand, rebuild, and
   compare against known-good copies.
4. **`log_line` takes a component first** (`log_line("CLIENT", "...")`). Early client code assumed
   a printf-style call and did not compile.
5. **Relative paths.** `submit ./prog` failed with "command not found" (exit 127) because the
   scheduler runs elsewhere. **Fix:** the client sends a full path.
6. **Ctrl+C.** By default a signal does not interrupt `select()`, and the default action quits
   the client. **Fix:** install the handler without `SA_RESTART` so `logs -f` can stop and a
   reconnect can be abandoned.
7. **Discovery on real networks.** UDP broadcast was unreliable on WSL and some Wi-Fi.
   **Fix:** the fallback address path, and one discovery port per team.
8. **`submit` cannot pass arguments to a program.** The counting job takes its limit from a
   default (60) instead of the command line.
9. **Hard to test before the scheduler answered everything.** **Fix:** a fake scheduler
   (`tests/m3/fake_scheduler.c`) that answers every client message.

---

## 8. Testing

```sh
# dependencies and cron against stand-ins for the job table; ends with ALL PASSED
gcc -Wall -Wextra -Icommon -Isrc/scheduler -I. tests/m3/test_deps_cron.c \
    src/scheduler/deps.c src/scheduler/cron.c src/scheduler/transfer.c \
    common/net.c common/log.c common/sha.c -o /tmp/t && /tmp/t

# whole system: scheduler + 2 workers + client driven by a scenario file (use sudo)
sudo python3 tests/m3/e2e/run.py tests/m3/e2e/basic.txt    # flow, cache, cron, failures
sudo python3 tests/m3/e2e/run.py tests/m3/e2e/deps.txt     # deps, cascade, logs -f, killed worker

sh tests/m3/test_discovery.sh                              # discovery
```

`tests/m3/count_job.c` counts upward and saves its position through `$OSN_CHECKPOINT_DIR/state`;
it is the job used to demonstrate `migrate`.

| Test | Result |
| --- | --- |
| nodes, submit, status, logs on a real run | work; events arrive at an idle prompt |
| dependency chain, failed dependency, group dependency | WAITING -> QUEUED, cascade CANCELLED, group expanded at submit |
| cron `-every 3`, `crons`, `cancel-cron` twice, unknown id | copies every 3 s; clear errors |
| `logs -f` then Ctrl+C | streams, returns to the prompt |
| worker killed mid-job | SUSPECTED, DEAD, job requeued and run again on the other worker |
| same binary submitted twice | full send, then "already cached" |

The course scenarios are in `sample_test/TEST.md` (run `make` inside `sample_test/`, then submit
`./sample_test/<binary>`). Run them across two or three laptops, since the evaluator may put the
scheduler, workers and clients on different machines.

---

# Part 2: Scheduler (Member 1, with Member 3's dependencies, cron and cache)

The scheduler is the central server. It keeps every job and worker, answers clients, and decides
which worker runs which job.

---

## 1. Files

| File | What it does |
| --- | --- |
| `main.c` | Parses `<port> <FIFO\|PRIORITY> [-discovery-port P]`, starts the responder and the loop |
| `conn.c` | Connection table and the single `poll()` event loop; sends log chunks to followers |
| `discovery_resp.c` | UDP discovery responder, in its own thread |
| `handlers_client.c` | Everything a client sends: login, submit, nodes, status, cancel, logs, crons, migrate |
| `handlers_worker.c` | Everything a worker sends: register, heartbeat, progress, job done, draining, cache, checkpoint |
| `sched.c` | The scheduling pass, aging, quotas, preemption, heartbeat timeouts, rescue of lost jobs |
| `jobs.c` / `jobs.h` | Job table, states and the last 64 KB of output per job |
| `workers.c` / `workers.h` | Worker table, states and free-resource bookkeeping |
| `events.c` | `[Event]` lines to the owner of a job |
| `deps.c` | Dependencies and groups (Member 3) |
| `cron.c` | Recurring templates (Member 3) |
| `transfer.c` | Hashing, binary transfer and per-worker cache tracking (Member 3) |
| `checkpoint.c` | Keeps the newest checkpoint of each job (Member 2) |

---

## 2. Building and running

```sh
./scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
./scheduler 8080 PRIORITY -discovery-port 19999
```

The discovery port defaults to 9999. The scheduler prints a timestamped line for every worker
state change, job state change, scheduling decision and discovery outcome.

---

## 3. How it works

### 3.1 Concurrency

One thread runs a `poll()` loop over the listening socket and every client and worker socket, and
calls `sched_tick()` after each wake-up and at least twice a second. Nothing waits on a thread
lock, so a `status` or `nodes` request is answered inside the loop and never waits behind a
scheduling decision. Only the UDP discovery responder runs in its own thread, and it touches no
scheduler state. The job queue holds up to 1024 queued jobs; a full queue answers `QUEUE_FULL`.

### 3.2 The scheduling pass

The pass runs on submit, on job completion, on a heartbeat and at least once a second:

1. Release due cron copies and move WAITING jobs whose dependencies are done.
2. Take the QUEUED jobs, apply aging (PRIORITY only: one level better for every 10 s waiting,
   never better than 1), and order them. FIFO is by submission; PRIORITY is by effective priority,
   then older first.
3. For each job: skip it if it was preempted and the priority 1 job that took its place has not
   started, or if its user holds more than 50% of the cluster's cores while another user waits.
4. Find workers that are ALIVE, not draining, with enough free cores, RAM and GPUs (a migrated job
   leaves out the worker it came from if another qualifies).
5. Choose: idle before busy, then binary already cached, then lowest CPU, then fewest jobs.
   The decision is logged, for example `chosen over 1002: binary cached vs not cached, both idle`.
6. No worker fits: a priority 1 job tries to preempt just enough preemptible jobs. After that FIFO
   stops the pass and PRIORITY moves on to the next job.
7. Send the saved checkpoint (if any), then the binary or the "already cached" message.

### 3.3 Heartbeats and failures

Workers send a heartbeat every 2 s with CPU load and per-job telemetry. One missed heartbeat makes
a worker SUSPECTED (no new jobs); three (about 6 s) make it DEAD. Its RUNNING jobs go
RUNNING -> LOST -> QUEUED and run elsewhere, up to 3 attempts, after which the job is
FAILED_PERMANENT and the owner is told. A worker that drains (`drain` or Ctrl+C on the worker)
finishes its jobs and leaves; that is not a failure and nothing is rescued.

### 3.4 Dependencies and groups (`deps.c`)

A job submitted with `-depends-on` starts WAITING and is ignored by the pass. Every dependency
list is checked **before** the job is created: an unknown job or group id is rejected, a group
(`g3`) is expanded into the job ids it contains at that moment, and duplicates are removed.
Each scheduler tick, a WAITING job becomes QUEUED when all its dependencies are COMPLETED, and
becomes CANCELLED when one of them ended FAILED, FAILED_PERMANENT or CANCELLED. That repeats
until nothing changes, so cancelling one job cancels everything waiting on it, down the chain.

### 3.5 Recurring jobs (`cron.c`)

`submit ... -every N` does not create a job; it registers a template with its own id (starting at
1) and answers with that id. A timer in the tick puts a copy of the template into the normal queue
whenever it is due: the first copy immediately, then one every N seconds, even if the previous
copy is still running. The owner gets `Cron 1 injected Job 7 (run #3).` `cancel-cron` stops future
copies only, and gives a clear error for an unknown or already cancelled id.

### 3.6 Executable cache (`transfer.c`)

The scheduler hashes each binary once, when the job is submitted (SHA-256). When a job is
assigned to a worker it sends one of three things: mode 0 (a command found in `PATH`, no file),
mode 1 (the whole file, in 32 KB chunks) or mode 2 (the worker already has this hash, so only a
tiny message). The scheduler remembers each worker's hashes from its cache report and forgets one
when the worker says the file is gone; that job is then requeued without using an attempt and
gets the full file. Before a full send the file is hashed again, so a program changed after
submit is never stored under the old hash.

### 3.7 Checkpoints and migrate (written by Member 2, see Part 3 section 4b)

The scheduler keeps the newest checkpoint of each job, sends it to the next worker before the
binary, and `migrate <id>` makes the worker stop the job so it can restart elsewhere.

---

## 4. Messages

The scheduler handles every message type in section 4 of Part 1 (from clients) and the worker
messages listed in Part 3 section 4. The ones it answers or pushes itself are the replies
and events listed in Part 1.

---

## 5. Assumptions

- A dependency on a job that has **already** failed or been cancelled cancels the new job at
  submit time (it could never run). A dependency on a COMPLETED job is satisfied immediately.
- Groups are expanded once, at submit. Jobs that join the group later do not count. A group must
  already exist, and the expanded list is limited to 32 job ids.
- `-every` cannot be combined with `-depends-on`. Cron templates keep their ids after being
  cancelled (ids are never reused), and `crons` lists only active ones.
- If the scheduler stalls, a cron fires once to catch up instead of in a burst. If the queue is
  full, that cron run is skipped.
- The 1024-job limit counts QUEUED jobs only. WAITING jobs are not part of the queue.
- Any path with a `/` that the scheduler can read is hashed and transferred; a bare name is run by
  name from `PATH`.
- The scheduler remembers at most 64 cached programs per worker; more than that are forgotten by
  the scheduler (the worker still has them, so the worst case is one extra transfer).
- Job ids are the position in the job table and are never reused; nothing is saved to disk, so a
  restarted scheduler starts empty.

---

## 6. Limitations

- **Blocking sends.** The scheduler writes to sockets with blocking calls inside its single loop,
  so a client that stops reading (a suspended terminal during `logs -f`) can stall everything.
- **Large binaries.** Sending a big file blocks the loop for the duration of the send.
- **Dead workers.** After a worker is declared DEAD, `nodes` can still show its old free cores
  and job count.
- **No scheduler replication.** Section 15 (`-peers` and the Bully election) is not implemented.
- **No persistence.** Jobs, workers and templates live only in memory.

---

## 7. Problems we faced and how we fixed them

1. **A dependent job could wait forever.** A job depending on one that had already failed would
   have stayed WAITING. **Fix:** check the dependencies when the job is created and cancel it at
   once.
2. **A job was created before its dependencies were validated**, which would have left a dead
   job behind (jobs are never freed). **Fix:** `deps_resolve()` runs before the job exists.
3. **Released jobs waited up to a second.** A job moving from WAITING to QUEUED, or a cron copy,
   only ran at the next one-second tick. **Fix:** both wake the scheduling pass immediately.
4. **Caching never happened.** The binary transfer code existed but the scheduling pass still
   used the old "run by name" assignment, so every job was mode 0. **Fix:** the pass now calls
   the transfer code, which sends mode 0, 1 or 2, and the choice of worker considers the cache.
5. **A program edited between submit and run** would have been cached under the old hash.
   **Fix:** hash it again before a full send.
6. **A worker slot reused for a new worker** inherited the previous worker's cache hashes.
   **Fix:** clear the hash list at registration.
7. **A worker reports more cached programs than we track.** **Fix:** the report is bounded;
   the first 64 are kept and the rest are simply not known to the scheduler.

---

## 8. Testing

See Part 1 section 8 for the commands. What was checked on the real scheduler, with two real
workers started with `sudo`:

| Test | Result |
| --- | --- |
| submit `ls`, then `status` and `logs` | RUNNING and COMPLETED events, output shown |
| same program twice | full send first, then "already cached (sha256 ...) not sending" |
| two idle workers, one with the program cached | the cached one is chosen, and the log says why |
| dependency on a running job | WAITING, then "moved from WAITING to QUEUED", then runs |
| dependency on a job that fails | `WAITING -> CANCELLED (dependency Job 3 FAILED)`, cascades to the next |
| dependency on an unknown job or group | rejected |
| cron `-every 3` | copies every 3 s, listed by `crons`, stopped by `cancel-cron` |
| worker killed with `kill -9` mid-job | SUSPECTED, DEAD, "attempt 1 moved back to QUEUED", "attempt 2 RUNNING on Worker 1002" |
| timeout, segfault, non-zero exit, cancel | explained failure reasons / CANCELLED |

---

# Part 3: Worker and checkpoints (Member 2)

The worker is the program that actually runs jobs. It finds the scheduler, tells it how many
cores / RAM / GPUs it has, and then runs whatever jobs it is given inside a small sandbox. While a
job runs, it streams the job's output back, reports live memory and CPU usage, forwards the job's
checkpoints, and at the end explains why the job finished or failed.

This README covers the worker (`src/worker/`), plus the scheduler side of Section 14
(checkpoints and migration), which I also wrote (section 4b). The message formats are in
`common/protocol.h`.

---

## 1. Files

| File | What it does |
| --- | --- |
| `main.c` | Startup: parse arguments, clamp capacity, discovery + connect + register, reconnect loop, `wlog()` |
| `args.c` | Parses `[ip port] -cores N -ram MB [-gpu N] [-discovery-port P]` |
| `capacity.c` | Clamps `-cores` / `-ram` to what the machine really has |
| `session.c` | The main loop for one connection: messages from the scheduler, heartbeats, job bookkeeping, checkpoints, cache handling |
| `runner.c` | `fork()` + sandbox setup + `execvp()` for one job, and reaping it |
| `diagnose.c` | Turns an exit status into a state + a plain-English reason |
| `output.c` | Reads whatever is new in a job's `output.log` |
| `telemetry.c` | Reads a running job's RAM, page faults and CPU time from `/proc` |
| `drain.c` | `drain` on stdin and Ctrl+C (SIGINT) handling |
| `cache.c` | Executable cache: store, fetch, list, LRU eviction |
| `worker.h` | `job_t`, `worker_cfg_t` and all prototypes |

Test helpers we used: `tests/m2/` (small C programs for the sandbox), plus local fake schedulers
(`fake_sched2.c`, `fake_migrate.py`, `fake_cache.py`) that are not committed.

---

## 2. Building and running

```
make
sudo ./worker [<scheduler_ip> <scheduler_port>] -cores 4 -ram 2048 [-gpu 1] [-discovery-port 45999]
```

- It must run with `sudo` so jobs can be switched to the `nobody` user. Without root it prints a
  warning and runs jobs as the current user (useful for development only).
- The IP and port are only a fallback, used when UDP discovery gets no reply.
- Environment variables (put them after `sudo`, otherwise sudo drops them):

| Variable | Default | Meaning |
| --- | --- | --- |
| `OSN_CACHE_DIR` | `./cache` | Where cached programs are stored. Give each worker on one machine its own folder. |
| `OSN_CACHE_SIZE_MB` | `512` | Cache size limit before LRU eviction starts |

Local commands while it runs: type `drain` and press Enter, or press Ctrl+C (same effect).

---

## 3. How it works

### 3.1 Startup

1. Parse arguments, then clamp cores to `sysconf(_SC_NPROCESSORS_ONLN)` and RAM to physical
   memory, printing a warning if it had to clamp. `-gpu` is just a counter and is not clamped.
2. Create the cache folder and read the cache settings.
3. Find the scheduler with UDP discovery (3 tries, 2 s each); if nothing answers, use the
   fallback address from the command line, or exit with an error if there is none.
4. Connect over TCP and send `MSG_W_REGISTER`. The reply gives the worker its ID, and every log
   line after that is tagged `[WORKER <id>]`.
5. Send a cache report (which programs are already in the cache folder) and start the main loop.

If the connection drops, the worker kills its running jobs, waits a moment, and starts again from
step 3. It gets a new ID from the scheduler, as the spec says.

### 3.2 Main loop (`session_run`)

One thread, one `poll()` over the scheduler socket and stdin, with a 500 ms timeout. Every time
round the loop it:

- handles a message from the scheduler if one arrived (assign, cancel, preempt, migrate),
- checks stdin / Ctrl+C for a drain request,
- runs `tick()` for every active job,
- sends a heartbeat every 2 seconds,
- exits cleanly if it is draining and has no jobs left.

`tick()` does the per-job work every ~500 ms: send new output, send a new checkpoint if there is
one, sample telemetry, enforce the memory limit, enforce the wall-clock limit, enforce the
migration deadline, and reap the job if it has finished.

### 3.3 Running a job (`handle_assign` + `run_job`)

When `MSG_S_ASSIGN_JOB` arrives:

1. If the worker is draining or its job table (64 slots) is full, it does not just drop the job.
   It answers `JOB_DONE` with state `QUEUED`, so the scheduler puts the job back in the queue
   without using an attempt.
2. Delete any old `/tmp/osn_job_<id>` folder (job IDs restart at 1 when the scheduler restarts).
3. If the assignment says there is a checkpoint, receive it and store it as
   `checkpoint/state`. This always comes before the binary.
4. Get the program:
   - mode 0: run it by name from `PATH` (e.g. `ls`),
   - mode 1: receive the file in chunks into the job folder, and also keep a copy in the cache,
   - mode 2: copy it out of the cache. If it is missing, send `MSG_W_CACHE_MISS` and then
     `JOB_DONE` QUEUED ("Cached binary missing") so the scheduler sends the full file next time.
5. `fork()`. In the child, before `execvp()`, in this order:
   1. own working directory `/tmp/osn_job_<id>`, `chown` to `nobody`,
   2. stdout + stderr go to `output.log`, stdin comes from `/dev/null`,
   3. `setgid()` then `setuid()` to `nobody` (return values checked; job is not run if it fails),
   4. `RLIMIT_CPU` = `-time`,
   5. `RLIMIT_AS` = 2 x `-ram` (backstop, see 3.4),
   6. `RLIMIT_NPROC` = 64 (fork-bomb guard),
   7. `OSN_CHECKPOINT_DIR` set to the job's `checkpoint/` folder,
   8. its own process group (`setpgid`), then `execvp()`.
6. The parent records the start time (monotonic clock) and the job becomes active.

### 3.4 Limits

- **Time:** `RLIMIT_CPU` catches CPU-heavy jobs, and the worker itself kills the job with SIGKILL
  once `-time` seconds of real time have passed (so `sleep`-type jobs are stopped too). Both are
  reported as "Wall-clock timeout exceeded (Ns limit)".
- **Memory:** every tick the worker reads the job's resident memory (RSS). If it is above `-ram`,
  the job is killed and reported as "Memory limit exceeded (NMB limit)". `RLIMIT_AS` is still set,
  but at 2 x `-ram`, as a safety net (see Bugs, #11 for why).
- **Processes:** `RLIMIT_NPROC` = 64. Note this counts per user, and all jobs run as `nobody`, so
  all jobs on one worker share these 64.
- **Kill:** every kill (timeout, cancel, memory, preempt, disconnect) goes to the whole process
  group, so child processes started by the job die too.

### 3.5 Output, telemetry, end of a job

- Output: every tick, new bytes in `output.log` are sent as `MSG_W_PROGRESS` (up to 4 KB each).
- Telemetry: every tick the worker reads `/proc/<pid>/stat` and `/proc/<pid>/statm` (RAM, page
  faults, CPU time) and keeps the peak RAM. Heartbeats carry the latest numbers for each job.
- End: the job is reaped with `wait4()`, which also gives its true peak RSS and CPU time, so even
  a job that lived for less than one tick reports real numbers. Then the worker sends the last of
  the output, the last checkpoint, and finally `MSG_W_JOB_DONE` with the state and diagnosis, and
  deletes the job folder.

### 3.6 Diagnosis (`diagnose`)

If the worker killed the job itself, it reports its own reason. Otherwise it looks at the exit
status:

| Situation | Reported as |
| --- | --- |
| exit 0 | COMPLETED, "Exited normally" |
| exit 127 | FAILED, "Exited with code 127 (command not found)" |
| exit 126 | FAILED, "Exited with code 126 (cannot execute: ...)" |
| other exit code | FAILED, "Exited with code N" |
| signal | FAILED, "Terminated by signal 11 (SIGSEGV - Segmentation Fault)" etc. |
| killed for `-time` | FAILED, "Wall-clock timeout exceeded (Ns limit)" |
| killed for `-ram` | FAILED, "Memory limit exceeded (NMB limit)" |
| cancel | CANCELLED, "Cancelled" |
| preempt / migrate | QUEUED, "Preempted" / "Migrated" (no attempt used) |

### 3.7 Cancel, preempt, migrate

- **Cancel / preempt:** SIGKILL to the job's process group; reported as CANCELLED or QUEUED.
- **Migrate:** SIGTERM first, so the job can save one last checkpoint, then SIGKILL 2 seconds
  later if it is still alive. The 2 s is a deadline checked in `tick()`, not a `sleep()`, so the
  worker keeps working meanwhile. Reported as QUEUED "Migrated".
- If a job already has a kill reason, a second one is ignored ("first reason wins"), except that
  a cancel or preempt can still override a migration that is waiting for its 2 s.

### 3.8 Checkpoints

- The job writes `$OSN_CHECKPOINT_DIR/state` (temp file + `rename()`).
- Every tick the worker compares the file's inode, mtime and size with the last one it sent. If
  anything changed, it reads the file (max 8 KB) and sends `MSG_W_CHECKPOINT` with an increasing
  number.
- A checkpoint that was restored from the scheduler is recorded before the job starts, so it is
  not sent back as if it were new, and new checkpoints continue from its number.

### 3.9 Executable cache

- Programs received in full are stored as `cache/<name>_<sha256>`. The scheduler computes the
  hash; the worker only uses it as a file name (and checks that it is hex only).
- A file's modification time is its "last used" time. It is updated whenever a job starts from it.
- After storing a new program, if the folder is over `OSN_CACHE_SIZE_MB`, the least recently used
  programs are deleted until it fits. The program just stored and any program a running job uses
  are never deleted. After an eviction the worker sends a new cache report.

### 3.10 Draining

`drain` or Ctrl+C sends `MSG_W_DRAINING`. The worker stops accepting jobs (it hands new ones back
as QUEUED), keeps sending heartbeats, finishes its current jobs, and then exits with
"Drain complete (0 active jobs). Exiting gracefully." Ctrl+C while not connected just exits.

---

## 4. Messages

| Direction | Message | When |
| --- | --- | --- |
| worker -> scheduler | `MSG_W_REGISTER` | after connecting |
| worker -> scheduler | `MSG_W_HEARTBEAT` | every 2 s: CPU load + one telemetry entry per running job |
| worker -> scheduler | `MSG_W_PROGRESS` | new job output |
| worker -> scheduler | `MSG_W_CHECKPOINT` | a job saved a new checkpoint |
| worker -> scheduler | `MSG_W_JOB_DONE` | job finished, failed, cancelled, or handed back (QUEUED) |
| worker -> scheduler | `MSG_W_DRAINING` | drain started |
| worker -> scheduler | `MSG_W_CACHE_REPORT` | after registering and after every eviction |
| worker -> scheduler | `MSG_W_CACHE_MISS` | mode 2 but the cached file is gone |
| scheduler -> worker | `MSG_S_ASSIGN_JOB` (+ `MSG_S_CHECKPOINT`, `MSG_S_BINARY_DATA`) | run a job |
| scheduler -> worker | `MSG_S_CANCEL_JOB` / `MSG_S_PREEMPT_JOB` / `MSG_S_MIGRATE_JOB` | stop a job |

---

## 4b. Section 14 on the scheduler side (also Member 2)

The worker only saves and restores checkpoints on its own machine. To move a job, the scheduler
has to keep the checkpoint and hand it to the next worker. I wrote that part too:

| File | Change |
| --- | --- |
| `src/scheduler/checkpoint.c/.h` (new) | `ckpt_store()` keeps the newest checkpoint per job (data, number, time it arrived); `ckpt_send()` sends it to a worker |
| `src/scheduler/jobs.h` | `ckpt`, `ckpt_len`, `ckpt_seq`, `ckpt_at` fields in `job_t` |
| `src/scheduler/handlers_worker.c` | `on_checkpoint()` stores `MSG_W_CHECKPOINT`, ignoring checkpoints from a worker the job is no longer on; the "moved back to QUEUED" event names the checkpoint it resumes from |
| `src/scheduler/transfer.c` | when a job with a checkpoint is assigned: `has_checkpoint = 1` and `MSG_S_CHECKPOINT` is sent right after the ASSIGN, before any binary data |
| `src/scheduler/handlers_client.c` | `on_migrate()` for the `migrate <id>` command; `status` fills in the checkpoint number, size and age |
| `src/scheduler/sched.c` | `choose_worker()` skips the worker a migrated job came from, unless no other worker qualifies; `run_pass()` clears that and the old diagnosis when the job starts again |

**How a migration goes:**

1. `migrate 1`: the scheduler checks the job exists and is RUNNING (clear error otherwise),
   sends `MSG_S_MIGRATE_JOB` to its worker and remembers that worker as excluded.
2. The worker sends SIGTERM; the job saves a last checkpoint and exits (or gets SIGKILL after 2 s).
3. The worker sends that checkpoint, then `JOB_DONE` QUEUED "Migrated". The scheduler requeues
   the job without using an attempt.
4. The next scheduling pass picks another worker, sends the ASSIGN, then the checkpoint, then the
   binary. The job starts and reads its `state` file: `RESUMED from saved step 10`.

Because the checkpoint is resent on **every** new start, a job that is preempted (Section 10) or
rescued from a dead worker (Section 4C) also continues from its last checkpoint, with no extra code.
The difference is that a dead worker uses up an attempt, while migrate and preempt do not.

**Failure cases handled:** unknown job, job not RUNNING, `migrate` typed twice, worker unreachable
(error, nothing changes), job without a checkpoint yet (migrates anyway and says it will restart
from the beginning), no other worker qualifies (falls back to the old worker), sending to the new
worker fails (job stays QUEUED for the next pass).

---

## 5. Assumptions

- The worker runs on Linux (we tested on Ubuntu under WSL). Telemetry reads `/proc`.
- It is started with `sudo`, and a `nobody` user exists.
- `/tmp` is writable and not mounted `noexec` (jobs run from `/tmp/osn_job_<id>`).
- One dummy user (`nobody`) for all jobs is acceptable, as the spec says.
- `-cores` and `-gpu` are only bookkeeping for the scheduler; nothing is pinned or reserved.
- The scheduler is trusted to follow the protocol: checkpoint before binary data, and binary
  chunks right after the ASSIGN. A message that breaks the protocol makes the worker drop the
  connection and reconnect, instead of guessing.
- Jobs that want checkpoints write them with temp file + `rename()` and keep them small (8 KB max).
- If several workers run on one machine, each gets its own `OSN_CACHE_DIR`.

---

## 6. Limitations

- **No macOS support.** `telemetry.c` only reads `/proc`; on macOS we would need `proc_pidinfo()`.
  Everyone in our team uses Linux/WSL, so we did not add it.
- **Live RAM is for the main process only.** For a shell script that starts another program, the
  live figure shows the shell. The final peak (from `wait4()`) and the process-group kill do cover
  the children.
- **Memory limit is checked every 500 ms.** A job that allocates very fast can go a little over
  `-ram` before it is killed (the `RLIMIT_AS` backstop at 2 x `-ram` stops anything worse).
- **The fork limit is shared.** `RLIMIT_NPROC` counts all `nobody` processes on the machine, so
  one job forking a lot can make another job's `fork()` fail.
- **One thread.** While a large binary is being received the loop is busy with it. Heartbeats are
  still sent during the transfer, but output of other jobs is delayed until it finishes.
- **At most 64 jobs at once** per worker. More are handed back to the scheduler as QUEUED.
- **Checkpoints over 8 KB are not sent** (logged and skipped).
- Not a full sandbox: no chroot, containers or syscall filtering (as the spec says).

---

## 7. Bugs we faced and how we fixed them

1. **Old job folders were reused.** Job IDs start at 1 again after the scheduler restarts, and an
   old `/tmp/osn_job_1` from a crashed run was still there. The new job streamed the *old*
   `output.log` first, and an old `checkpoint/state` would have made a new job "resume" from
   someone else's checkpoint. **Fix:** delete the folder at the start of every assignment.

2. **Children of a job survived timeout and cancel.** A shell script running `sleep 300` was
   reported as timed out, but the `sleep` kept running (and used up the shared process limit).
   We were only killing the direct child. **Fix:** each job gets its own process group (set in
   both parent and child to avoid a race) and every kill goes to `-pid`.

3. **The time limit fired up to 1 s early.** We used `time()`, which is in whole seconds, so a job
   started at 10.9 s with `-time 3` was killed at 13.0 s. **Fix:** `CLOCK_MONOTONIC` in
   milliseconds (which also cannot jump if the system clock changes).

4. **Jobs read the worker's terminal.** Jobs inherited the worker's stdin, so a job that read
   input froze (SIGTTIN) or could "eat" the `drain` command. **Fix:** stdin is `/dev/null`.

5. **Assignments were dropped silently.** While draining (or with a full job table) the worker
   just ignored a new job, so the scheduler thought it was RUNNING forever and its cores never
   came back. **Fix:** answer with `JOB_DONE` state QUEUED, which the scheduler treats as
   "requeue, no attempt used". Preempt and migrate later used the same convention.

6. **A dead scheduler killed the worker.** Writing to a closed socket raises SIGPIPE, and
   `MSG_NOSIGNAL` does not exist on macOS. **Fix:** ignore SIGPIPE in `main()`, so a failed send
   just means "reconnect".

7. **Short jobs showed 0 MB / 0 s.** Telemetry was only read when sending a heartbeat (every 2 s),
   so a job that ended in between was never measured. **Fix:** sample every tick, and take the
   final numbers from `wait4()`'s `rusage`.

8. **CPU load was too high.** `getloadavg()` is for the whole machine, but we divided by the
   advertised `-cores`. A worker started with `-cores 2` on an 8-core laptop could report 100 %
   when the machine was at 50 %. **Fix:** divide by the real core count.

9. **Every exec failure looked like "command not found".** We always exited with 127, so a file
   that existed but could not be executed (permissions, `noexec` /tmp) was reported wrongly.
   **Fix:** 127 only for `ENOENT`, 126 otherwise, with its own diagnosis.

10. **Ctrl+C did nothing while reconnecting.** The SIGINT handler only sets a flag, and nothing
    checked that flag in the reconnect loop. Our first fix checked it only after a successful
    connect, which is exactly the case where it is not needed. **Fix:** check the flag at the top
    of the reconnect loop, before trying to connect.

11. **`leak` was never killed for memory.** With `RLIMIT_AS` at exactly `-ram`, Linux only makes
    `malloc()` fail; the TAs' `leak` program ignores that and keeps looping, so it ended as a
    timeout instead of "memory limit exceeded". Address space also counts libraries, so the job
    only got about 90 MB of a 100 MB limit. **Fix:** the worker enforces `-ram` on resident
    memory itself (like the spec's macOS rule) and keeps `RLIMIT_AS` at 2 x `-ram` as a backstop.

12. **Checkpoints could be missed.** Comparing only the modification time (whole seconds) misses
    two checkpoints written in the same second. **Fix:** compare inode + mtime + size; since the
    job uses `rename()`, each new checkpoint is a new inode.

13. **The final checkpoint on migrate was lost.** The job wrote it in its SIGTERM handler and
    exited, but the worker reported the job finished before looking at the file again.
    **Fix:** `finish_job()` checks for a new checkpoint and sends it before `JOB_DONE`.

14. **Restored checkpoints were sent back.** After a migration, the checkpoint the scheduler sent
    us looked "new" to the watcher. **Fix:** record it before forking the job, and continue the
    numbering from its sequence number.

15. **Copying a string onto itself.** After a transfer we did
    `snprintf(a.path, ..., base)` where `base` points inside `a.path`, which is undefined
    behaviour in C. **Fix:** `memmove()`.

16. **A test that tested nothing.** Our divide-by-zero test (`1 / z` with only `z` volatile)
    exited normally: GCC knows `1 / x` can only be -1, 0 or 1 and replaced the division with a
    comparison. **Fix:** make both operands `volatile`, so the division really happens.

---

## 8. Testing

- **Fake schedulers** (before the real scheduler supported everything): `fake_sched2.c` (one job,
  file transfer, cancel), `fake_migrate.py` (checkpoints, migrate, preempt, a job that ignores
  SIGTERM), `fake_cache.py` (store, cache hit, LRU with a 2 MB limit, cache miss, restart).
- **`tests/m2/`** (`sh tests/m2/build.sh`): `escape` (privilege drop), `memhog`, `leak`,
  `forkbomb`, `spin`, `segv`, `fpe`, `sleeper`.
- **Full system** with the TAs' `sample_test` programs and `TEST.md`. Results for the worker
  parts:

| Test | Result |
| --- | --- |
| `escape` | writes to home, `/etc`, `/root` blocked; only its own folder works |
| `spin`, `nap` with `-time 3` | "Wall-clock timeout exceeded (3s limit)" after 3 s |
| `segv` / `fpe` | SIGSEGV / SIGFPE, explained in plain words |
| `exit3` | "Exited with code 3" |
| `leak` with `-ram 100` | "Memory limit exceeded (100MB limit)" after about 10 s; `status` shows RAM climbing |
| `forkbomb` | stopped after 63 children, worker keeps running |
| cancel `nap` | CANCELLED, no process left behind |
| `drain` / Ctrl+C | DRAINING, then a clean exit when the job is done |
| `counter` + `migrate` | resumes on the other worker from the saved step |
| cache | sent once, then "already cached"; LRU evicts the least recently used program |

AI - usage links :
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6b0ebd95-cfc8-83ec-8d2c-a77833e475d4?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6b0d873f-8cb4-83ec-95de-7c20d30a1a11?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6b0ec648-e058-83ee-9e79-3cff61e03351?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6ae5f195-b108-83e8-8f90-28d2c3029722?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6b0f2997-6bc0-83e8-898b-640d9e1e58c1?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz
https://chatgpt.com/g/g-p-6b017f9cecbc8191bec3f84dcc451683-osn/shared/c/6b02c9ee-c5e0-83ee-8bd9-a92b4f1f2ba9?owner_user_id=user-orQojpPelvMAcmbRmC6v3vDz