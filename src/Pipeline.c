#include "Pipeline.h"
#include "Block.h"
#ifdef _MSC_VER
#define LOCAL __declspec(thread)
#else
#define LOCAL _Thread_local
#endif
static LOCAL linked_sink sink;
static LOCAL void *context;
void linked_SetSink(linked_sink writer, void *ctx) {
    sink = writer;
    context = ctx;
}
byte linked_PourData(byte *buf, int len) {
    byte header[LP_HEADER];
    if (!buf || len <= 0 || linked_Header(header, (uint32_t)len) != LP_OK)
        return LP_INVALID;
    if (!sink || sink(header, LP_HEADER, context) != LP_OK)
        return LP_IO;
    return sink(buf, (uint32_t)len, context);
}
byte linked_PourByte(byte buf) {
    return linked_PourData(&buf, 1);
}
