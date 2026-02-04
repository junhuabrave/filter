#pragma once

#include <atomic>
#include <thread>
#include <vector>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <fcntl.h>

#ifdef __APPLE__
#include <sys/event.h>
#else
#include <sys/epoll.h>
#endif

#include "core/types.h"
#include "utils/ring_buffer.h"

namespace mdh {

// Recovery request from client
struct alignas(8) RecoveryRequest {
    uint32_t magic{0x52455130};  // "REQ0"
    uint32_t version{1};
    SeqNum startSeqNum;
    SeqNum endSeqNum;
    uint32_t maxMessages;
    uint32_t reserved;
};

// Recovery response header
struct alignas(8) RecoveryResponse {
    uint32_t magic{0x52455330};  // "RES0"
    uint32_t version{1};
    SeqNum startSeqNum;
    SeqNum endSeqNum;
    uint32_t messageCount;
    uint32_t totalBytes;
    ErrorCode status;
    uint8_t reserved[6];
};

struct RecoveryServerConfig {
    uint16_t port{30002};
    std::string bindAddress{"0.0.0.0"};
    size_t maxClients{100};
    size_t sendBufferSize{4 * 1024 * 1024};
    size_t recvBufferSize{64 * 1024};
    uint32_t maxMessagesPerRequest{100000};
};

class RecoveryServer {
    static constexpr size_t MAX_EVENTS = 64;
    static constexpr size_t SEND_BUFFER_SIZE = 1 << 20;  // 1MB per client

    int listenSocket_{-1};
    int eventFd_{-1};  // kqueue on macOS, epoll on Linux
    RecoveryServerConfig config_;
    MessageRingBuffer* messageStore_;
    
    std::atomic<bool> running_{false};
    std::thread serverThread_;
    
    // Client state
    struct ClientState {
        int fd{-1};
        bool hasRequest{false};
        RecoveryRequest request;
        SeqNum currentSeq{0};
        std::vector<char> sendBuffer;
        size_t sendOffset{0};
        size_t sendLength{0};
    };
    std::vector<ClientState> clients_;

    // Stats
    std::atomic<uint64_t> requestsReceived_{0};
    std::atomic<uint64_t> messagesRecovered_{0};
    std::atomic<uint64_t> bytesRecovered_{0};

public:
    explicit RecoveryServer(MessageRingBuffer* store) : messageStore_(store) {}

    ~RecoveryServer() {
        stop();
    }

    bool init(const RecoveryServerConfig& config) {
        config_ = config;
        clients_.resize(config.maxClients);
        for (auto& client : clients_) {
            client.sendBuffer.resize(SEND_BUFFER_SIZE);
        }
        
        // Create listen socket
        listenSocket_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listenSocket_ < 0) return false;
        
        // Set non-blocking
        int flags = fcntl(listenSocket_, F_GETFL, 0);
        fcntl(listenSocket_, F_SETFL, flags | O_NONBLOCK);
        
