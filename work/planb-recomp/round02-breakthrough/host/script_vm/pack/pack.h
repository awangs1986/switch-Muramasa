/* The view borrows immutable input; it never stores pointers in the file. */
#ifndef B04_SCRIPT_PACK_H
#define B04_SCRIPT_PACK_H
#include <stdint.h>
#include <stddef.h>

enum ScriptOpcode { SP_READ = 1, SP_JUMP_FALSE, SP_SHOW, SP_WAIT_INPUT, SP_RETURN };
enum ScriptCapability { SP_STATE = 1, SP_TEXT = 2, SP_INPUT = 4 };
enum ScriptError {
    SP_OK, SP_ARGUMENT, SP_HEADER, SP_VERSION, SP_SOURCE, SP_RULES,
    SP_CAPABILITY, SP_LENGTH, SP_OPCODE, SP_OPERAND, SP_POSITION, SP_END
};
enum { SP_HEADER_SIZE = 72, SP_ROW_SIZE = 16, SP_MAX_BYTES = 16 * 1024 * 1024 };

typedef struct {
    uint32_t encoding, rewrite_version, capabilities;
    uint8_t source_id[32]; /* SHA-256 of source bytes, supplied by the asset owner */
} ScriptRequirements;

typedef struct {
    const uint8_t *rows, *strings;
    uint32_t count, string_bytes, original_bytes, converted_bytes, capabilities;
} ScriptView;

typedef struct {
    uint32_t opcode, operand, source_offset, converted_offset;
} ScriptStep;

enum ScriptError script_pack_open(ScriptView *out, const uint8_t *input,
                                  size_t size, const ScriptRequirements *expected);
int script_pack_step(const ScriptView *view, uint32_t index, ScriptStep *out);
#endif
