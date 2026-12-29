#include <stdio.h>
#include <stdlib.h>
#include "t32_scan_index.h"

static int fail(unsigned step)
{
    fprintf(stderr, "T32_INDEX_TEST fail=%u\n", step);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 3) return fail(1);
    uint8_t pack[262144], plain[4096];
    FILE *f = fopen(argv[1], "rb");
    if (!f) return fail(2);
    size_t bytes = fread(pack, 1, sizeof pack, f);
    fclose(f);
    f = fopen(argv[2], "rb");
    if (!f) return fail(3);
    size_t available = fread(plain, 1, sizeof plain, f);
    fclose(f);

    B04T32Index idx;
    uint32_t off = 0;
    if (available < 256 || !t32_index_read(&idx, pack, bytes)) return fail(4);
    if (!t32_index_find(&idx, plain, available, available, &off) || off != 241)
        return fail(5);
    if (t32_index_find(&idx, plain, off + 7, available, &off)) return fail(6);
    if (t32_index_find(&idx, plain, available, off, &off)) return fail(7);
    plain[80] ^= 1;
    if (t32_index_find(&idx, plain, available, available, &off)) return fail(8);
    plain[80] ^= 1;
    if (t32_index_read(&idx, pack, bytes - 1) || idx.count) return fail(9);
    if (!t32_index_read(&idx, pack, bytes)) return fail(10);
    /* An otherwise valid record cannot conceal an earlier marker. */
    memcpy(pack + 20 + 80, "begin:  ", 8);
    if (t32_index_read(&idx, pack, bytes) || idx.count) return fail(11);
    pack[0] ^= 1;
    if (t32_index_read(&idx, pack, bytes)) return fail(12);
    puts("T32_INDEX_TEST pass cases=8");
    return 0;
}
