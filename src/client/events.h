#ifndef CLIENT_EVENTS_H
#define CLIENT_EVENTS_H
/* Terminal output for things the scheduler pushes at us (Section 3 Events). Owner: M3 */
#include <stdint.h>

void ui_prompt(void);

void ui_line_entered(void);

void ui_async_begin(void);

void events_handle(const void *buf, uint32_t len);
#endif