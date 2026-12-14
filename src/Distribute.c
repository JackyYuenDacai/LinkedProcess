#include "Opt.h"
uint32_t linked_Peer(uint64_t job, uint32_t attempt, uint32_t peers) {
    if (attempt >= peers)
        return UINT32_MAX;
    return (uint32_t)((job % peers + attempt) % peers);
}
