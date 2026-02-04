#include <iostream>
#include <cstring>
#include <cstdint>
#include <vector>
#include <random>
#include <thread>
#include <chrono>
#include <atomic>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>

namespace nyse_itch {

// NYSE ITCH 5.0 message structures
enum class MsgType : uint8_t {
    SYSTEM_EVENT = 'S',
    ADD_ORDER = 'A',
    ADD_ORDER_MPID = 'F',
    ORDER_EXECUTED = 'E',
    ORDER_CANCEL = 'X',
    ORDER_DELETE = 'D',
    TRADE = 'P',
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
    uint32_t price;  // Fixed-point: 4 decimal places
};

struct OrderExecutedMessage {
    MessageHeader header;
    uint64_t orderRef;
    uint32_t shares;
    uint64_t matchNumber;
};

struct OrderCancelMessage {
    MessageHeader header;
    uint64_t orderRef;
    uint32_t shares;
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

struct SystemEventMessage {
    MessageHeader header;
    char eventCode;
};

struct LoginAccept {
    char type;
    char session[10];
    char seqNum[20];
};

#pragma pack(pop)

} // namespace nyse_itch

// Simple exchange simulator
class ExchangeSimulator {
    int listenSocket_{-1};
    int clientSocket_{-1};
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> orderRef_{1000};
    std::atomic<uint64_t> matchNumber_{100000};
    std::atomic<uint64_t> messagesCount_{0};

    // Symbols and prices for simulation
    const std::vector<std::string> symbols_{"AAPL", "MSFT", "GOOGL", "AMZN", "TSLA"};
    
    std::mt19937 rng_{std::random_device{}()};
    std::uniform_int_distribution<> symbolDist_{0, 4};
    std::uniform_int_distribution<> sideDist_{0, 1};
    std::uniform_int_distribution<> sharesDist_{100, 10000};
    std::uniform_int_distribution<> priceDist_{5000, 50000};  // $50-$500 in fixed-4
    std::uniform_int_distribution<> executeDist_{0, 2};  // 0-2: full/partial/no execute

public:
    bool init(const std::string& host, uint16_t port) {
        listenSocket_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listenSocket_ < 0) {
            std::cerr << "Failed to create socket\n";
            return false;
        }

        // Allow reuse of address
        int opt = 1;
        setsockopt(listenSocket_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

        if (bind(listenSocket_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::cerr << "Failed to bind socket\n";
            close(listenSocket_);
            return false;
        }

        if (listen(listenSocket_, 1) < 0) {
            std::cerr << "Failed to listen\n";
            close(listenSocket_);
            return false;
        }

        std::cout << "Exchange simulator listening on " << host << ":" << port << "\n";
        return true;
    }

    void run() {
        running_.store(true, std::memory_order_release);

        std::cout << "Waiting for client connection...\n";
        
        // Accept connection
        struct sockaddr_in clientAddr;
        socklen_t clientLen = sizeof(clientAddr);
        clientSocket_ = accept(listenSocket_, reinterpret_cast<struct sockaddr*>(&clientAddr), &clientLen);
        
        if (clientSocket_ < 0) {
            std::cerr << "Failed to accept connection\n";
            return;
        }

        std::cout << "Client connected\n";

        // Set non-blocking
        int flags = fcntl(clientSocket_, F_GETFL, 0);
        fcntl(clientSocket_, F_SETFL, flags | O_NONBLOCK);

        // Send login accept
        sendLoginAccept();

        // Send initial market data
        sendSystemEvent('O');  // Market open

        // Simulate order flow
        simulateOrderFlow();

        close(clientSocket_);
        clientSocket_ = -1;
    }

    void stop() {
        running_.store(false, std::memory_order_release);
    }

    uint64_t getMessageCount() const {
        return messagesCount_.load(std::memory_order_relaxed);
    }

    ~ExchangeSimulator() {
        if (listenSocket_ >= 0) close(listenSocket_);
        if (clientSocket_ >= 0) close(clientSocket_);
    }

private:
    uint64_t nowNanos() const {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::high_resolution_clock::now().time_since_epoch()
        ).count();
    }

