/* Writes through a NULL pointer: SIGSEGV. */
int main(void) { *(volatile int *)0 = 1; return 0; }
