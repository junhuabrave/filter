#pragma once

#include <string>
#include <atomic>
#include <thread>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "core/types.h"
#include "sbe/normalized_message.h"
#include "utils/spsc_queue.h"

#ifdef __x86_64__
#include <immintrin.h>
#define CPU_PAUSE() _mm_pause()
#elif defined(__aarch64__)
#define CPU_PAUSE() __asm__ volatile("yield")
#else
#define CPU_PAUSE() ((void)0)
#endif

namespace mdh {

struct MulticastConfig {
    std::string groupAddress{"239.255.0.1"};
    uint16_t port{30001};
    std::string interfaceAddress{"0.0.0.0"};
    uint8_t ttl{1};
    bool loopback{false};
    size_t sendBufferSize{16 * 1024 * 1024};
    size_t batchSize{64};  // Messages per datagram
};

// Batched datagram structure
struct alignas(8) DatagramHeader {
    uint32_t magic{0x4D444831};  // "MDH1"
    uint16_t count;               // Number of messages
    uint16_t length;              // Total payload length
    SeqNum firstSeqNum;           // First sequence number in batch
    Timestamp sendTime;           // Send timestamp
};

class MulticastPublisher {
    static constexpr size_t MAX_DATAGRAM_SIZE = 65000;
    static constexpr size_t QUEUE_SIZE = 1 << 16;  // 64K messages

    int socket_{-1};
    struct sockaddr_in destAddr_;
    MulticastConfig config_;
    
    SPSCQueue<NormalizedMessage, QUEUE_SIZE> queue_;
    std::atomic<bool> running_{false};
    std::thread sendThread_;
    
    // Stats
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> messagesSent_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> datagramsSent_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> byteSent_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> drops_{0};

public:
    ~MulticastPublisher() {
        stop();
    }

    bool init(const MulticastConfig& config) {
        config_ = config;
        
        socket_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (socket_ < 0) return false;
        
        // Set send buffer size
        int bufSize = static_cast<int>(config.sendBufferSize);
        setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, &bufSize, sizeof(bufSize));
        
        // Set TTL
        setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_TTL, &config.ttl, sizeof(config.ttl));
        
        // Set loopback
        uint8_t loop = config.loopback ? 1 : 0;
        setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
        
        // Set outgoing interface
        struct in_addr ifAddr;
        inet_pton(AF_INET, config.interfaceAddress.c_str(), &ifAddr);
        setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_IF, &ifAddr, sizeof(ifAddr));
        
        // Setup destination address
        std::memset(&destAddr_, 0, sizeof(destAddr_));
        destAddr_.sin_family = AF_INET;
        destAddr_.sin_port = htons(config.port);
        inet_pton(AF_INET, config.groupAddress.c_str(), &destAddr_.sin_addr);
        
        return true;
    }

    void start() {
        running_.store(true, std::memory_order_release);
        sendThread_ = std::thread([this] { sendLoop(); });
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        if (sendThread_.joinable()) {
            sendThread_.join();
        }
        if (socket_ >= 0) {
            close(socket_);
            socket_ = -1;
        }
    }

    // Called by feed handler - non-blocking
    bool publish(const NormalizedMessage& msg) {
        if (!queue_.push(msg)) {
            drops_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        return true;
    }

    // Stats
    uint64_t getMessagesSent() const { return messagesSent_.load(std::memory_order_relaxed); }
    uint64_t getDatagramsSent() const { return datagramsSent_.load(std::memory_order_relaxed); }
    uint64_t getBytesSent() const { return byteSent_.load(std::memory_order_relaxed); }
    uint64_t getDrops() const { return drops_.load(std::memory_order_relaxed); }

private:
    void sendLoop() {
        alignas(64) char buffer[MAX_DATAGRAM_SIZE];
        NormalizedMessage messages[128];
        
        while (running_.load(std::memory_order_relaxed)) {
            size_t count = queue_.popBatch(messages, config_.batchSize);
            
            if (count == 0) {
                CPU_PAUSE();
                continue;
            }
            
            // Build datagram
            DatagramHeader* header = reinterpret_cast<DatagramHeader*>(buffer);
            header->count = static_cast<uint16_t>(count);
            header->firstSeqNum = messages[0].header.seqNum;
            header->sendTime = nowNanos();
            
            size_t offset = sizeof(DatagramHeader);
            for (size_t i = 0; i < count; ++i) {
                size_t msgSize = messages[i].totalSize();
                if (offset + msgSize > MAX_DATAGRAM_SIZE) {
                    // Send current batch
                    sendDatagram(buffer, offset, header);
                    
                    // Start new batch
                    header->count = static_cast<uint16_t>(count - i);
                    header->firstSeqNum = messages[i].header.seqNum;
                    header->sendTime = nowNanos();
                    offset = sizeof(DatagramHeader);
                }
                
                std::memcpy(buffer + offset, &messages[i], msgSize);
                offset += msgSize;
            }
            
            // Send remaining
            if (offset > sizeof(DatagramHeader)) {
                sendDatagram(buffer, offset, header);
            }
            
            messagesSent_.fetch_add(count, std::memory_order_relaxed);
        }
    }

    void sendDatagram(char* buffer, size_t length, DatagramHeader* header) {
        header->length = static_cast<uint16_t>(length - sizeof(DatagramHeader));
        
        ssize_t sent = sendto(socket_, buffer, length, 0,
            reinterpret_cast<struct sockaddr*>(&destAddr_), sizeof(destAddr_));
        
        if (sent > 0) {
            datagramsSent_.fetch_add(1, std::memory_order_relaxed);
            byteSent_.fetch_add(sent, std::memory_order_relaxed);
        }
    }
};

}  // namespace mdh
