#include "metrics_collector.h"
#include "prometheus_server.h"
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>

namespace mdh {

// ============================================================================
// LatencyHistogram Implementation
// ============================================================================

void LatencyHistogram::record(uint32_t latency_us, uint64_t timestamp_ns) {
    size_t idx = writeIdx_.fetch_add(1, std::memory_order_relaxed) % CAPACITY;
    samples_[idx].latency_us.store(latency_us, std::memory_order_relaxed);
    samples_[idx].timestamp_ns.store(timestamp_ns, std::memory_order_relaxed);
    
    // Track count up to CAPACITY (saturates at CAPACITY)
    size_t count = sampleCount_.load(std::memory_order_relaxed);
    if (count < CAPACITY) {
        sampleCount_.fetch_add(1, std::memory_order_relaxed);
    }
}

LatencyHistogram::PercentileStats LatencyHistogram::compute() const {
    // Only read samples that have actually been recorded
    size_t count = std::min(sampleCount_.load(std::memory_order_relaxed), CAPACITY);
    
    PercentileStats stats;
    if (count == 0) {
        return stats;  // No samples yet
    }
    
    std::vector<uint32_t> values;
    values.reserve(count);
    
    // Collect samples atomically to avoid torn reads
    for (size_t i = 0; i < count; ++i) {
        values.push_back(samples_[i].latency_us.load(std::memory_order_relaxed));
    }
    
    std::sort(values.begin(), values.end());
    
    stats.count = static_cast<uint32_t>(count);
    stats.min = values.front();
    stats.max = values.back();
    stats.p50 = values[values.size() / 2];
    stats.p90 = values[values.size() * 9 / 10];
    stats.p99 = values[values.size() * 99 / 100];
    
    return stats;
}

// ============================================================================
// Time Utilities
// ============================================================================

uint64_t nowNs() {
    auto now = std::chrono::high_resolution_clock::now();
    return std::chrono::nanoseconds(now.time_since_epoch()).count();
}

uint64_t nowUs() {
    return nowNs() / 1000;
}

// ============================================================================
// MetricsCollector Implementation
// ============================================================================

MetricsCollector& MetricsCollector::instance() {
    static MetricsCollector collector;
    return collector;
}

ParserMetrics& MetricsCollector::parserMetrics(uint32_t shardId) {
    if (shardId >= configuredNumShards_) {
        fprintf(stderr, "[Metrics] WARNING: shardId %u >= configuredNumShards %u, clamping\n", 
                shardId, configuredNumShards_);
        shardId = configuredNumShards_ - 1;
    }
    return parserMetrics_[shardId];
}

SequencerMetrics& MetricsCollector::sequencerMetrics() {
    return sequencerMetrics_;
}

PublisherMetrics& MetricsCollector::publisherMetrics() {
    return publisherMetrics_;
}

RecoveryServerMetrics& MetricsCollector::recoveryServerMetrics() {
    return recoveryServerMetrics_;
}

void MetricsCollector::initialize(const std::string& serviceName,
                                  const std::string& collectorEndpoint,
                                  uint32_t numShards) {
    if (initialized_.exchange(true, std::memory_order_release)) {
        return;  // Already initialized
    }
    
    if (numShards > 16) {
        fprintf(stderr, "[Metrics] WARNING: numShards %u > MAX_SHARDS 16, clamping\n", numShards);
        numShards = 16;
    }
    
    configuredNumShards_ = numShards;
    serviceName_ = serviceName;
    collectorEndpoint_ = collectorEndpoint;
    
    std::cout << "[Metrics] Initialized: service=" << serviceName 
              << ", shards=" << numShards
              << ", collector=" << collectorEndpoint << "\n";
    
    // TODO: Initialize OpenTelemetry SDK here
    // For now, we'll use console exporter for demo
}

void MetricsCollector::startExporter(uint32_t intervalMs) {
    if (running_.exchange(true, std::memory_order_release)) {
        return;  // Already running
    }
    
    exportIntervalMs_ = intervalMs;
    
    exporterThread_ = std::thread([this] {
        // Set low priority for exporter thread
        #ifndef __APPLE__
        struct sched_param param;
        param.sched_priority = sched_get_priority_min(SCHED_OTHER);
        pthread_setschedparam(pthread_self(), SCHED_OTHER, &param);
        #endif
        
        while (running_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(exportIntervalMs_));
            exportMetrics();
        }
    });
    
