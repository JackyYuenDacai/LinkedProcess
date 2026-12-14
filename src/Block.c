#include "Block.h"
#include <string.h>
byte linked_Header(byte *out, uint32_t len) {
    if (!out || !len || len > LP_MAX_FRAME)
        return LP_INVALID;
    memcpy(out, "LPN1", 4);
    for (int i = 0; i < 4; ++i)
        out[7 - i] = (byte)(len >> (8 * i));
    return LP_OK;
}
byte linked_Length(const byte *in, uint32_t *len) {
    if (!in || !len || memcmp(in, "LPN1", 4))
        return LP_INVALID;
    uint32_t n = 0;
    for (int i = 4; i < 8; ++i)
        n = (n << 8) | in[i];
    if (!n || n > LP_MAX_FRAME)
        return LP_INVALID;
    *len = n;
    return LP_OK;
}
