#include "Street.h"
byte linked_ReadExact(linked_source reader, void *context, byte *dst, uint32_t size) {
    if (!reader || !dst || !size || size > LP_MAX_FRAME)
        return LP_INVALID;
    while (size) {
        int n = reader(dst, size, context);
        if (n <= 0 || (uint32_t)n > size)
            return LP_IO;
        size -= (uint32_t)n;
        dst += n;
    }
    return LP_OK;
}
