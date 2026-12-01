/* Async [Event] handling and prompt-safe printing. Owner: M3 */
#include "events.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "protocol.h"

static int prompt_shown;

void ui_prompt(void)
{
    printf("client> ");
    fflush(stdout);
    prompt_shown = 1;
}

void ui_line_entered(void)
{
    if (prompt_shown && !isatty(STDIN_FILENO))
        putchar('\n');
    prompt_shown = 0;
}

void ui_async_begin(void)
{
    if (!prompt_shown)
        return;
    if (isatty(STDOUT_FILENO))
        printf("\r\033[K");          /* back to column 0, erase the prompt line */
    else
        putchar('\n');
    prompt_shown = 0;
}

void events_handle(const void *buf, uint32_t len)
{
    if (len < sizeof(msg_event_t)) {
        ui_async_begin();
        printf("[Client] Ignoring malformed event (%u bytes).\n", len);
        fflush(stdout);
        return;
    }
    msg_event_t e;
    memcpy(&e, buf, sizeof e);
    e.text[sizeof e.text - 1] = '\0';

    ui_async_begin();
    printf("[Event] %s\n", e.text);
    fflush(stdout);
}
