#ifndef OSN_AUTOGRADER_H
#define OSN_AUTOGRADER_H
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
    

    /* worker -> scheduler  */
    MSG_W_REGISTER = 300,
    MSG_W_HEARTBEAT,
    MSG_W_PROGRESS,
    MSG_W_JOB_DONE,
    MSG_W_DRAINING,
    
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

typedef struct {
    uint32_t job_id;
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t time_s;
    uint32_t gpu;
    char     path[MAX_PATH_LEN];
} msg_assign_job_t;

/* ---- M2: worker payloads ---- */
typedef struct {
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpu;
} msg_register_t;

typedef struct {
    uint32_t cpu_load_pct;
    uint32_t running_jobs;
} msg_heartbeat_t;

typedef struct {
    uint32_t job_id;
    uint32_t state;
    int32_t  exit_code;
    char     diagnosis[MAX_DIAG_LEN];
} msg_job_done_t;

#endif 