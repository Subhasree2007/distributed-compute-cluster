/* Allocates and touches 10 MB at a time until malloc fails. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    for (int mb = 10; mb <= 4000; mb += 10) {
        char *p = malloc(10 * 1024 * 1024);
        if (!p) { printf("malloc failed after %d MB\n", mb - 10); return 1; }
        memset(p, 1, 10 * 1024 * 1024);
        printf("allocated %d MB\n", mb);
        fflush(stdout);
    }
    return 0;
}
