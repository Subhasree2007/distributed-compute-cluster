/* Grows by 5 MB every half second up to 200 MB: watch "status" climb. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    for (int mb = 5; mb <= 200; mb += 5) {
        char *p = malloc(5 * 1024 * 1024);
        if (!p) { printf("malloc failed at %d MB\n", mb); return 1; }
        memset(p, 1, 5 * 1024 * 1024);
        printf("using %d MB\n", mb);
        fflush(stdout);
        usleep(500000);
    }
    return 0;
}