    bool sendMessage(const void* data, size_t size) {
        if (clientSocket_ < 0) return false;
        
        ssize_t sent = send(clientSocket_, data, size, MSG_NOSIGNAL);
        if (sent != static_cast<ssize_t>(size)) {
            std::cerr << "Failed to send message\n";
            return false;
        }
        messagesCount_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void sendLoginAccept() {
        nyse_itch::LoginAccept msg;
        msg.type = '+';
        std::memset(msg.session, ' ', sizeof(msg.session));
        std::memset(msg.seqNum, ' ', sizeof(msg.seqNum));
        std::memcpy(msg.session, "session01", 9);
        std::memcpy(msg.seqNum, "0000000001", 10);
        
        send(clientSocket_, &msg, sizeof(msg), MSG_NOSIGNAL);
        std::cout << "Sent login accept\n";
    }

    void sendSystemEvent(char eventCode) {
        nyse_itch::SystemEventMessage msg;
        msg.header.length = sizeof(msg) - sizeof(uint16_t);
        msg.header.type = nyse_itch::MsgType::SYSTEM_EVENT;
        msg.header.timestamp = nowNanos();
        msg.eventCode = eventCode;
        
        sendMessage(&msg, sizeof(msg));
    }

    void sendAddOrder() {
        nyse_itch::AddOrderMessage msg;
        msg.header.length = sizeof(msg) - sizeof(uint16_t);
        msg.header.type = nyse_itch::MsgType::ADD_ORDER;
        msg.header.timestamp = nowNanos();
        msg.orderRef = orderRef_.fetch_add(1, std::memory_order_relaxed);
        msg.side = (sideDist_(rng_) == 0) ? 'B' : 'S';
        msg.shares = sharesDist_(rng_);
        
        const auto& symbol = symbols_[symbolDist_(rng_)];
        std::memset(msg.stock, ' ', sizeof(msg.stock));
        std::memcpy(msg.stock, symbol.c_str(), symbol.size());
        
        msg.price = priceDist_(rng_);
        
        sendMessage(&msg, sizeof(msg));
    }

    void sendOrderExecuted(uint64_t orderRef) {
        nyse_itch::OrderExecutedMessage msg;
        msg.header.length = sizeof(msg) - sizeof(uint16_t);
        msg.header.type = nyse_itch::MsgType::ORDER_EXECUTED;
        msg.header.timestamp = nowNanos();
        msg.orderRef = orderRef;
        msg.shares = 100 + (rng_() % 900);  // Executed quantity
        msg.matchNumber = matchNumber_.fetch_add(1, std::memory_order_relaxed);
        
        sendMessage(&msg, sizeof(msg));
    }

    void sendOrderCancel(uint64_t orderRef) {
        nyse_itch::OrderCancelMessage msg;
        msg.header.length = sizeof(msg) - sizeof(uint16_t);
        msg.header.type = nyse_itch::MsgType::ORDER_CANCEL;
        msg.header.timestamp = nowNanos();
        msg.orderRef = orderRef;
        msg.shares = 100 + (rng_() % 900);
        
        sendMessage(&msg, sizeof(msg));
    }

    void sendTrade(uint64_t orderRef) {
        nyse_itch::TradeMessage msg;
        msg.header.length = sizeof(msg) - sizeof(uint16_t);
        msg.header.type = nyse_itch::MsgType::TRADE;
        msg.header.timestamp = nowNanos();
        msg.orderRef = orderRef;
        msg.side = (sideDist_(rng_) == 0) ? 'B' : 'S';
        msg.shares = sharesDist_(rng_);
        
        const auto& symbol = symbols_[symbolDist_(rng_)];
        std::memset(msg.stock, ' ', sizeof(msg.stock));
        std::memcpy(msg.stock, symbol.c_str(), symbol.size());
        
        msg.price = priceDist_(rng_);
        msg.matchNumber = matchNumber_.fetch_add(1, std::memory_order_relaxed);
        
        sendMessage(&msg, sizeof(msg));
    }

    void simulateOrderFlow() {
        std::vector<uint64_t> activeOrders;
        int iterations = 0;
        const int MAX_ITERATIONS = 10000;  // Simulate 10k messages

        while (running_.load(std::memory_order_relaxed) && iterations < MAX_ITERATIONS) {
            // Occasionally add new orders
            if (rng_() % 10 < 7) {  // 70% chance
                sendAddOrder();
                if (activeOrders.size() < 20) {
                    activeOrders.push_back(orderRef_.load() - 1);
                }
            }

            // Execute or cancel existing orders
            if (!activeOrders.empty() && rng_() % 10 < 5) {  // 50% chance
                int idx = rng_() % activeOrders.size();
                uint64_t orderRef = activeOrders[idx];
                
                if (rng_() % 10 < 6) {  // 60% execute
                    sendOrderExecuted(orderRef);
                } else {
                    sendOrderCancel(orderRef);  // 40% cancel
                }
                
                activeOrders.erase(activeOrders.begin() + idx);
            }

            // Occasionally send standalone trades
            if (rng_() % 10 < 3) {  // 30% chance
                sendTrade(orderRef_.load());
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            iterations++;
        }

        std::cout << "Order flow simulation complete. Sent " << messagesCount_.load() << " messages\n";
    }
};

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    uint16_t port = 19999;

    if (argc > 1) host = argv[1];
    if (argc > 2) port = std::stoi(argv[2]);

    ExchangeSimulator sim;
    if (!sim.init(host, port)) {
        return 1;
    }

    std::thread simThread([&sim] { sim.run(); });

    // Run for a limited time
    std::this_thread::sleep_for(std::chrono::seconds(30));
    sim.stop();

    simThread.join();

    std::cout << "Total messages sent: " << sim.getMessageCount() << "\n";
    return 0;
}
