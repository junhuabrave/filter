#pragma once

#include <cinttypes>
#include <memory>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <mutex>
#include <condition_variable>

#include "core/types.h"
#include "exchange/exchange_session.h"
#include "protocol/protocol_parser.h"
#include "sbe/normalized_message.h"
#include "transport/multicast_publisher.h"
#include "recovery/recovery_server.h"
#include "utils/ring_buffer.h"
#include "utils/spsc_queue.h"
#include "metrics_collector.h"

#ifdef __x86_64__
#include <immintrin.h>
#define CPU_PAUSE() _mm_pause()
#elif defined(__aarch64__)
#define CPU_PAUSE() __asm__ volatile("yield")
#else
#define CPU_PAUSE() ((void)0)
#endif

namespace mdh {

// =============================================================================
// Wait Strategy - Flexible idle behavior (busy-spin vs condition variable)
// =============================================================================

enum class WaitStrategy {
    BUSY_SPIN,      // Lowest latency, highest CPU usage
    YIELD,          // Low latency, moderate CPU (uses CPU_PAUSE)
    SLEEP_1US,      // Microsecond sleep, low CPU
    SLEEP_10US,     // 10 microsecond sleep
    SLEEP_100US,    // 100 microsecond sleep  
    CONDITION_VAR   // Lowest CPU, highest latency (event-driven)
};

class WaitStrategyExecutor {
    WaitStrategy strategy_;
    std::unique_ptr<std::mutex> mutex_;
    std::unique_ptr<std::condition_variable> cv_;
    std::atomic<bool>* signal_{nullptr};
    
public:
    explicit WaitStrategyExecutor(WaitStrategy strategy = WaitStrategy::YIELD)
        : strategy_(strategy)
        , mutex_(std::make_unique<std::mutex>())
        , cv_(std::make_unique<std::condition_variable>()) {}
    
    // Move-only (mutex/cv are non-copyable)
    WaitStrategyExecutor(WaitStrategyExecutor&&) = default;
    WaitStrategyExecutor& operator=(WaitStrategyExecutor&&) = default;
    WaitStrategyExecutor(const WaitStrategyExecutor&) = delete;
    WaitStrategyExecutor& operator=(const WaitStrategyExecutor&) = delete;
    
    void setSignal(std::atomic<bool>* signal) { signal_ = signal; }
    
    void wait() {
        switch (strategy_) {
            case WaitStrategy::BUSY_SPIN:
                // Pure spin - maximum throughput, burns CPU
                break;
            case WaitStrategy::YIELD:
                CPU_PAUSE();
                break;
            case WaitStrategy::SLEEP_1US:
                std::this_thread::sleep_for(std::chrono::microseconds(1));
                break;
            case WaitStrategy::SLEEP_10US:
                std::this_thread::sleep_for(std::chrono::microseconds(10));
                break;
            case WaitStrategy::SLEEP_100US:
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                break;
            case WaitStrategy::CONDITION_VAR:
                if (signal_ && mutex_ && cv_) {
                    std::unique_lock<std::mutex> lock(*mutex_);
                    cv_->wait_for(lock, std::chrono::milliseconds(1), 
                                 [this] { return signal_->load(std::memory_order_relaxed); });
                }
                break;
        }
    }
    
    void notify() {
        if (strategy_ == WaitStrategy::CONDITION_VAR && cv_) {
            cv_->notify_one();
        }
    }
    
