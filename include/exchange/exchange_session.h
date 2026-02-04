#pragma once

#include <string>
#include <functional>
#include <memory>
#include <atomic>
#include "core/types.h"

namespace mdh {

// Session state
enum class SessionState : uint8_t {
    DISCONNECTED = 0,
    CONNECTING = 1,
    CONNECTED = 2,
    LOGGING_IN = 3,
    LOGGED_IN = 4,
    LOGGING_OUT = 5,
    ERROR = 6,
};

// Session configuration
struct SessionConfig {
    std::string host;
    uint16_t port;
    std::string username;
    std::string password;
    uint32_t heartbeatIntervalMs{1000};
    uint32_t connectTimeoutMs{5000};
    uint32_t loginTimeoutMs{5000};
    uint32_t reconnectDelayMs{1000};
    uint32_t maxReconnectAttempts{10};
    bool autoReconnect{true};
};

// Session events callback
struct SessionCallbacks {
    std::function<void(SessionState)> onStateChange;
    std::function<void(const char*, size_t)> onMessage;
    std::function<void(ErrorCode, const std::string&)> onError;
    std::function<void(SeqNum)> onSequenceGap;
};

// Abstract exchange session interface
class IExchangeSession {
public:
    virtual ~IExchangeSession() = default;
    
    // Lifecycle
    virtual bool connect() = 0;
    virtual void disconnect() = 0;
    virtual bool login() = 0;
    virtual void logout() = 0;
    
    // State
    virtual SessionState getState() const = 0;
    virtual ExchangeId getExchangeId() const = 0;
    virtual const std::string& getName() const = 0;
    
    // Configuration
    virtual void configure(const SessionConfig& config) = 0;
    virtual void setCallbacks(const SessionCallbacks& callbacks) = 0;
    
    // Processing
    virtual void poll() = 0;  // Non-blocking poll for messages
    virtual void sendHeartbeat() = 0;
    
    // Recovery
    virtual bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) = 0;
    virtual SeqNum getLastSeqNum() const = 0;
};

// Factory function type for creating exchange sessions
using ExchangeSessionFactory = std::function<std::unique_ptr<IExchangeSession>()>;

}  // namespace mdh
