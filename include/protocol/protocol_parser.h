#pragma once

#include <cstddef>
#include <functional>
#include "core/types.h"
#include "sbe/normalized_message.h"

namespace mdh {

// Parser result
enum class ParseResult : uint8_t {
    OK = 0,
    NEED_MORE_DATA = 1,
    INVALID_MESSAGE = 2,
    UNKNOWN_TYPE = 3,
    CHECKSUM_ERROR = 4,
};

// Parser statistics
struct ParserStats {
    uint64_t messagesProcessed{0};
    uint64_t bytesProcessed{0};
    uint64_t parseErrors{0};
    uint64_t unknownMessages{0};
};

// Abstract protocol parser interface
// Implement this for each exchange's native protocol
class IProtocolParser {
public:
    virtual ~IProtocolParser() = default;
    
    // Parse raw bytes from exchange into normalized messages
    // Returns number of bytes consumed, outputs normalized messages via callback
    virtual size_t parse(
        const char* data, 
        size_t length,
        std::function<void(const NormalizedMessage&)> onMessage
    ) = 0;
    
    // Reset parser state (e.g., after reconnect)
    virtual void reset() = 0;
    
    // Get current sequence number
    virtual SeqNum getLastSeqNum() const = 0;
    
    // Check for gaps
    virtual bool hasGap() const = 0;
    virtual std::pair<SeqNum, SeqNum> getGapRange() const = 0;
    
    // Statistics
    virtual const ParserStats& getStats() const = 0;
    
    // Protocol info
    virtual const char* getProtocolName() const = 0;
    virtual uint32_t getProtocolVersion() const = 0;
};

// Base implementation with common functionality
class ProtocolParserBase : public IProtocolParser {
protected:
    SeqNum lastSeqNum_{0};
    SeqNum expectedSeqNum_{1};
    bool hasGap_{false};
    SeqNum gapStart_{0};
    SeqNum gapEnd_{0};
    ParserStats stats_;

public:
    SeqNum getLastSeqNum() const override { return lastSeqNum_; }
    
    bool hasGap() const override { return hasGap_; }
    
    std::pair<SeqNum, SeqNum> getGapRange() const override {
        return {gapStart_, gapEnd_};
    }
    
    const ParserStats& getStats() const override { return stats_; }
    
    void reset() override {
        lastSeqNum_ = 0;
        expectedSeqNum_ = 1;
        hasGap_ = false;
        gapStart_ = gapEnd_ = 0;
    }

protected:
    void checkSequence(SeqNum seqNum) {
        if (seqNum > expectedSeqNum_) {
            hasGap_ = true;
            gapStart_ = expectedSeqNum_;
            gapEnd_ = seqNum - 1;
        } else if (seqNum == expectedSeqNum_) {
            if (hasGap_ && seqNum > gapEnd_) {
                hasGap_ = false;
            }
        }
        
        lastSeqNum_ = seqNum;
        expectedSeqNum_ = seqNum + 1;
    }
};

}  // namespace mdh