    void notifyAll() {
        if (strategy_ == WaitStrategy::CONDITION_VAR && cv_) {
            cv_->notify_all();
        }
    }
};

// =============================================================================
// Error Handler - Centralized error handling with configurable callbacks
// =============================================================================

enum class ErrorSeverity {
    INFO,
    WARNING,
    ERROR,
    CRITICAL
};

struct FeedHandlerError {
    ErrorSeverity severity;
    ErrorCode code;
    std::string message;
    uint32_t shardId;
    uint64_t timestamp;
};

using ErrorCallback = std::function<void(const FeedHandlerError&)>;
using GapCallback = std::function<void(SeqNum gapStart, SeqNum gapEnd, bool recovered)>;

struct ShardConfig {
    uint32_t shardId;
    uint32_t numShards;
    int cpuCore;  // Core to pin to (-1 = no pinning)
};

// Per-shard feed handler
class ShardHandler {
    static constexpr size_t QUEUE_SIZE = 1 << 18;  // 256K messages
    static constexpr size_t BUFFER_SIZE = 1 << 16;  // 64KB receive buffer
    
    ShardConfig config_;
    IExchangeSession* session_;
    IProtocolParser* parser_;
    
    SPSCQueue<NormalizedMessage, QUEUE_SIZE>* outputQueue_;
    
    std::atomic<bool> running_{false};
    std::thread thread_;
    
    alignas(64) char recvBuffer_[BUFFER_SIZE];
    size_t recvBufferLen_{0};
    
    // Metrics reference (avoids pointer dereference in hot path)
    ParserMetrics* parserMetrics_;
    
    // Stats
    struct alignas(CACHE_LINE_SIZE) Stats {
        uint64_t messagesReceived{0};
        uint64_t bytesReceived{0};
        uint64_t parseErrors{0};
        uint64_t gapsDetected{0};
    } stats_;

public:
    ShardHandler(const ShardConfig& config, 
                 IExchangeSession* session,
                 IProtocolParser* parser,
                 SPSCQueue<NormalizedMessage, QUEUE_SIZE>* outputQueue)
        : config_(config)
        , session_(session)
        , parser_(parser)
        , outputQueue_(outputQueue)
        , parserMetrics_(&MetricsCollector::instance().parserMetrics(config.shardId))
    {
    }

    void start() {
        running_.store(true, std::memory_order_release);
        thread_ = std::thread([this] { run(); });
        
#ifndef __APPLE__
        if (config_.cpuCore >= 0) {
            cpu_set_t cpuset;
            CPU_ZERO(&cpuset);
            CPU_SET(config_.cpuCore, &cpuset);
            pthread_setaffinity_np(thread_.native_handle(), sizeof(cpuset), &cpuset);
        }
#endif
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    const Stats& getStats() const { return stats_; }

    // Called by session when data is received
    void onSessionMessage(const char* data, size_t length) {
        Timestamp startTime = nowNanos();
        
        stats_.bytesReceived += length;
        
        // Record metrics (cached pointer for zero overhead)
        parserMetrics_->messagesReceived.fetch_add(1, std::memory_order_relaxed);
        parserMetrics_->bytesReceived.fetch_add(length, std::memory_order_relaxed);
        
        // Append to buffer
        if (recvBufferLen_ + length > BUFFER_SIZE) {
            // Buffer overflow - should not happen with proper sizing
            parserMetrics_->parseErrors.fetch_add(1, std::memory_order_relaxed);
            recvBufferLen_ = 0;
        }
        std::memcpy(recvBuffer_ + recvBufferLen_, data, length);
        recvBufferLen_ += length;
        
        // Parse messages
        size_t consumed = parser_->parse(recvBuffer_, recvBufferLen_,
            [this, startTime](const NormalizedMessage& msg) {
                NormalizedMessage outMsg = msg;
                outMsg.header.receiveTime = startTime;
                
                // Check shard ownership
                if (shouldProcess(msg)) {
                    if (!outputQueue_->push(outMsg)) {
                        // Queue full - increment drop counter
                        parserMetrics_->parseErrors.fetch_add(1, std::memory_order_relaxed);
                    }
                    stats_.messagesReceived++;
                    parserMetrics_->messagesProcessed.fetch_add(1, std::memory_order_relaxed);
                }
            });
        
        // Record latency
        Timestamp endTime = nowNanos();
        uint32_t latency_us = (endTime - startTime) / 1000;
        parserMetrics_->latencyHistogram.record(latency_us, endTime);
        
        // Shift remaining data
        if (consumed > 0 && consumed < recvBufferLen_) {
            std::memmove(recvBuffer_, recvBuffer_ + consumed, recvBufferLen_ - consumed);
        }
        recvBufferLen_ -= consumed;
    }

private:
    void run() {
        while (running_.load(std::memory_order_relaxed)) {
            // Poll session for data
            session_->poll();
            
            // Check for sequence gaps
            if (parser_->hasGap()) {
                auto [gapStart, gapEnd] = parser_->getGapRange();
                stats_.gapsDetected++;
                
                // Record gap metric
                auto& metrics = MetricsCollector::instance().sequencerMetrics();
                metrics.gapsDetected.fetch_add(1, std::memory_order_relaxed);
                
                session_->requestRecovery(gapStart, gapEnd);
            }
        }
    }

    bool shouldProcess(const NormalizedMessage& msg) {
        // Determine symbol based on message type
        SymbolId symbol;
        switch (msg.getTemplateId()) {
            case TemplateId::TRADE:
                symbol = msg.body.trade.symbol;
                break;
            case TemplateId::QUOTE:
                symbol = msg.body.quote.symbol;
                break;
            case TemplateId::ORDER_ADD:
                symbol = msg.body.orderAdd.symbol;
                break;
            case TemplateId::ORDER_DELETE:
                symbol = msg.body.orderDelete.symbol;
                break;
            case TemplateId::ORDER_EXECUTE:
                symbol = msg.body.orderExecute.symbol;
                break;
            default:
                return true;  // Process non-symbol messages on all shards
        }
        
        return getShardId(symbol, config_.numShards) == config_.shardId;
    }
};

// Main feed handler orchestrating all shards
struct FeedHandlerConfig {
    // Shard configuration
    uint32_t numShards{4};
    int startCpuCore{-1};  // First core for shard threads (-1 = no pinning)
    
