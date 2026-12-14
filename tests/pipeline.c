#include "Pipeline.h"
#include "Block.h"
#include "Opt.h"
#include "Street.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "failed at %d\n", __LINE__);                                           \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
static byte wire[64];
static unsigned used;
static byte send_data(const byte *p, uint32_t n, void *ctx) {
    (void)ctx;
    if (n > sizeof wire - used)
        return LP_IO;
    memcpy(wire + used, p, n);
    used += n;
    return LP_OK;
}
static int fragment(byte *p, uint32_t n, void *ctx) {
    unsigned *offset = ctx;
    if (*offset >= used || !n)
        return 0;
    *p = wire[(*offset)++];
    return 1;
}
int main(void) {
    byte hdr[8], value;
    unsigned pos = 0;
    uint32_t size = 0;
    CHECK(linked_PourByte(42) == LP_IO);
    linked_SetSink(send_data, NULL);
    CHECK(linked_PourByte(42) == LP_OK);
    CHECK(linked_ReadExact(fragment, &pos, hdr, 8) == LP_OK);
    CHECK(linked_Length(hdr, &size) == LP_OK && size == 1);
    CHECK(linked_ReadExact(fragment, &pos, &value, size) == LP_OK && value == 42);
    CHECK(linked_ReadExact(fragment, &pos, &value, 1) == LP_IO);
    CHECK(linked_Header(hdr, LP_MAX_FRAME + 1) == LP_INVALID);
    hdr[0] = 0;
    CHECK(linked_Length(hdr, &size) == LP_INVALID);
    CHECK(linked_Peer(5, 0, 3) == 2 && linked_Peer(5, 1, 3) == 0 &&
          linked_Peer(5, 3, 3) == UINT32_MAX);
    return 0;
}
