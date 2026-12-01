/* Forks until fork() fails (capped at 1000), to show RLIMIT_NPROC stops it.
 * Children sleep 3 s and exit, so nothing is left behind. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    int n = 0;
    for (; n < 1000; n++) {
        pid_t pid = fork();
        if (pid < 0) { printf("fork failed after %d children: %s\n", n, strerror(errno)); break; }
        if (pid == 0) { sleep(3); _exit(0); }
    }
    while (wait(NULL) > 0) ;
    printf("all %d children finished\n", n);
    return 0;
}