        int opt = 1;
        setsockopt(listenSocket_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
        setsockopt(listenSocket_, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
        
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(config.port);
        addr.sin_addr.s_addr = INADDR_ANY;
        
        if (bind(listenSocket_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            close(listenSocket_);
            return false;
        }
        
        if (listen(listenSocket_, 128) < 0) {
            close(listenSocket_);
            return false;
        }
        
#ifdef __APPLE__
        // Create kqueue
        eventFd_ = kqueue();
        if (eventFd_ < 0) {
            close(listenSocket_);
            return false;
        }
        
        // Add listen socket
        struct kevent ev;
        EV_SET(&ev, listenSocket_, EVFILT_READ, EV_ADD, 0, 0, nullptr);
        kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
#else
        // Create epoll
        eventFd_ = epoll_create1(0);
        if (eventFd_ < 0) {
            close(listenSocket_);
            return false;
        }
        
        // Add listen socket
        struct epoll_event ev;
        ev.events = EPOLLIN;
        ev.data.fd = listenSocket_;
        epoll_ctl(eventFd_, EPOLL_CTL_ADD, listenSocket_, &ev);
#endif
        
        return true;
    }

    void start() {
        running_.store(true, std::memory_order_release);
        serverThread_ = std::thread([this] { serverLoop(); });
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        if (serverThread_.joinable()) {
            serverThread_.join();
        }
        
        for (auto& client : clients_) {
            if (client.fd >= 0) {
                close(client.fd);
                client.fd = -1;
            }
        }
        
        if (eventFd_ >= 0) {
            close(eventFd_);
            eventFd_ = -1;
        }
        if (listenSocket_ >= 0) {
            close(listenSocket_);
            listenSocket_ = -1;
        }
    }

    uint64_t getRequestsReceived() const { return requestsReceived_.load(); }
    uint64_t getMessagesRecovered() const { return messagesRecovered_.load(); }
    uint64_t getBytesRecovered() const { return bytesRecovered_.load(); }

private:
    void serverLoop() {
#ifdef __APPLE__
        struct kevent events[MAX_EVENTS];
        struct timespec timeout = {0, 10000000};  // 10ms
        
        while (running_.load(std::memory_order_relaxed)) {
            int nfds = kevent(eventFd_, nullptr, 0, events, MAX_EVENTS, &timeout);
            
            for (int i = 0; i < nfds; ++i) {
                int fd = static_cast<int>(events[i].ident);
                
                if (fd == listenSocket_) {
                    acceptClient();
                } else {
                    ClientState* client = findClient(fd);
                    if (!client) continue;
                    
                    if (events[i].filter == EVFILT_READ) {
                        handleRead(client);
                    }
                    if (events[i].filter == EVFILT_WRITE) {
                        handleWrite(client);
                    }
                    if (events[i].flags & (EV_EOF | EV_ERROR)) {
                        closeClient(client);
                    }
                }
            }
            
            // Process pending recovery requests
            for (auto& client : clients_) {
                if (client.fd >= 0 && client.hasRequest && client.sendLength == 0) {
                    processRecoveryRequest(&client);
                }
            }
        }
#else
        struct epoll_event events[MAX_EVENTS];
        
        while (running_.load(std::memory_order_relaxed)) {
            int nfds = epoll_wait(eventFd_, events, MAX_EVENTS, 10);
            
            for (int i = 0; i < nfds; ++i) {
                if (events[i].data.fd == listenSocket_) {
                    acceptClient();
                } else {
                    int fd = events[i].data.fd;
                    ClientState* client = findClient(fd);
                    if (!client) continue;
                    
                    if (events[i].events & EPOLLIN) {
                        handleRead(client);
                    }
                    if (events[i].events & EPOLLOUT) {
                        handleWrite(client);
                    }
                    if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                        closeClient(client);
                    }
                }
            }
            
            // Process pending recovery requests
            for (auto& client : clients_) {
                if (client.fd >= 0 && client.hasRequest && client.sendLength == 0) {
                    processRecoveryRequest(&client);
                }
            }
        }
#endif
    }

    void acceptClient() {
        struct sockaddr_in addr;
        socklen_t len = sizeof(addr);
        int fd = accept(listenSocket_, reinterpret_cast<struct sockaddr*>(&addr), &len);
        
        if (fd < 0) return;
        
        // Set non-blocking
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        
        // Find free slot
        ClientState* client = nullptr;
        for (auto& c : clients_) {
            if (c.fd < 0) {
                client = &c;
                break;
            }
        }
        
        if (!client) {
            close(fd);
            return;
        }
        
        // Configure socket
        int opt = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
        
        int bufSize = static_cast<int>(config_.sendBufferSize);
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufSize, sizeof(bufSize));
        
        client->fd = fd;
        client->hasRequest = false;
        client->sendOffset = 0;
        client->sendLength = 0;
        
#ifdef __APPLE__
        struct kevent ev;
        EV_SET(&ev, fd, EVFILT_READ, EV_ADD, 0, 0, nullptr);
        kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
#else
        struct epoll_event ev;
        ev.events = EPOLLIN | EPOLLET;
        ev.data.fd = fd;
        epoll_ctl(eventFd_, EPOLL_CTL_ADD, fd, &ev);
#endif
    }

    ClientState* findClient(int fd) {
        for (auto& c : clients_) {
            if (c.fd == fd) return &c;
        }
        return nullptr;
    }