    std::cout << "[Metrics] Exporter started (interval=" << intervalMs << "ms)\n";
}

void MetricsCollector::shutdown() {
    running_.store(false, std::memory_order_release);
    if (exporterThread_.joinable()) {
        exporterThread_.join();
    }
    std::cout << "[Metrics] Shutdown complete\n";
}

void MetricsCollector::exportNow() {
    exportMetrics();
}

void MetricsCollector::initializePrometheus(uint16_t port) {
    static std::unique_ptr<PrometheusServer> promServer;
    if (!promServer) {
        promServer = std::make_unique<PrometheusServer>(port);
        promServer->start([this]() { return this->getPrometheusMetrics(); });
    }
}

std::string MetricsCollector::getPrometheusMetrics() const {
    std::ostringstream os;
    
    // Helper lambda for HELP/TYPE comments
    auto help = [&os](const char* name, const char* help_text) {
        os << "# HELP " << name << " " << help_text << "\n";
    };
    auto type = [&os](const char* name, const char* metric_type) {
        os << "# TYPE " << name << " " << metric_type << "\n";
    };
    
    // ========================================
    // Parser Metrics (all shards)
    // ========================================
    help("mdh_parser_messages_received", "NYSE messages received (total across all shards)");
    type("mdh_parser_messages_received", "counter");
    uint64_t totalParserMsgs = 0;
    for (uint32_t i = 0; i < configuredNumShards_; ++i) {
        totalParserMsgs += parserMetrics_[i].messagesReceived.load(std::memory_order_relaxed);
    }
    os << "mdh_parser_messages_received " << totalParserMsgs << "\n";
    
    help("mdh_parser_bytes_received", "Raw bytes received from socket");
    type("mdh_parser_bytes_received", "counter");
    uint64_t totalParserBytes = 0;
    for (uint32_t i = 0; i < configuredNumShards_; ++i) {
        totalParserBytes += parserMetrics_[i].bytesReceived.load(std::memory_order_relaxed);
    }
    os << "mdh_parser_bytes_received " << totalParserBytes << "\n";
    
    help("mdh_parser_messages_processed", "Normalized messages processed");
    type("mdh_parser_messages_processed", "counter");
    uint64_t totalParserProcessed = 0;
    for (uint32_t i = 0; i < configuredNumShards_; ++i) {
        totalParserProcessed += parserMetrics_[i].messagesProcessed.load(std::memory_order_relaxed);
    }
    os << "mdh_parser_messages_processed " << totalParserProcessed << "\n";
    
    help("mdh_parser_errors", "Parse errors detected");
    type("mdh_parser_errors", "counter");
    uint64_t totalParserErrors = 0;
    for (uint32_t i = 0; i < configuredNumShards_; ++i) {
        totalParserErrors += parserMetrics_[i].parseErrors.load(std::memory_order_relaxed);
    }
    os << "mdh_parser_errors " << totalParserErrors << "\n";
    
    help("mdh_parser_latency_p50_us", "P50 latency in microseconds");
    type("mdh_parser_latency_p50_us", "gauge");
    auto latency_p50 = parserMetrics_[0].latencyHistogram.compute().p50;
    os << "mdh_parser_latency_p50_us " << latency_p50 << "\n";
    
    help("mdh_parser_latency_p90_us", "P90 latency in microseconds");
    type("mdh_parser_latency_p90_us", "gauge");
    auto latency_p90 = parserMetrics_[0].latencyHistogram.compute().p90;
    os << "mdh_parser_latency_p90_us " << latency_p90 << "\n";
    
    help("mdh_parser_latency_p99_us", "P99 latency in microseconds");
    type("mdh_parser_latency_p99_us", "gauge");
    auto latency_p99 = parserMetrics_[0].latencyHistogram.compute().p99;
    os << "mdh_parser_latency_p99_us " << latency_p99 << "\n";
    
    // ========================================
    // Sequencer Metrics
    // ========================================
    help("mdh_sequencer_messages_sequenced", "In-order messages processed");
    type("mdh_sequencer_messages_sequenced", "counter");
    auto seq_msgs = sequencerMetrics_.messagesSequenced.load(std::memory_order_relaxed);
    os << "mdh_sequencer_messages_sequenced " << seq_msgs << "\n";
    
    help("mdh_sequencer_gaps_detected", "Sequence gaps detected");
    type("mdh_sequencer_gaps_detected", "counter");
    auto seq_gaps = sequencerMetrics_.gapsDetected.load(std::memory_order_relaxed);
    os << "mdh_sequencer_gaps_detected " << seq_gaps << "\n";
    
    help("mdh_sequencer_messages_recovered", "Messages recovered via recovery server");
    type("mdh_sequencer_messages_recovered", "counter");
    auto seq_recovered = sequencerMetrics_.messagesRecovered.load(std::memory_order_relaxed);
    os << "mdh_sequencer_messages_recovered " << seq_recovered << "\n";
    
    help("mdh_sequencer_recovery_failures", "Failed recovery attempts");
    type("mdh_sequencer_recovery_failures", "counter");
    auto seq_failures = sequencerMetrics_.recoveryFailures.load(std::memory_order_relaxed);
    os << "mdh_sequencer_recovery_failures " << seq_failures << "\n";
    
    help("mdh_sequencer_reorders_applied", "Out-of-order corrections applied");
    type("mdh_sequencer_reorders_applied", "counter");
    auto seq_reorders = sequencerMetrics_.reordersApplied.load(std::memory_order_relaxed);
    os << "mdh_sequencer_reorders_applied " << seq_reorders << "\n";
    
    // ========================================
    // Publisher Metrics
    // ========================================
    help("mdh_publisher_messages_sent", "Multicast datagrams sent");
    type("mdh_publisher_messages_sent", "counter");
    auto pub_sent = publisherMetrics_.messagesSent.load(std::memory_order_relaxed);
    os << "mdh_publisher_messages_sent " << pub_sent << "\n";
    
    help("mdh_publisher_bytes_sent", "Total bytes sent");
    type("mdh_publisher_bytes_sent", "counter");
    auto pub_bytes = publisherMetrics_.bytesSent.load(std::memory_order_relaxed);
    os << "mdh_publisher_bytes_sent " << pub_bytes << "\n";
    
    help("mdh_publisher_messages_dropped", "Messages dropped (buffer full)");
    type("mdh_publisher_messages_dropped", "counter");
    auto pub_dropped = publisherMetrics_.messagesDropped.load(std::memory_order_relaxed);
    os << "mdh_publisher_messages_dropped " << pub_dropped << "\n";
    
    help("mdh_publisher_drop_rate", "Drop rate as percentage");
    type("mdh_publisher_drop_rate", "gauge");
    double drop_pct = 0.0;
    if ((pub_sent + pub_dropped) > 0) {
        drop_pct = (100.0 * pub_dropped) / (pub_sent + pub_dropped);
    }
    os << "mdh_publisher_drop_rate " << drop_pct << "\n";
    
    help("mdh_publisher_send_errors", "Socket/network errors");
    type("mdh_publisher_send_errors", "counter");
    auto pub_errors = publisherMetrics_.sendErrors.load(std::memory_order_relaxed);
    os << "mdh_publisher_send_errors " << pub_errors << "\n";
    
    // ========================================
    // Recovery Server Metrics
    // ========================================
    help("mdh_recovery_connections_accepted", "Total accepted connections");
    type("mdh_recovery_connections_accepted", "counter");
    auto rec_conn = recoveryServerMetrics_.connectionsAccepted.load(std::memory_order_relaxed);
    os << "mdh_recovery_connections_accepted " << rec_conn << "\n";
    
    help("mdh_recovery_active_connections", "Currently active connections");
    type("mdh_recovery_active_connections", "gauge");
    auto rec_active = recoveryServerMetrics_.activeConnections.load(std::memory_order_relaxed);
    os << "mdh_recovery_active_connections " << rec_active << "\n";
    
    help("mdh_recovery_messages_recovered", "Messages sent for recovery");
    type("mdh_recovery_messages_recovered", "counter");
    auto rec_msgs = recoveryServerMetrics_.messagesRecovered.load(std::memory_order_relaxed);
    os << "mdh_recovery_messages_recovered " << rec_msgs << "\n";
    
    help("mdh_recovery_requests_completed", "Completed recovery requests");
    type("mdh_recovery_requests_completed", "counter");
    auto rec_completed = recoveryServerMetrics_.requestsCompleted.load(std::memory_order_relaxed);
    os << "mdh_recovery_requests_completed " << rec_completed << "\n";
    
    help("mdh_recovery_requests_failed", "Failed recovery requests");
    type("mdh_recovery_requests_failed", "counter");
    auto rec_failed = recoveryServerMetrics_.requestsFailed.load(std::memory_order_relaxed);
    os << "mdh_recovery_requests_failed " << rec_failed << "\n";
    
    // ========================================
    // System Timestamp
    // ========================================
    auto timestamp = std::chrono::system_clock::now().time_since_epoch().count();
    os << "\n# Timestamp: " << (timestamp / 1000000000) << " seconds\n";
    
    return os.str();
}

