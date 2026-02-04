#include "exchange/exchange_plugin.h"
#include "exchange/exchange_session.h"
#include "protocol/protocol_parser.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <cstring>
#include <chrono>

namespace mdh {

// NYSE-style ITCH protocol message types
namespace nyse {

enum class MsgType : uint8_t {
    SYSTEM_EVENT = 'S',
    ADD_ORDER = 'A',
    ADD_ORDER_MPID = 'F',
    ORDER_EXECUTED = 'E',
    ORDER_EXECUTED_PRICE = 'C',
    ORDER_CANCEL = 'X',
    ORDER_DELETE = 'D',
    ORDER_REPLACE = 'U',
    TRADE = 'P',
    CROSS_TRADE = 'Q',
    BROKEN_TRADE = 'B',
    NOII = 'I',
    STOCK_DIRECTORY = 'R',
    TRADING_STATUS = 'H',
    REG_SHO = 'Y',
    MARKET_PARTICIPANT = 'L',
    MWCB_DECLINE = 'V',
    MWCB_STATUS = 'W',
    IPO_QUOTE = 'K',
    LOGIN_ACCEPT = '+',
    LOGIN_REJECT = '-',
    HEARTBEAT = 'H',
};

#pragma pack(push, 1)

struct MessageHeader {
    uint16_t length;
    MsgType type;
    uint64_t timestamp;
};

struct AddOrderMessage {
    MessageHeader header;
    uint64_t orderRef;
    char side;
    uint32_t shares;
    char stock[8];
    uint32_t price;  // 4 decimal places
};

struct OrderExecutedMessage {
    MessageHeader header;
    uint64_t orderRef;
    uint32_t shares;
    uint64_t matchNumber;
};

struct OrderDeleteMessage {
    MessageHeader header;
    uint64_t orderRef;
};

struct TradeMessage {
    MessageHeader header;
    uint64_t orderRef;
    char side;
    uint32_t shares;
    char stock[8];
    uint32_t price;
    uint64_t matchNumber;
};

struct LoginRequest {
    char type{'L'};
    char username[6];
    char password[10];
    char session[10];
    char seqNum[20];
};

struct LoginAccept {
    char type;
    char session[10];
    char seqNum[20];
};

#pragma pack(pop)

}  // namespace nyse

// NYSE Session implementation
class NYSESession : public IExchangeSession {
    int socket_{-1};
    SessionConfig config_;
    SessionCallbacks callbacks_;
    std::atomic<SessionState> state_{SessionState::DISCONNECTED};
    std::string name_{"NYSE"};
    
    SeqNum lastSeqNum_{0};
    std::chrono::steady_clock::time_point lastHeartbeat_;
    
    alignas(64) char recvBuffer_[65536];
    size_t recvBufferLen_{0};

public:
    ~NYSESession() override {
        disconnect();
    }

    bool connect() override {
        setState(SessionState::CONNECTING);
        
        socket_ = socket(AF_INET, SOCK_STREAM, 0);
        if (socket_ < 0) {
            setError(ErrorCode::CONNECTION_FAILED, "Socket creation failed");
            return false;
        }
        
        // Set non-blocking
        int flags = fcntl(socket_, F_GETFL, 0);
        fcntl(socket_, F_SETFL, flags | O_NONBLOCK);
        
        // Connect
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(config_.port);
        inet_pton(AF_INET, config_.host.c_str(), &addr.sin_addr);
        
        int ret = ::connect(socket_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
        if (ret < 0 && errno != EINPROGRESS) {
            close(socket_);
            socket_ = -1;
            setError(ErrorCode::CONNECTION_FAILED, strerror(errno));
            return false;
        }
        
        // Wait for connection with timeout
        struct pollfd pfd{socket_, POLLOUT, 0};
        ret = ::poll(&pfd, 1, config_.connectTimeoutMs);
        
        if (ret <= 0 || !(pfd.revents & POLLOUT)) {
            close(socket_);
            socket_ = -1;
            setError(ErrorCode::TIMEOUT, "Connection timeout");
            return false;
        }
        
        // Check connection result
        int error = 0;
        socklen_t len = sizeof(error);
        getsockopt(socket_, SOL_SOCKET, SO_ERROR, &error, &len);
        if (error) {
            close(socket_);
            socket_ = -1;
            setError(ErrorCode::CONNECTION_FAILED, strerror(error));
            return false;
        }
        
        // Configure socket
        int opt = 1;
        setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
        
        int bufSize = 16 * 1024 * 1024;
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));
        
        setState(SessionState::CONNECTED);
        return true;
    }

    void disconnect() override {
        if (socket_ >= 0) {
            close(socket_);
            socket_ = -1;
        }
        setState(SessionState::DISCONNECTED);
    }

