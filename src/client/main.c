/* Client entry point (owner: M3) */
#include <signal.h>
#include <stdio.h>
#include "log.h"
#include "protocol.h"

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    signal(SIGPIPE, SIG_IGN);
    printf("[Client] Started (stub)\n");
    return 0;
}
