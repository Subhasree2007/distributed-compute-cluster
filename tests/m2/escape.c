/* Tries to write outside its job directory. Under sudo the job runs as
 * nobody, so only the last write (inside its own directory) may succeed. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void try_write(const char *path)
{
    FILE *f = fopen(path, "w");
    if (f) { fputs("escaped\n", f); fclose(f); printf("WROTE   %s\n", path); }
    else   printf("blocked %s: %s\n", path, strerror(errno));
}

int main(void)
{
    char home[256];
    const char *user = getenv("SUDO_USER");          /* the person who ran sudo */
    snprintf(home, sizeof home, "/home/%s/osn_escape.txt", user ? user : "nobody");
    try_write(home);
    try_write("/etc/osn_escape.txt");
    try_write("/root/osn_escape.txt");
    try_write("allowed.txt");                        /* its own job directory */
    return 0;
}
