#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <chrono>

namespace mdh {

// Cache line size for alignment
constexpr size_t CACHE_LINE_SIZE = 64;

// Timestamps
using Timestamp = uint64_t;
using SeqNum = uint64_t;

inline Timestamp nowNanos() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::high_resolution_clock::now().time_since_epoch()
    ).count();
}

// Symbol identifier (fixed size for cache efficiency)
struct alignas(8) SymbolId {
    char data[8];
    
    SymbolId() { std::memset(data, 0, sizeof(data)); }
    explicit SymbolId(const char* s) {
        std::memset(data, 0, sizeof(data));
        std::strncpy(data, s, sizeof(data));
    }
    
    bool operator==(const SymbolId& other) const {
        return std::memcmp(data, other.data, sizeof(data)) == 0;
    }
    
    uint64_t hash() const {
        return *reinterpret_cast<const uint64_t*>(data);
    }
};

// Message types
enum class MsgType : uint8_t {
    HEARTBEAT = 0,
    LOGIN_REQUEST = 1,
    LOGIN_RESPONSE = 2,
    LOGOUT_REQUEST = 3,
    LOGOUT_RESPONSE = 4,
    TRADE = 10,
    QUOTE = 11,
    ORDER_ADD = 12,
    ORDER_MODIFY = 13,
    ORDER_DELETE = 14,
    ORDER_EXECUTE = 15,
    SNAPSHOT_START = 20,
    SNAPSHOT_END = 21,
    RECOVERY_REQUEST = 30,
    RECOVERY_RESPONSE = 31,
};

// Side
enum class Side : uint8_t {
    BUY = 0,
    SELL = 1,
};

// Exchange identifier
enum class ExchangeId : uint8_t {
    UNKNOWN = 0,
    NYSE = 1,
    NASDAQ = 2,
    CME = 3,
    ICE = 4,
    EUREX = 5,
    LSE = 6,
    // Add more as needed
};

// Shard assignment based on symbol hash
inline uint32_t getShardId(const SymbolId& symbol, uint32_t numShards) {
    return symbol.hash() % numShards;
}

// Error codes
enum class ErrorCode : uint16_t {
    OK = 0,
    CONNECTION_FAILED = 1,
    LOGIN_FAILED = 2,
    TIMEOUT = 3,
    PARSE_ERROR = 4,
    SEQUENCE_GAP = 5,
    RECOVERY_FAILED = 6,
    INVALID_MESSAGE = 7,
    INIT_FAILED = 8,
    BUFFER_FULL = 9,
    SOCKET_ERROR = 10,
};

}  // namespace mdh