    // Memory configuration
    size_t messageStoreSize{1ULL << 30};  // 1GB default
    size_t queueSize{1 << 18};            // 256K messages per shard
    
    // Wait strategy for idle loops
    WaitStrategy sequencerWaitStrategy{WaitStrategy::YIELD};
    WaitStrategy shardWaitStrategy{WaitStrategy::YIELD};
    
    // Transport configuration
    MulticastConfig multicastConfig;
    RecoveryServerConfig recoveryConfig;
    
    // Error handling callbacks (optional)
    ErrorCallback onError{nullptr};
    GapCallback onGap{nullptr};
    
    // Recovery configuration
    uint32_t maxRecoveryAttempts{3};
    uint32_t recoveryTimeoutMs{5000};
};

class FeedHandler {
    static constexpr size_t QUEUE_SIZE = 1 << 18;
    
    FeedHandlerConfig config_;
    
    // Message store for recovery
    std::unique_ptr<MessageRingBuffer> messageStore_;
    
    // Output
    std::unique_ptr<MulticastPublisher> publisher_;
    std::unique_ptr<RecoveryServer> recoveryServer_;
    
    // Per-shard components
    struct ShardContext {
        std::unique_ptr<IExchangeSession> session;
        std::unique_ptr<IProtocolParser> parser;
        std::unique_ptr<SPSCQueue<NormalizedMessage, QUEUE_SIZE>> queue;
        std::unique_ptr<ShardHandler> handler;
    };
    std::vector<ShardContext> shards_;
    
    // Sequencer thread
    std::atomic<bool> running_{false};
    std::thread sequencerThread_;
    SeqNum nextSeqNum_{1};
    
    // Wait strategy for sequencer idle
    WaitStrategyExecutor sequencerWait_;
    std::atomic<bool> hasWork_{false};
    
