/* Independent Win64 contract reader used by check_pack.py. */
#include "pack.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    ScriptRequirements expected = {936, 1, 0, {0}};
    expected.capabilities = (uint32_t)strtoul(argv[3], NULL, 0);
    FILE *file = fopen(argv[2], "rb");
    if (!file || fread(expected.source_id, 1, 32, file) != 32) return 2;
    fclose(file);
    file = fopen(argv[1], "rb");
    if (!file) return 2;
    uint8_t *data = malloc(SP_MAX_BYTES + 1u);
    if (!data) return 2;
    size_t len = fread(data, 1, SP_MAX_BYTES + 1u, file);
    int err = ferror(file);
    fclose(file);
    if (err) { free(data); return 2; }

    ScriptView view;
    enum ScriptError reason = script_pack_open(&view, data, len, &expected);
    if (reason != SP_OK) {
        free(data);
        if (view.rows || view.count || view.strings || view.string_bytes) return 3;
        printf("reject %u\n", (unsigned)reason);
        return 1;
    }
    printf("ok %u %u %u %u\n", view.count, view.capabilities,
           view.original_bytes, view.converted_bytes);
    for (uint32_t i = 0; i < view.count; ++i) {
        ScriptStep step;
        if (!script_pack_step(&view, i, &step)) return 3;
        printf("%u %u %u %u\n", step.opcode, step.operand,
               step.source_offset, step.converted_offset);
    }
    for (uint32_t i = 0; i < view.string_bytes; ++i)
        printf("%02x", (unsigned)view.strings[i]);
    putchar('\n');
    free(data);
    return 0;
}
