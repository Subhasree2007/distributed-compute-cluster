#ifndef PROTOCOL_H
#define PROTOCOL_H
/*
 * Shared protocol definitions.
 */
#include <stdint.h>

/* ===== constants ===== */
#define MAX_USERNAME      32
#define MAX_PATH_LEN      256
#define MAX_DIAG_LEN      128
#define QUEUE_CAP         1024
#define MAX_ATTEMPTS      3
#define HEARTBEAT_SEC     2
#define DEFAULT_PORT_DISC 9999
#define MAX_MSG_LEN       (1u << 20)
#define HASH_LEN        65     /* SHA-256 hex + NUL */
#define MAX_CKPT_LEN    8192
#define MAX_TELEM_JOBS  64

/*  states  */
typedef enum {
    JOB_WAITING,
    JOB_QUEUED,
    JOB_RUNNING,
    JOB_COMPLETED,
    JOB_FAILED,
    JOB_CANCELLED,
    JOB_LOST,
    JOB_FAILED_PERMANENT,
} job_state_t;

typedef enum {
    W_ALIVE,
    W_SUSPECTED,
    W_DEAD,
    W_DRAINING,
} worker_state_t;

typedef enum {
    ALGO_FIFO,
    ALGO_PRIORITY,
} sched_algo_t;

/* frame header, network byte order  */
typedef struct {
    uint32_t type;
    uint32_t length;
} msg_hdr_t;

/* message types */
typedef enum {
    /* client <-> scheduler  */
    MSG_C_LOGIN = 100,
    MSG_C_SUBMIT,
    MSG_C_STATUS,
    MSG_C_LOGS,
    MSG_C_CANCEL,
    MSG_C_NODES,
    MSG_S_SUBMIT_ACK,
    MSG_S_EVENT,
    

    /* scheduler -> worker  */
    MSG_S_REGISTER_ACK = 200,
    MSG_S_ASSIGN_JOB,
    MSG_S_CANCEL_JOB,
    MSG_S_PREEMPT_JOB,      /* NEW: kill for preemption, not a failure */
    MSG_S_MIGRATE_JOB,      /* NEW: SIGTERM, 2 s, SIGKILL */
    MSG_S_BINARY_DATA,      /* NEW: file bytes for a job */
    MSG_S_CHECKPOINT,       /* NEW: saved checkpoint to restore */

    /* worker -> scheduler  */
    MSG_W_REGISTER = 300,
    MSG_W_HEARTBEAT,
    MSG_W_PROGRESS,
    MSG_W_JOB_DONE,
    MSG_W_DRAINING,
    MSG_W_CACHE_REPORT,     /* NEW: hashes I hold */
    MSG_W_CACHE_MISS,       /* NEW: a file you think I have is gone */
    MSG_W_CHECKPOINT,       /* NEW: new checkpoint from a running job */
    
} msg_type_t;

/* ===== payload structs, one block per owner ===== */
/* ---- M3: client payloads ---- */
typedef struct {
    char username[MAX_USERNAME];
} msg_login_t;

typedef struct {
    char     path[MAX_PATH_LEN];
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t time_s;
    uint32_t prio;
    uint32_t gpu;
} msg_submit_t;

typedef struct {
    int32_t job_id;   /* -1 on error */
    int32_t status;   /* 0 ok, else error code (e.g. QUEUE_FULL) */
} msg_submit_ack_t;

/* ---- M1: scheduler payloads ---- */
typedef struct {
    uint32_t worker_id;
} msg_register_ack_t;

/* MSG_S_ASSIGN_JOB. transfer_mode: 0 = PATH command (run by name),
 * 1 = file follows in MSG_S_BINARY_DATA chunks, 2 = already cached (use hash).
 * If has_checkpoint = 1, MSG_S_CHECKPOINT follows before any binary data. */
typedef struct {
    uint32_t job_id;
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t time_s;
    uint32_t gpu;
    uint32_t transfer_mode;
    uint32_t file_size;
    uint32_t has_checkpoint;
    char     path[MAX_PATH_LEN];
    char     hash[HASH_LEN];
} msg_assign_job_t;

/* MSG_S_BINARY_DATA: this struct, then `len` bytes of file data (len <= 64 KB per message) */
typedef struct {
    uint32_t job_id;
    uint32_t len;
} msg_binary_chunk_t;

/* MSG_S_CANCEL_JOB, MSG_S_PREEMPT_JOB, MSG_S_MIGRATE_JOB */
typedef struct {
    uint32_t job_id;
} msg_cancel_job_t;

/* msg_submit_ack_t.status values */
#define SUBMIT_OK          0
#define SUBMIT_QUEUE_FULL  1
#define SUBMIT_INVALID     2
#define SUBMIT_INTERNAL    3

#define MAX_EVENT_LEN 256
/* MSG_S_EVENT: the client prints "[Event] " followed by text */
typedef struct {
    uint32_t job_id;              /* 0 if the event is not about one job */
    char     text[MAX_EVENT_LEN];
} msg_event_t;

/* ---- M2: worker payloads ---- */

/* MSG_W_REGISTER */
typedef struct {
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpu;
} msg_register_t;

/* MSG_W_HEARTBEAT: this struct, then running_jobs x job_telemetry_t */
typedef struct {
    uint32_t cpu_load_pct;
    uint32_t running_jobs;
} msg_heartbeat_t;

typedef struct {
    uint32_t job_id;
    uint32_t cur_ram_mb;
    uint32_t page_faults;
    uint32_t cpu_time_ms;
} job_telemetry_t;

/* MSG_W_PROGRESS: this struct, then `len` bytes of output text */
typedef struct {
    uint32_t job_id;
    uint32_t len;
} msg_progress_t;

/* MSG_W_JOB_DONE */
typedef struct {
    uint32_t job_id;
    uint32_t state;
    int32_t  exit_code;
    uint32_t peak_ram_mb;
    uint32_t cpu_time_ms;
    char     diagnosis[MAX_DIAG_LEN];
} msg_job_done_t;

/* MSG_W_DRAINING: empty payload, no struct needed */

/* ---- Week 4: executable cache ---- */
/* MSG_W_CACHE_REPORT: this struct, then `count` x char[HASH_LEN] */
typedef struct {
    uint32_t count;
} msg_cache_report_t;

/* MSG_W_CACHE_MISS */
typedef struct {
    uint32_t job_id;
    char     hash[HASH_LEN];
} msg_cache_miss_t;

/* ---- Week 5: checkpoints ---- */
/* MSG_W_CHECKPOINT: this struct, then `len` bytes of checkpoint data */
typedef struct {
    uint32_t job_id;
    uint32_t seq;
    uint32_t len;
} msg_checkpoint_t;

#endif 