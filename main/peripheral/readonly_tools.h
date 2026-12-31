#pragma once
#include "discovery_client.h"

namespace peripheral {
enum class Query { Info, Capabilities, Status };
struct LinkStats {
    uint32_t min_heap, largest_block, stack_free, rx_peak, max_tx_ms;
};
// Call with exclusive access to the client's immutable view. No I/O is performed.
std::string Describe(const Discovery& client, Query query, uint64_t now,
                     const std::string& cursor = {}, const LinkStats* stats = nullptr);
std::string RejectCall(const std::string& method, const std::string& json, bool sequence);
}  // namespace peripheral
