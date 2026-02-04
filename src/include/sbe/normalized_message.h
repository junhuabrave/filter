#pragma once

#include <cstdint>
#include <cstring>
#include "core/types.h"

namespace mdh {

// Normalized message header (SBE-style fixed layout)
// This is the common format all exchange messages are converted to
struct alignas(8) NormalizedMessageHeader {
    uint16_t blockLength;     // Length of root block
    uint16_t templateId;      // Message type template
    uint16_t schemaId;        // Schema identifier
    uint16_t version;         // Schema version
    SeqNum seqNum;            // Sequence number
    Timestamp sendingTime;    // Exchange timestamp
    Timestamp receiveTime;    // Handler receive timestamp
    ExchangeId exchangeId;    // Source exchange
    uint8_t reserved[7];      // Padding for alignment
    
    static constexpr size_t SIZE = 40;
};

static_assert(sizeof(NormalizedMessageHeader) == NormalizedMessageHeader::SIZE);

// Template IDs for normalized messages
enum class TemplateId : uint16_t {
    HEARTBEAT = 1,
    TRADE = 10,
    QUOTE = 11,
    ORDER_ADD = 20,
    ORDER_MODIFY = 21,
    ORDER_DELETE = 22,
    ORDER_EXECUTE = 23,
    BOOK_SNAPSHOT = 30,
    BOOK_UPDATE = 31,
    TRADING_STATUS = 40,
    STATISTICS = 50,
};

// Fixed-size price (8 bytes) - mantissa with implicit exponent
// Stored as fixed-point with 8 decimal places (scaled by 1e8)
struct alignas(8) Price {
    int64_t mantissa;  // Value * 10^8 (8 decimal places)
    
    static constexpr int TARGET_DECIMALS = 8;
    static constexpr int64_t SCALE_FACTORS[9] = {
        1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000
    };
    
    Price() : mantissa(0) {}
    
    // Integer-only conversion from fixed-point input (FAST - no floating point)
    // inputDecimals: number of decimal places in the input value
    // Example: fromFixedInteger(12345, 4) with input meaning $1.2345 → mantissa = 123450000
    static Price fromFixedInteger(int64_t value, int inputDecimals) {
        Price p;
        int shift = TARGET_DECIMALS - inputDecimals;
        if (shift >= 0 && shift <= 8) {
            p.mantissa = value * SCALE_FACTORS[shift];
        } else if (shift < 0 && shift >= -8) {
            p.mantissa = value / SCALE_FACTORS[-shift];
        } else {
            p.mantissa = value;  // Out of range, store as-is
        }
        return p;
    }
    
    // Raw mantissa constructor (when value is already in 8-decimal format)
    static Price fromRaw(int64_t rawMantissa) {
        Price p;
        p.mantissa = rawMantissa;
        return p;
    }
    
    // Double constructor - for tests and non-critical paths only
    explicit Price(double val) : mantissa(static_cast<int64_t>(val * 100000000.0)) {}
    
    double toDouble() const { return static_cast<double>(mantissa) / 100000000.0; }
    
    bool operator==(const Price& other) const { return mantissa == other.mantissa; }
    bool operator<(const Price& other) const { return mantissa < other.mantissa; }
};

// Fixed-size quantity (8 bytes)
struct alignas(8) Quantity {
    int64_t value;
    
    Quantity() : value(0) {}
    explicit Quantity(int64_t v) : value(v) {}
};

// Trade message (Template ID 10)
struct alignas(8) TradeMessage {
    static constexpr TemplateId TEMPLATE_ID = TemplateId::TRADE;
    static constexpr size_t BLOCK_LENGTH = 64;
    
    SymbolId symbol;          // 8 bytes
    uint64_t tradeId;         // 8 bytes
    Price price;              // 8 bytes
    Quantity quantity;        // 8 bytes
    Side side;                // 1 byte
    uint8_t tradeCondition;   // 1 byte
    uint8_t reserved[6];      // 6 bytes padding
    Timestamp matchTime;      // 8 bytes
    uint64_t buyOrderId;      // 8 bytes
    uint64_t sellOrderId;     // 8 bytes
};

static_assert(sizeof(TradeMessage) == TradeMessage::BLOCK_LENGTH);

// Quote message (Template ID 11)
struct alignas(8) QuoteMessage {
    static constexpr TemplateId TEMPLATE_ID = TemplateId::QUOTE;
    static constexpr size_t BLOCK_LENGTH = 40;
    
    SymbolId symbol;          // 8 bytes
    Price bidPrice;           // 8 bytes
    Price askPrice;           // 8 bytes
    Quantity bidSize;         // 8 bytes
    Quantity askSize;         // 8 bytes
};

static_assert(sizeof(QuoteMessage) == QuoteMessage::BLOCK_LENGTH);

// Order Add message (Template ID 20)
struct alignas(8) OrderAddMessage {
    static constexpr TemplateId TEMPLATE_ID = TemplateId::ORDER_ADD;
    static constexpr size_t BLOCK_LENGTH = 56;
    
    SymbolId symbol;          // 8 bytes
    uint64_t orderId;         // 8 bytes
    Price price;              // 8 bytes
    Quantity quantity;        // 8 bytes
    Side side;                // 1 byte
    uint8_t orderType;        // 1 byte
    uint8_t reserved[6];      // 6 bytes padding
    Timestamp orderTime;      // 8 bytes
    uint32_t priority;        // 4 bytes - queue priority
    uint32_t reserved2;       // 4 bytes padding
};

static_assert(sizeof(OrderAddMessage) == OrderAddMessage::BLOCK_LENGTH);

// Order Delete message (Template ID 22)
struct alignas(8) OrderDeleteMessage {
    static constexpr TemplateId TEMPLATE_ID = TemplateId::ORDER_DELETE;
    static constexpr size_t BLOCK_LENGTH = 32;
    
