/*
 *  What libtiff calls to write Zstandard, which nothing here does, and which
 *  zstddeclib.c does not have. Without these, the module asks the solver.
 */
#include <stddef.h>

typedef struct { void *dst; size_t size, pos; } Out;
typedef struct { const void *src; size_t size, pos; } In;

#define FAILED ((size_t)-1)

void *ZSTD_createCStream(void) { return NULL; }
size_t ZSTD_freeCStream(void *s) { (void)s; return 0; }
size_t ZSTD_initCStream(void *s, int level) { (void)s; (void)level; return FAILED; }
size_t ZSTD_compressStream(void *s, Out *o, In *i) { (void)s; (void)o; (void)i; return FAILED; }
size_t ZSTD_endStream(void *s, Out *o) { (void)s; (void)o; return FAILED; }
int ZSTD_maxCLevel(void) { return 22; }