    bool login() override {
        if (state_.load() != SessionState::CONNECTED) return false;
        
        setState(SessionState::LOGGING_IN);
        
        // Send login request
        nyse::LoginRequest req;
        std::memset(&req, ' ', sizeof(req));
        req.type = 'L';
        std::memcpy(req.username, config_.username.c_str(), 
                   std::min(config_.username.size(), sizeof(req.username)));
        std::memcpy(req.password, config_.password.c_str(),
                   std::min(config_.password.size(), sizeof(req.password)));
        
        if (send(socket_, &req, sizeof(req), MSG_NOSIGNAL) != sizeof(req)) {
            setError(ErrorCode::LOGIN_FAILED, "Failed to send login request");
            return false;
        }
        
        // Wait for response
        struct pollfd pfd{socket_, POLLIN, 0};
        int ret = ::poll(&pfd, 1, config_.loginTimeoutMs);
        
        if (ret <= 0) {
            setError(ErrorCode::TIMEOUT, "Login timeout");
            return false;
        }
        
        char response[64];
        ssize_t n = recv(socket_, response, sizeof(response), 0);
        
        if (n < 1) {
            setError(ErrorCode::LOGIN_FAILED, "No login response");
            return false;
        }
        
        if (response[0] == '+') {
            setState(SessionState::LOGGED_IN);
            lastHeartbeat_ = std::chrono::steady_clock::now();
            return true;
        } else {
            setError(ErrorCode::LOGIN_FAILED, "Login rejected");
            return false;
        }
    }

    void logout() override {
        if (state_.load() == SessionState::LOGGED_IN) {
            setState(SessionState::LOGGING_OUT);
            // Send logout message if protocol supports it
            setState(SessionState::CONNECTED);
        }
    }

    SessionState getState() const override { 
        return state_.load(std::memory_order_acquire); 
    }
    
    ExchangeId getExchangeId() const override { return ExchangeId::NYSE; }
    const std::string& getName() const override { return name_; }
    
    void configure(const SessionConfig& config) override { config_ = config; }
    void setCallbacks(const SessionCallbacks& callbacks) override { callbacks_ = callbacks; }

    void poll() override {
        if (state_.load() != SessionState::LOGGED_IN) return;
        
        struct pollfd pfd{socket_, POLLIN, 0};
        if (::poll(&pfd, 1, 0) <= 0) return;
        
        ssize_t n = recv(socket_, recvBuffer_ + recvBufferLen_,
                        sizeof(recvBuffer_) - recvBufferLen_, 0);
        
        if (n <= 0) {
            if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                disconnect();
            }
            return;
        }
        
        recvBufferLen_ += n;
        
        // Deliver complete messages
        size_t offset = 0;
        while (offset + sizeof(nyse::MessageHeader) <= recvBufferLen_) {
            auto* hdr = reinterpret_cast<nyse::MessageHeader*>(recvBuffer_ + offset);
            size_t msgLen = hdr->length + sizeof(uint16_t);  // length field + payload
            
            if (offset + msgLen > recvBufferLen_) break;  // Incomplete message
            
            if (callbacks_.onMessage) {
                callbacks_.onMessage(recvBuffer_ + offset, msgLen);
            }
            
            offset += msgLen;
        }
        
        // Shift remaining data
        if (offset > 0 && offset < recvBufferLen_) {
            std::memmove(recvBuffer_, recvBuffer_ + offset, recvBufferLen_ - offset);
        }
        recvBufferLen_ -= offset;
    }

    void sendHeartbeat() override {
        if (state_.load() != SessionState::LOGGED_IN) return;
        
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - lastHeartbeat_).count();
        
        if (elapsed >= config_.heartbeatIntervalMs) {
            char hb = 'H';
            send(socket_, &hb, 1, MSG_NOSIGNAL);
            lastHeartbeat_ = now;
        }
    }

    bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) override {
        // NYSE uses separate recovery channel - implement as needed
        if (callbacks_.onSequenceGap) {
            callbacks_.onSequenceGap(fromSeq);
        }
        return true;
    }

    SeqNum getLastSeqNum() const override { return lastSeqNum_; }

private:
    void setState(SessionState state) {
        state_.store(state, std::memory_order_release);
        if (callbacks_.onStateChange) {
            callbacks_.onStateChange(state);
        }
    }

    void setError(ErrorCode code, const std::string& msg) {
        setState(SessionState::ERROR);
        if (callbacks_.onError) {
            callbacks_.onError(code, msg);
        }
    }
};

// NYSE Protocol Parser
class NYSEParser : public ProtocolParserBase {
public:
    size_t parse(const char* data, size_t length,
                 std::function<void(const NormalizedMessage&)> onMessage) override {
        size_t offset = 0;
        
        while (offset + sizeof(nyse::MessageHeader) <= length) {
            auto* hdr = reinterpret_cast<const nyse::MessageHeader*>(data + offset);
            size_t msgLen = hdr->length + sizeof(uint16_t);
            
            if (offset + msgLen > length) break;
            
            parseMessage(hdr, onMessage);
            offset += msgLen;
            stats_.bytesProcessed += msgLen;
        }
        
        return offset;
    }

