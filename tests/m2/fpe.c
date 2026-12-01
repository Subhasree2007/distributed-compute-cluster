/* Divides by zero: SIGFPE. Both operands volatile, or the compiler
 * replaces 1/z with a comparison and never divides. */
int main(void) { volatile int a = 1, z = 0; return a / z; }