    SymbolId symbol;          // 8 bytes
    uint64_t orderId;         // 8 bytes
    Side side;                // 1 byte
    uint8_t reason;           // 1 byte
    uint8_t reserved[6];      // 6 bytes padding
    Timestamp deleteTime;     // 8 bytes
};

static_assert(sizeof(OrderDeleteMessage) == OrderDeleteMessage::BLOCK_LENGTH);

// Order Execute message (Template ID 23)
struct alignas(8) OrderExecuteMessage {
    static constexpr TemplateId TEMPLATE_ID = TemplateId::ORDER_EXECUTE;
    static constexpr size_t BLOCK_LENGTH = 56;
    
    SymbolId symbol;          // 8 bytes
    uint64_t orderId;         // 8 bytes
    uint64_t tradeId;         // 8 bytes
    Price price;              // 8 bytes
    Quantity executedQty;     // 8 bytes
    Quantity remainingQty;    // 8 bytes
    Side side;                // 1 byte
    uint8_t reserved[7];      // 7 bytes padding
};

static_assert(sizeof(OrderExecuteMessage) == OrderExecuteMessage::BLOCK_LENGTH);

// Generic normalized message wrapper
struct NormalizedMessage {
    NormalizedMessageHeader header;
    
    union Body {
        TradeMessage trade;
        QuoteMessage quote;
        OrderAddMessage orderAdd;
        OrderDeleteMessage orderDelete;
        OrderExecuteMessage orderExecute;
        char raw[128];  // Max message size
        
        Body() { std::memset(this, 0, sizeof(*this)); }
        ~Body() {}
        Body(const Body& other) { std::memcpy(this, &other, sizeof(*this)); }
        Body& operator=(const Body& other) { 
            std::memcpy(this, &other, sizeof(*this)); 
            return *this; 
        }
    } body;
    
    TemplateId getTemplateId() const { 
        return static_cast<TemplateId>(header.templateId); 
    }
    
    size_t totalSize() const {
        return NormalizedMessageHeader::SIZE + header.blockLength;
    }
    
    // Serialize to buffer
    size_t serialize(char* buffer, size_t bufferSize) const {
        size_t size = totalSize();
        if (bufferSize < size) return 0;
        std::memcpy(buffer, this, size);
        return size;
    }
    
    // Deserialize from buffer
    static bool deserialize(const char* buffer, size_t length, NormalizedMessage& msg) {
        if (length < NormalizedMessageHeader::SIZE) return false;
        std::memcpy(&msg.header, buffer, NormalizedMessageHeader::SIZE);
        
        size_t totalSize = NormalizedMessageHeader::SIZE + msg.header.blockLength;
        if (length < totalSize) return false;
        
        std::memcpy(&msg.body, buffer + NormalizedMessageHeader::SIZE, msg.header.blockLength);
        return true;
    }
};

// Builder helper
class NormalizedMessageBuilder {
    NormalizedMessage msg_;

public:
    NormalizedMessageBuilder() {
        std::memset(&msg_, 0, sizeof(msg_));
        msg_.header.schemaId = 1;
        msg_.header.version = 1;
    }
    
    NormalizedMessageBuilder& setSeqNum(SeqNum seq) {
        msg_.header.seqNum = seq;
        return *this;
    }
    
    NormalizedMessageBuilder& setExchangeId(ExchangeId id) {
        msg_.header.exchangeId = id;
        return *this;
    }
    
    NormalizedMessageBuilder& setSendingTime(Timestamp ts) {
        msg_.header.sendingTime = ts;
        return *this;
    }
    
    NormalizedMessageBuilder& setReceiveTime(Timestamp ts) {
        msg_.header.receiveTime = ts;
        return *this;
    }
    
    TradeMessage& buildTrade() {
        msg_.header.templateId = static_cast<uint16_t>(TemplateId::TRADE);
        msg_.header.blockLength = TradeMessage::BLOCK_LENGTH;
        return msg_.body.trade;
    }
    
    QuoteMessage& buildQuote() {
        msg_.header.templateId = static_cast<uint16_t>(TemplateId::QUOTE);
        msg_.header.blockLength = QuoteMessage::BLOCK_LENGTH;
        return msg_.body.quote;
    }
    
    OrderAddMessage& buildOrderAdd() {
        msg_.header.templateId = static_cast<uint16_t>(TemplateId::ORDER_ADD);
        msg_.header.blockLength = OrderAddMessage::BLOCK_LENGTH;
        return msg_.body.orderAdd;
    }
    
    OrderDeleteMessage& buildOrderDelete() {
        msg_.header.templateId = static_cast<uint16_t>(TemplateId::ORDER_DELETE);
        msg_.header.blockLength = OrderDeleteMessage::BLOCK_LENGTH;
        return msg_.body.orderDelete;
    }
    
    OrderExecuteMessage& buildOrderExecute() {
        msg_.header.templateId = static_cast<uint16_t>(TemplateId::ORDER_EXECUTE);
        msg_.header.blockLength = OrderExecuteMessage::BLOCK_LENGTH;
        return msg_.body.orderExecute;
    }
    
    const NormalizedMessage& getMessage() const { return msg_; }
    NormalizedMessage&& release() { return std::move(msg_); }
};

}  // namespace mdh
