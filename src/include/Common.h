#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
#define LP_API extern "C"
#else
#define LP_API extern
#endif
typedef unsigned char byte;
typedef unsigned int uint;
typedef unsigned long ulong;
enum { LP_OK = 0, LP_INVALID = 1, LP_IO = 2, LP_MAX_FRAME = 5 * 1024 * 1024, LP_HEADER = 8 };
