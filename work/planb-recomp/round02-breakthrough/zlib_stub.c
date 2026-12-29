/* Minimal zlib build support: zutil.c's zlibCompileFlags references gzflags()
 * from the optional gz* layer.  The NPA reader only needs inflate/uncompress,
 * so the gz layer is not linked. */
#include "zlib.h"
uLong ZEXPORT gzflags(void) { return 0; }