void MetricsCollector::exportMetrics() {
    if (consoleOutput_) {
        printConsoleMetrics();
    }
    
    // TODO: Send to OpenTelemetry collector via OTLP/gRPC
    // For now, metrics are just collected in-memory
}

void MetricsCollector::printConsoleMetrics() {
    std::cout << "\n=== Metrics Export (every " << exportIntervalMs_ << "ms) ===\n";
    
    // Sequencer metrics
    auto seq_msgs = sequencerMetrics_.messagesSequenced.load(std::memory_order_relaxed);
    auto seq_gaps = sequencerMetrics_.gapsDetected.load(std::memory_order_relaxed);
    auto seq_recovered = sequencerMetrics_.messagesRecovered.load(std::memory_order_relaxed);
    auto seq_failures = sequencerMetrics_.recoveryFailures.load(std::memory_order_relaxed);
    
    std::cout << "Sequencer:\n"
              << "  messages_sequenced=" << seq_msgs << "\n"
              << "  gaps_detected=" << seq_gaps << "\n"
              << "  messages_recovered=" << seq_recovered << "\n"
              << "  recovery_failures=" << seq_failures << "\n";
    
    // Parser metrics (shard 0)
    auto& parser0 = parserMetrics_[0];
    auto p0_recv = parser0.messagesReceived.load(std::memory_order_relaxed);
    auto p0_proc = parser0.messagesProcessed.load(std::memory_order_relaxed);
    auto p0_errs = parser0.parseErrors.load(std::memory_order_relaxed);
    
    auto latency_stats = parser0.latencyHistogram.compute();
    
    std::cout << "Parser[Shard0]:\n"
              << "  messages_received=" << p0_recv << "\n"
              << "  messages_processed=" << p0_proc << "\n"
              << "  parse_errors=" << p0_errs << "\n"
              << "  latency_p50=" << latency_stats.p50 << "μs\n"
              << "  latency_p90=" << latency_stats.p90 << "μs\n"
              << "  latency_p99=" << latency_stats.p99 << "μs\n"
              << "  latency_min=" << latency_stats.min << "μs\n"
              << "  latency_max=" << latency_stats.max << "μs\n";
    
    // Publisher metrics
    auto pub_sent = publisherMetrics_.messagesSent.load(std::memory_order_relaxed);
    auto pub_dropped = publisherMetrics_.messagesDropped.load(std::memory_order_relaxed);
    auto pub_bytes = publisherMetrics_.bytesSent.load(std::memory_order_relaxed);
    
    std::cout << "Publisher:\n"
              << "  messages_sent=" << pub_sent << "\n"
              << "  bytes_sent=" << pub_bytes << "\n"
              << "  messages_dropped=" << pub_dropped << "\n";
    
    if (pub_dropped > 0) {
        double drop_pct = (100.0 * pub_dropped) / (pub_sent + pub_dropped);
        std::cout << "  DROP RATE: " << drop_pct << "%\n";
    }
    
    // Recovery server metrics
    auto rec_conn = recoveryServerMetrics_.connectionsAccepted.load(std::memory_order_relaxed);
    auto rec_msgs = recoveryServerMetrics_.messagesRecovered.load(std::memory_order_relaxed);
    
    std::cout << "RecoveryServer:\n"
              << "  connections_accepted=" << rec_conn << "\n"
              << "  messages_recovered=" << rec_msgs << "\n";
    
    std::cout << "===============================================\n\n";
}

} // namespace mdh