    // Stats
    std::atomic<uint64_t> totalMessages_{0};
    std::atomic<uint64_t> totalBytes_{0};
    
    // Error reporting helper
    void reportError(ErrorSeverity severity, ErrorCode code, 
                     const std::string& msg, uint32_t shardId = 0) {
        if (config_.onError) {
            config_.onError({severity, code, msg, shardId, nowNs()});
        }
    }
    
    void reportGap(SeqNum start, SeqNum end, bool recovered) {
        if (config_.onGap) {
            config_.onGap(start, end, recovered);
        }
    }

public:
    bool init(const FeedHandlerConfig& config,
              std::function<std::unique_ptr<IExchangeSession>()> sessionFactory,
              std::function<std::unique_ptr<IProtocolParser>()> parserFactory) {
        config_ = config;
        
        // Initialize wait strategy
        sequencerWait_ = WaitStrategyExecutor(config.sequencerWaitStrategy);
        sequencerWait_.setSignal(&hasWork_);
        
        // Create message store
        messageStore_ = std::make_unique<MessageRingBuffer>(config.messageStoreSize);
        
        // Create publisher
        publisher_ = std::make_unique<MulticastPublisher>();
        if (!publisher_->init(config.multicastConfig)) {
            reportError(ErrorSeverity::CRITICAL, ErrorCode::INIT_FAILED, 
                       "Failed to initialize multicast publisher");
            return false;
        }
        
        // Create recovery server
        recoveryServer_ = std::make_unique<RecoveryServer>(messageStore_.get());
        if (!recoveryServer_->init(config.recoveryConfig)) {
            reportError(ErrorSeverity::CRITICAL, ErrorCode::INIT_FAILED,
                       "Failed to initialize recovery server");
            return false;
        }
        
        // Create shards
        shards_.resize(config.numShards);
        for (uint32_t i = 0; i < config.numShards; ++i) {
            // Only pin to CPU if startCpuCore >= 0
            int cpuCore = (config.startCpuCore >= 0) 
                        ? config.startCpuCore + static_cast<int>(i) 
                        : -1;
            
            ShardConfig shardConfig{
                .shardId = i,
                .numShards = config.numShards,
                .cpuCore = cpuCore
            };
            
            auto& ctx = shards_[i];
            ctx.session = sessionFactory();
            ctx.parser = parserFactory();
            ctx.queue = std::make_unique<SPSCQueue<NormalizedMessage, QUEUE_SIZE>>();
            ctx.handler = std::make_unique<ShardHandler>(
                shardConfig, ctx.session.get(), ctx.parser.get(), ctx.queue.get());
            
            // Wire session callbacks to deliver messages to handler
            ShardHandler* handler = ctx.handler.get();
            SessionCallbacks callbacks;
            callbacks.onMessage = [handler, this](const char* data, size_t len) {
                handler->onSessionMessage(data, len);
                // Signal sequencer that work is available
                hasWork_.store(true, std::memory_order_relaxed);
                sequencerWait_.notify();
            };
            callbacks.onError = [this, i](ErrorCode code, const std::string& msg) {
                reportError(ErrorSeverity::ERROR, code, msg, i);
            };
            callbacks.onSequenceGap = [this, i](SeqNum seq) {
                reportError(ErrorSeverity::WARNING, ErrorCode::SEQUENCE_GAP,
                           "Gap detected at seq " + std::to_string(seq), i);
            };
            callbacks.onStateChange = [](SessionState state) {
                printf("Session state: %d\n", static_cast<int>(state));
            };
            ctx.session->setCallbacks(callbacks);
        }
        
        return true;
    }

