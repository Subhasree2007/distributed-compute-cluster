#ifndef CLIENT_EVENTS_H
#define CLIENT_EVENTS_H
/* Terminal output for things the scheduler pushes at us (Section 3 Events). Owner: M3 */
#include <stdint.h>

/* Print the "client> " prompt. */
void ui_prompt(void);

/* Call right after the user presses Enter on a line (keeps output tidy). */
void ui_line_entered(void);

/* Call BEFORE printing anything the user did not just ask for (events, late
 * replies). If the prompt is on screen it is erased first, so text never lands
 * in the middle of "client> ". The caller redraws the prompt afterwards. */
void ui_async_begin(void);

/* MSG_S_EVENT: print "[Event] <text>". */
void events_handle(const void *buf, uint32_t len);
#endif