    void reset() override {
        ProtocolParserBase::reset();
    }

    const char* getProtocolName() const override { return "NYSE-ITCH"; }
    uint32_t getProtocolVersion() const override { return 5; }

private:
    void parseMessage(const nyse::MessageHeader* hdr,
                     std::function<void(const NormalizedMessage&)>& onMessage) {
        NormalizedMessageBuilder builder;
        builder.setExchangeId(ExchangeId::NYSE)
               .setSendingTime(hdr->timestamp);
        
        switch (hdr->type) {
            case nyse::MsgType::ADD_ORDER:
            case nyse::MsgType::ADD_ORDER_MPID:
                parseAddOrder(reinterpret_cast<const nyse::AddOrderMessage*>(hdr), 
                             builder, onMessage);
                break;
                
            case nyse::MsgType::ORDER_EXECUTED:
            case nyse::MsgType::ORDER_EXECUTED_PRICE:
                parseOrderExecuted(reinterpret_cast<const nyse::OrderExecutedMessage*>(hdr),
                                  builder, onMessage);
                break;
                
            case nyse::MsgType::ORDER_DELETE:
                parseOrderDelete(reinterpret_cast<const nyse::OrderDeleteMessage*>(hdr),
                                builder, onMessage);
                break;
                
            case nyse::MsgType::TRADE:
                parseTrade(reinterpret_cast<const nyse::TradeMessage*>(hdr),
                          builder, onMessage);
                break;
                
            default:
                stats_.unknownMessages++;
                return;
        }
        
        stats_.messagesProcessed++;
    }

    void parseAddOrder(const nyse::AddOrderMessage* msg,
                      NormalizedMessageBuilder& builder,
                      std::function<void(const NormalizedMessage&)>& onMessage) {
        auto& order = builder.buildOrderAdd();
        
        std::memcpy(order.symbol.data, msg->stock, 8);
        order.orderId = msg->orderRef;
        order.price = Price::fromFixedInteger(msg->price, 4);  // NYSE uses 4 decimals
        order.quantity = Quantity(msg->shares);
        order.side = (msg->side == 'B') ? Side::BUY : Side::SELL;
        order.orderTime = msg->header.timestamp;
        
        onMessage(builder.getMessage());
    }

    void parseOrderExecuted(const nyse::OrderExecutedMessage* msg,
                           NormalizedMessageBuilder& builder,
                           std::function<void(const NormalizedMessage&)>& onMessage) {
        auto& exec = builder.buildOrderExecute();
        
        exec.orderId = msg->orderRef;
        exec.tradeId = msg->matchNumber;
        exec.executedQty = Quantity(msg->shares);
        
        onMessage(builder.getMessage());
    }

    void parseOrderDelete(const nyse::OrderDeleteMessage* msg,
                         NormalizedMessageBuilder& builder,
                         std::function<void(const NormalizedMessage&)>& onMessage) {
        auto& del = builder.buildOrderDelete();
        
        del.orderId = msg->orderRef;
        del.deleteTime = msg->header.timestamp;
        
        onMessage(builder.getMessage());
    }

    void parseTrade(const nyse::TradeMessage* msg,
                   NormalizedMessageBuilder& builder,
                   std::function<void(const NormalizedMessage&)>& onMessage) {
        auto& trade = builder.buildTrade();
        
        std::memcpy(trade.symbol.data, msg->stock, 8);
        trade.tradeId = msg->matchNumber;
        trade.price = Price::fromFixedInteger(msg->price, 4);  // NYSE uses 4 decimals
        trade.quantity = Quantity(msg->shares);
        trade.side = (msg->side == 'B') ? Side::BUY : Side::SELL;
        trade.matchTime = msg->header.timestamp;
        
        onMessage(builder.getMessage());
    }
};

// NYSE Plugin
class NYSEPlugin : public IExchangePlugin {
    ExchangePluginInfo info_{
        .name = "NYSE",
        .version = "1.0.0",
        .exchangeId = ExchangeId::NYSE,
        .description = "NYSE ITCH 5.0 Protocol"
    };

public:
    const ExchangePluginInfo& getInfo() const override { return info_; }
    
    std::unique_ptr<IExchangeSession> createSession() override {
        return std::make_unique<NYSESession>();
    }
    
    std::unique_ptr<IProtocolParser> createParser() override {
        return std::make_unique<NYSEParser>();
    }
    
    void loadConfig(const std::string& /*configPath*/) override {
        // Load exchange-specific configuration
    }
};

// Register plugin
REGISTER_EXCHANGE_PLUGIN(NYSEPlugin)

}  // namespace mdh