    void start() {
        // Initialize metrics with actual shard count
        MetricsCollector::instance().initialize(
            "market-data-handler",
            "localhost:4317",
            config_.numShards
        );
        MetricsCollector::instance().setConsoleOutput(true);  // Enable console output for monitoring
        MetricsCollector::instance().startExporter(10000);    // Export every 10 seconds
        
        running_.store(true, std::memory_order_release);
        
        // Start publisher
        publisher_->start();
        
        // Start recovery server
        recoveryServer_->start();
        
        // Start shards
        for (auto& shard : shards_) {
            shard.handler->start();
        }
        
        // Start sequencer
        sequencerThread_ = std::thread([this] { sequencerLoop(); });
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        
        if (sequencerThread_.joinable()) {
            sequencerThread_.join();
        }
        
        for (auto& shard : shards_) {
            shard.handler->stop();
        }
        
        recoveryServer_->stop();
        publisher_->stop();
        
        // Shutdown metrics and export final batch
        MetricsCollector::instance().shutdown();
    }

    // Connect and login to exchanges
    bool connectAll() {
        for (auto& shard : shards_) {
            if (!shard.session->connect()) return false;
            if (!shard.session->login()) return false;
        }
        return true;
    }

    void disconnectAll() {
        for (auto& shard : shards_) {
            shard.session->logout();
            shard.session->disconnect();
        }
    }

    // Stats
    void printStats() const {
        printf("Total: msgs=%" PRIu64 " bytes=%" PRIu64 "\n", 
               totalMessages_.load(), totalBytes_.load());
        printf("Publisher: sent=%" PRIu64 " drops=%" PRIu64 "\n",
               publisher_->getMessagesSent(), publisher_->getDrops());
        printf("Recovery: requests=%" PRIu64 " recovered=%" PRIu64 "\n",
               recoveryServer_->getRequestsReceived(),
               recoveryServer_->getMessagesRecovered());
    }

private:
    void sequencerLoop() {
        NormalizedMessage messages[256];
        
        auto& seqMetrics = MetricsCollector::instance().sequencerMetrics();
        auto& pubMetrics = MetricsCollector::instance().publisherMetrics();
        
        while (running_.load(std::memory_order_relaxed)) {
            bool anyWork = false;
            
            // Round-robin across shards
            for (auto& shard : shards_) {
                size_t count = shard.queue->popBatch(messages, 64);
                
                for (size_t i = 0; i < count; ++i) {
                    // Assign global sequence number
                    messages[i].header.seqNum = nextSeqNum_++;
                    
                    // Store for recovery
                    char buffer[256];
                    size_t len = messages[i].serialize(buffer, sizeof(buffer));
                    messageStore_->store(messages[i].header.seqNum, buffer, len);
                    
                    // Publish to multicast
                    if (publisher_->publish(messages[i])) {
                        pubMetrics.messagesSent.fetch_add(1, std::memory_order_relaxed);
                        pubMetrics.bytesSent.fetch_add(len, std::memory_order_relaxed);
                    } else {
                        pubMetrics.messagesDropped.fetch_add(1, std::memory_order_relaxed);
                    }
                    
                    seqMetrics.messagesSequenced.fetch_add(1, std::memory_order_relaxed);
                    totalMessages_.fetch_add(1, std::memory_order_relaxed);
                    totalBytes_.fetch_add(len, std::memory_order_relaxed);
                }
                
                if (count > 0) anyWork = true;
            }
            
            if (!anyWork) {
                // Use configurable wait strategy instead of hardcoded CPU_PAUSE
                hasWork_.store(false, std::memory_order_relaxed);
                sequencerWait_.wait();
            }
        }
    }
    
public:
    // Accessors for runtime configuration
    WaitStrategy getSequencerWaitStrategy() const { 
        return config_.sequencerWaitStrategy; 
    }
    
    void setSequencerWaitStrategy(WaitStrategy strategy) {
        config_.sequencerWaitStrategy = strategy;
        sequencerWait_ = WaitStrategyExecutor(strategy);
        sequencerWait_.setSignal(&hasWork_);
    }
    
    const FeedHandlerConfig& getConfig() const { return config_; }
};

}  // namespace mdh
