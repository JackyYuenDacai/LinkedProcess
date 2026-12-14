#pragma once
#include "Common.h"
LP_API byte linked_Header(byte out[LP_HEADER], uint32_t len);
LP_API byte linked_Length(const byte in[LP_HEADER], uint32_t *len);
