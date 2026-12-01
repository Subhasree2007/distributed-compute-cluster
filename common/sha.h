#ifndef OSN_SHA_H
#define OSN_SHA_H
/* SHA-256 (FIPS 180-4) for identifying executables by content (Section 13). Owner: M3 */
#include <stddef.h>
#include <stdint.h>

#define SHA256_HEX_LEN 65      /* 64 hex digits + NUL (same as HASH_LEN in protocol.h) */

/* Hash a buffer into a raw 32-byte digest. */
void sha256_buf(const void *data, size_t len, uint8_t out[32]);

/* Hash a file. Writes 64 lowercase hex digits and a NUL into out, which must
 * hold at least SHA256_HEX_LEN bytes. Returns 0, or -1 if the file cannot be
 * opened or read (out is left empty). */
int hash_file_hex(const char *path, char *out);
#endif
