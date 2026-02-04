#pragma once

#include <atomic>
#include <array>
#include <memory>
#include <thread>
#include <vector>
#include <cstdint>
#include "../core/types.h"

namespace mdh {

/// Lock-free latency histogram for recording P50/P90/P99 latencies
/// @note compute() may observe partially-written samples during high throughput.
///       This is acceptable for monitoring purposes; percentiles are approximate.
class LatencyHistogram {
public:
    static constexpr size_t CAPACITY = 10000;
    
    /// Atomic sample to prevent torn reads during concurrent access
    struct Sample {
        std::atomic<uint32_t> latency_us{0};      // Microseconds
        std::atomic<uint64_t> timestamp_ns{0};    // Nanoseconds (for context)
    };
    
    struct PercentileStats {
        uint32_t p50 = 0;
        uint32_t p90 = 0;
        uint32_t p99 = 0;
        uint32_t min = 0;
        uint32_t max = 0;
        uint32_t count = 0;
    };
    
    /// Record a latency sample (wait-free, <100ns overhead)
    void record(uint32_t latency_us, uint64_t timestamp_ns = 0);
    
    /// Compute percentiles from recorded samples (non-critical path)
    PercentileStats compute() const;
    
private:
    alignas(64) std::array<Sample, CAPACITY> samples_;
    alignas(64) std::atomic<size_t> writeIdx_{0};
    alignas(64) std::atomic<size_t> sampleCount_{0};  // Tracks actual recorded samples (up to CAPACITY)
};

/// Parser metrics per-shard
struct ParserMetrics {
    std::atomic<uint64_t> messagesReceived{0};      // NYSE message count
    std::atomic<uint64_t> messagesProcessed{0};     // Normalized messages out
    std::atomic<uint64_t> bytesReceived{0};         // Raw bytes from socket
    
    std::atomic<uint64_t> parseErrors{0};           // Malformed messages
    std::atomic<uint64_t> priceConversionErrors{0}; // Invalid price format
    std::atomic<uint64_t> sessionErrors{0};         // Connection/read errors
    
    LatencyHistogram latencyHistogram;              // Latency distribution
    
    // Symbol-level tracking (optional, up to 1000 symbols)
    std::array<std::atomic<uint64_t>, 1000> symbolMessageCount;
};

/// Sequencer metrics
struct SequencerMetrics {
    std::atomic<uint64_t> messagesSequenced{0};     // Total in-order
    std::atomic<uint64_t> reordersApplied{0};       // Out-of-order corrected
    std::atomic<uint64_t> gapsDetected{0};          // Sequence gaps found
    std::atomic<uint64_t> messagesRecovered{0};     // Recovery successful
    std::atomic<uint64_t> recoveryFailures{0};      // Recovery failed
    
    std::atomic<uint64_t> sequencerQueueDepth{0};   // Current queue size
    std::atomic<uint64_t> maxQueueDepth{0};         // Watermark
};

/// Publisher metrics
struct PublisherMetrics {
    std::atomic<uint64_t> messagesSent{0};          // Multicast datagrams
    std::atomic<uint64_t> bytesSent{0};             // Total bytes
    
    std::atomic<uint64_t> messagesDropped{0};       // Failed to enqueue
    std::atomic<uint64_t> bytesDropped{0};          // Bytes lost
    
    std::atomic<uint64_t> batchesSent{0};           // Datagram count
    std::atomic<uint64_t> sendErrors{0};            // Socket/network errors
    std::atomic<uint64_t> bufferFullCount{0};       // Times buffer was full
};

/// Recovery server metrics
struct RecoveryServerMetrics {
    std::atomic<uint64_t> connectionsAccepted{0};   // Total clients
    std::atomic<uint64_t> activeConnections{0};     // Current clients
    std::atomic<uint64_t> connectionErrors{0};      // Failed accepts
    
    std::atomic<uint64_t> requestsReceived{0};      // Recovery requests
    std::atomic<uint64_t> requestsCompleted{0};     // Successful
    std::atomic<uint64_t> requestsFailed{0};        // Failed
    
    std::atomic<uint64_t> messagesRecovered{0};     // Messages sent
    std::atomic<uint64_t> bytesRecovered{0};        // Total bytes
};

/// Central metrics collection point
/// Singleton pattern; all updates lock-free and atomic
class MetricsCollector {
public:
    static MetricsCollector& instance();
    
    // Initialize with OTel exporter endpoint and shard count
    void initialize(const std::string& serviceName, 
                   const std::string& collectorEndpoint = "localhost:4317",
                   uint32_t numShards = 4);
    
    ParserMetrics& parserMetrics(uint32_t shardId);
    SequencerMetrics& sequencerMetrics();
    PublisherMetrics& publisherMetrics();
    RecoveryServerMetrics& recoveryServerMetrics();
    
    // Start async export thread (low-priority)
    void startExporter(uint32_t exportIntervalMs = 10000);
    
    // Initialize Prometheus metrics endpoint
    void initializePrometheus(uint16_t port = 9090);
    
    // Get metrics in Prometheus text format (for /metrics endpoint)
    std::string getPrometheusMetrics() const;
    
    // Graceful shutdown
    void shutdown();
    
    // Manual export (for testing or on-demand)
    void exportNow();
    
    // Enable/disable console output for debugging
    void setConsoleOutput(bool enabled) { consoleOutput_ = enabled; }
    
private:
    MetricsCollector() = default;
    
    // Prevent copy/move
    MetricsCollector(const MetricsCollector&) = delete;
    MetricsCollector& operator=(const MetricsCollector&) = delete;
    
    std::array<ParserMetrics, 16> parserMetrics_;  // Max 16 shards
    SequencerMetrics sequencerMetrics_;
    PublisherMetrics publisherMetrics_;
    RecoveryServerMetrics recoveryServerMetrics_;
    uint32_t configuredNumShards_{4};  // Actual shards in use
    
    std::thread exporterThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> initialized_{false};
    
    uint32_t exportIntervalMs_{10000};
    bool consoleOutput_{false};
    
    std::string serviceName_;
    std::string collectorEndpoint_;
    
    void exportMetrics();
    void printConsoleMetrics();
};

// Utility function to get current time in nanoseconds
uint64_t nowNs();
uint64_t nowUs();

} // namespace mdh
