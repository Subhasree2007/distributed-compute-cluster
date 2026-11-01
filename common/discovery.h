#ifndef DISCOVERY_H
#define DISCOVERY_H


#define DISCOVERY_REQUEST       "DISCOVER"
#define DISCOVERY_REPLY_PREFIX  "SCHEDULER"
#define DISCOVERY_ATTEMPTS      3      
#define DISCOVERY_WAIT_MS       2000   

/* Find the scheduler over UDP.
 * Returns 0 on success, -1 if no reply is received.
 * ip_out must have space for at least 16 bytes.
 * DISCOVERY_WAIT_MS each (about 6 s worst case).
*/
int discover_scheduler(int discovery_port, char *ip_out, int *port_out);

/* Never prints: the caller logs with its own tag ([WORKER] / [Client]). */
typedef enum {
    DISC_FOUND,     
    DISC_FALLBACK,   
    DISC_NONE,       
} disc_result_t;

/* fb_ip may be NULL (no fallback given). */
disc_result_t resolve_scheduler(int discovery_port,
                                const char *fb_ip, int fb_port,
                                char *ip_out, int *port_out);
#endif