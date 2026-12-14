#pragma once
#include "Common.h"
// A sink must consume the entire buffer before returning LP_OK.
typedef byte (*linked_sink)(const byte *, uint32_t, void *);
LP_API void linked_SetSink(linked_sink writer, void *context);
LP_API byte linked_PourData(byte *buf, int len);
LP_API byte linked_PourByte(byte buf);