    void closeClient(ClientState* client) {
        if (client->fd >= 0) {
#ifdef __APPLE__
            struct kevent ev;
            EV_SET(&ev, client->fd, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
            kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
            EV_SET(&ev, client->fd, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
            kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
#else
            epoll_ctl(eventFd_, EPOLL_CTL_DEL, client->fd, nullptr);
#endif
            close(client->fd);
            client->fd = -1;
            client->hasRequest = false;
        }
    }

    void handleRead(ClientState* client) {
        RecoveryRequest req;
        ssize_t n = recv(client->fd, &req, sizeof(req), 0);
        
        if (n <= 0) {
            closeClient(client);
            return;
        }
        
        if (n == sizeof(req) && req.magic == 0x52455130) {
            client->request = req;
            client->hasRequest = true;
            client->currentSeq = req.startSeqNum;
            requestsReceived_.fetch_add(1, std::memory_order_relaxed);
            
#ifdef __APPLE__
            struct kevent ev;
            EV_SET(&ev, client->fd, EVFILT_WRITE, EV_ADD, 0, 0, nullptr);
            kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
#else
            struct epoll_event ev;
            ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
            ev.data.fd = client->fd;
            epoll_ctl(eventFd_, EPOLL_CTL_MOD, client->fd, &ev);
#endif
        }
    }

    void handleWrite(ClientState* client) {
        if (client->sendLength == 0) return;
        
        while (client->sendOffset < client->sendLength) {
            ssize_t n = send(client->fd, 
                client->sendBuffer.data() + client->sendOffset,
                client->sendLength - client->sendOffset, 0);
            
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                closeClient(client);
                return;
            }
            
            client->sendOffset += n;
            bytesRecovered_.fetch_add(n, std::memory_order_relaxed);
        }
        
        if (client->sendOffset >= client->sendLength) {
            client->sendOffset = 0;
            client->sendLength = 0;
            
            // Check if more messages to send
            if (client->currentSeq > client->request.endSeqNum) {
                client->hasRequest = false;
                
#ifdef __APPLE__
                struct kevent ev;
                EV_SET(&ev, client->fd, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
                kevent(eventFd_, &ev, 1, nullptr, 0, nullptr);
#else
                struct epoll_event ev;
                ev.events = EPOLLIN | EPOLLET;
                ev.data.fd = client->fd;
                epoll_ctl(eventFd_, EPOLL_CTL_MOD, client->fd, &ev);
#endif
            }
        }
    }

    void processRecoveryRequest(ClientState* client) {
        SeqNum endSeq = std::min(client->request.endSeqNum,
            client->currentSeq + config_.maxMessagesPerRequest - 1);
        
        // Check available range
        SeqNum minAvail = messageStore_->getMinSeqNum();
        SeqNum maxAvail = messageStore_->getMaxSeqNum();
        
        RecoveryResponse response;
        response.startSeqNum = client->currentSeq;
        
        if (client->currentSeq < minAvail || client->currentSeq > maxAvail) {
            response.status = ErrorCode::RECOVERY_FAILED;
            response.endSeqNum = 0;
            response.messageCount = 0;
            response.totalBytes = 0;
            
            std::memcpy(client->sendBuffer.data(), &response, sizeof(response));
            client->sendLength = sizeof(response);
            client->hasRequest = false;
            return;
        }
        
        // Retrieve messages
        size_t bufferOffset = sizeof(RecoveryResponse);
        size_t bufferRemaining = client->sendBuffer.size() - bufferOffset;
        
        size_t bytesWritten = messageStore_->retrieveRange(
            client->currentSeq, endSeq,
            client->sendBuffer.data() + bufferOffset, bufferRemaining);
        
        // Count messages
        uint32_t msgCount = 0;
        size_t pos = 0;
        while (pos < bytesWritten) {
            auto* hdr = reinterpret_cast<MessageRingBuffer::MessageHeader*>(
                client->sendBuffer.data() + bufferOffset + pos);
            size_t alignedSize = (MessageRingBuffer::HEADER_SIZE + hdr->length + 7) & ~7;
            pos += alignedSize;
            ++msgCount;
        }
        
        response.status = ErrorCode::OK;
        response.endSeqNum = client->currentSeq + msgCount - 1;
        response.messageCount = msgCount;
        response.totalBytes = static_cast<uint32_t>(bytesWritten);
        
        std::memcpy(client->sendBuffer.data(), &response, sizeof(response));
        client->sendLength = sizeof(response) + bytesWritten;
        client->currentSeq += msgCount;
        
        messagesRecovered_.fetch_add(msgCount, std::memory_order_relaxed);
    }
};

}  // namespace mdh
