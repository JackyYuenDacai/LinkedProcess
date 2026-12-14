#pragma once
#include "Common.h"
typedef int (*linked_source)(byte *, uint32_t, void *);
LP_API byte linked_ReadExact(linked_source reader, void *context, byte *dst, uint32_t size);
