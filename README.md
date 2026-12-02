]633;E;cat /tmp/mine_new.md;59151241-b64d-4e12-aaad-f0ae08817dd5]633;C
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