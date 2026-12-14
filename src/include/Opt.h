#pragma once
#include "Common.h"
// Rotate through each peer at most once per job. UINT32_MAX means exhausted.
LP_API uint32_t linked_Peer(uint64_t job, uint32_t attempt, uint32_t peers);
