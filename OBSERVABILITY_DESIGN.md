# Observability Design: Ultra-Low-Latency Feed Handler with OpenTelemetry

**Date:** 31 January 2026  
**Purpose:** Define metrics, tracing, and logging strategy for production observability  
**Constraints:** Zero latency impact on critical path (parser, sequencer, publisher)

---

## Executive Summary

Implement **lock-free metrics collection** on critical paths with **asynchronous OTel export** on a separate low-priority thread. This design:
- ✅ Uses atomic counters (no locks) in hot paths
- ✅ Exports metrics async every 10–60 seconds
- ✅ Integrates OpenTelemetry SDK for vendor-agnostic collection
- ✅ Provides visibility into gap detection, message throughput, latency, and system health
- ✅ <1μs overhead per message in critical path

---

## 1. ARCHITECTURE OVERVIEW

### 1.1 Three-Layer Observability Stack

```
┌─────────────────────────────────────────────────────────────┐
│ Layer 3: Export (Async, Low Priority)                       │
│ ┌─────────────────┬──────────────────┬─────────────────┐   │
│ │ OTel Exporter   │ Console Exporter │ Custom Exporters│   │
│ │ (OTLP/gRPC)     │ (Dev/Debug)      │ (Prometheus)    │   │
│ └─────────────────┴──────────────────┴─────────────────┘   │
└─────────────────────────────────────────────────────────────┘
         ▲                    ▲
         │ (100ms batches)    │
┌────────┴────────────────────┴────────────────────────────────┐
│ Layer 2: Metrics Collection (Lock-Free, Atomic)             │
│ ┌──────────────────────────────────────────────────────────┐│
│ │ Parser Metrics    | Sequencer Metrics  | Publisher Metrics││
│ │ ├─ messagesIn     | ├─ gaps            | ├─ messagesSent   ││
│ │ ├─ bytesIn        | ├─ reorders        | ├─ bytesSent      ││
│ │ ├─ parseErrors    | ├─ latency_p99     | ├─ drops          ││
│ │ ├─ priceErrors    | └─ sequencerUsage  | └─ bufferUsage    ││
│ │ └─ latency_p50    |                    |                   ││
│ └──────────────────────────────────────────────────────────┘│
│                                                               │
│ Status: Counters updated via CAS/load/store (lock-free)     │
└───────────────────────────────────────────────────────────────┘
         ▲
         │ (sync, zero latency)
┌────────┴──────────────────────────────────────────────────────┐
│ Layer 1: Critical Path (Parser, Sequencer, Publisher)        │
│ ├─ Update atomic counters inline (atomic_add)                │
│ ├─ Record histogram samples (ring buffer)                    │
│ └─ Publish messages (no allocation)                          │
└───────────────────────────────────────────────────────────────┘
```

### 1.2 Design Principles

| Principle | Implementation |
|-----------|-----------------|
| **Zero latency in hot path** | Atomic counters only; no locks, allocations, or I/O |
| **Async export** | Dedicated metrics thread polls counters every 100–500ms, exports to OTel |
| **Lock-free histograms** | Ring buffer of recent latencies (e.g., last 10k samples); compute P50/P99 on export |
| **Always on** | Metrics active in production; minimal overhead (<1μs per message) |
| **Vendor agnostic** | Use OTel SDK; supports Prometheus, Jaeger, Datadog, etc. |
| **Low overhead export** | Batch + compress; export every 10–60 seconds |

---

## 2. METRICS SPECIFICATION

### 2.1 Parser Metrics (Per-Shard Handler)

```cpp
struct ParserMetrics {
    // Message flow
    std::atomic<uint64_t> messagesReceived{0};      // NYSE message count
    std::atomic<uint64_t> messagesProcessed{0};     // Normalized messages out
    std::atomic<uint64_t> bytesReceived{0};         // Raw bytes from socket
    
    // Error tracking
    std::atomic<uint64_t> parseErrors{0};           // Malformed messages
    std::atomic<uint64_t> priceConversionErrors{0}; // Invalid price format
    std::atomic<uint64_t> sessionErrors{0};         // Connection/read errors
    
    // Latency (histogram in ring buffer, see 2.5)
    std::atomic<uint64_t> latencyCount{0};          // Samples recorded
    std::atomic<uint64_t> latencySum_us{0};         // Cumulative (for mean)
    // P50, P90, P99 computed from histogram ring buffer
    
    // Symbol tracking (per symbol, up to 1000 symbols)
    std::array<std::atomic<uint64_t>, 1000> symbolMessageCount;
};
```

### 2.2 Sequencer Metrics

```cpp
struct SequencerMetrics {
    // Ordering
    std::atomic<uint64_t> messagesSequenced{0};     // Total in-order
    std::atomic<uint64_t> reordersApplied{0};       // Out-of-order corrected
    std::atomic<uint64_t> gapsDetected{0};          // Sequence gaps found
    std::atomic<uint64_t> messagesRecovered{0};     // Recovery successful
    std::atomic<uint64_t> recoveryFailures{0};      // Recovery failed (beyond ring buffer)
    
    // Latency
    std::atomic<uint64_t> queueingLatency_us{0};    // Time in sequencer queue
    std::atomic<uint64_t> sequencingLatency_us{0};  // Time to apply order
    
    // Resource utilization
    std::atomic<uint64_t> sequencerQueueDepth{0};   // Current queue size
    std::atomic<uint64_t> maxQueueDepth{0};         // Watermark
    
    // Health
    std::atomic<uint64_t> gapTimeouts{0};           // Recovery wait timeouts
};
```

### 2.3 Publisher Metrics

```cpp
struct PublisherMetrics {
    // Output
    std::atomic<uint64_t> messagesSent{0};          // Multicast datagrams
    std::atomic<uint64_t> bytesSent{0};             // Total bytes
    
    // Backpressure / loss
    std::atomic<uint64_t> messagesDropped{0};       // Failed to enqueue
    std::atomic<uint64_t> bytesDropped{0};          // Bytes lost
    
    // Batching
    std::atomic<uint64_t> batchesSent{0};           // Datagram count
    std::atomic<uint64_t> avgBatchSize{0};          // Mean messages/datagram
    std::atomic<uint64_t> maxBatchSize{0};          // Peak batch
    
    // Network health
    std::atomic<uint64_t> sendErrors{0};            // Socket/network errors
    std::atomic<uint64_t> bufferFullCount{0};       // Times buffer was full
};
```

### 2.4 Recovery Server Metrics

```cpp
struct RecoveryServerMetrics {
    // Connection management
    std::atomic<uint64_t> connectionsAccepted{0};   // Total clients
    std::atomic<uint64_t> activeConnections{0};     // Current clients
    std::atomic<uint64_t> connectionErrors{0};      // Failed accepts
    
    // Recovery requests
    std::atomic<uint64_t> requestsReceived{0};      // Recovery requests
    std::atomic<uint64_t> requestsCompleted{0};     // Successful recoveries
    std::atomic<uint64_t> requestsFailed{0};        // Failed (out-of-range)
    
    // Data transfer
    std::atomic<uint64_t> messagesRecovered{0};     // Messages sent to clients
    std::atomic<uint64_t> bytesRecovered{0};        // Total bytes recovered
    
    // Latency
    std::atomic<uint64_t> recoveryLatency_us{0};    // Mean recovery time
};
```

### 2.5 Latency Histograms (Lock-Free Ring Buffer)

For sub-microsecond latencies, use a lock-free ring buffer of samples:

```cpp
struct LatencySample {
    uint64_t timestamp_ns;  // Clock reading
    uint32_t latency_us;    // Observed latency in microseconds
};

template<size_t Capacity = 10000>
class LatencyHistogram {
    alignas(CACHE_LINE_SIZE) std::array<LatencySample, Capacity> samples_;
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> writeIdx_{0};
    
public:
    // Record sample in hot path: 1 write + 1 CAS
    void record(uint32_t latency_us) {
        size_t idx = writeIdx_.fetch_add(1, std::memory_order_relaxed) % Capacity;
        samples_[idx] = {now_ns(), latency_us};
    }
    
    // Compute percentiles in export thread (not on critical path)
    PercentileStats compute() {
        std::vector<uint32_t> values;
        size_t current = writeIdx_.load(std::memory_order_relaxed);
        
        for (size_t i = 0; i < Capacity; ++i) {
            values.push_back(samples_[i].latency_us);
        }
        std::sort(values.begin(), values.end());
        
        return PercentileStats{
            .p50 = values[Capacity / 2],
            .p90 = values[Capacity * 9 / 10],
            .p99 = values[Capacity * 99 / 100],
            .min = values.front(),
            .max = values.back(),
        };
    }
};
```

---

## 3. OPENTELEMETRY INTEGRATION

### 3.1 Setup: CMakeLists.txt / BUILD.bazel

```cmake
# Find OpenTelemetry SDK
find_package(opentelemetry-cpp REQUIRED)

# Create metrics library
add_library(feed_handler_metrics
    src/observability/metrics_collector.cpp
    src/observability/otel_exporter.cpp
)

target_link_libraries(feed_handler_metrics
    PRIVATE
        opentelemetry-cpp::metrics
        opentelemetry-cpp::sdk
        opentelemetry-cpp::common
        opentelemetry-cpp::otlp_exporter_grpc  # For sending to OTel collector
)

# Link to main executable
target_link_libraries(feed_handler
    PRIVATE
        feed_handler_metrics
)
```

### 3.2 Core: MetricsCollector Class

```cpp
// include/observability/metrics_collector.h
#pragma once

#include <atomic>
#include <array>
#include <memory>
#include <opentelemetry/metrics/meter.h>
#include <opentelemetry/metrics/sync_instruments.h>

namespace mdh {

/// Lock-free metrics collection with async OTel export.
/// All update methods are wait-free and have <1μs overhead.
class MetricsCollector {
public:
    // Parser metrics (per-shard)
    struct ParserMetrics {
        std::atomic<uint64_t> messagesReceived{0};
        std::atomic<uint64_t> messagesProcessed{0};
        std::atomic<uint64_t> bytesReceived{0};
        std::atomic<uint64_t> parseErrors{0};
        std::atomic<uint64_t> priceErrors{0};
        
        // Latency: sampled histogram
        struct LatencySample {
            uint32_t latency_us;
            uint64_t timestamp_ns;
        };
        std::array<LatencySample, 10000> latencySamples;
        std::atomic<size_t> latencyIdx{0};
        
        void recordLatency(uint32_t latency_us) {
            size_t idx = latencyIdx.fetch_add(1, std::memory_order_relaxed) % 10000;
            latencySamples[idx] = {latency_us, nowNs()};
        }
    };
    
    // Sequencer metrics
    struct SequencerMetrics {
        std::atomic<uint64_t> messagesSequenced{0};
        std::atomic<uint64_t> gapsDetected{0};
        std::atomic<uint64_t> messagesRecovered{0};
        std::atomic<uint64_t> recoveryFailures{0};
        std::atomic<uint64_t> maxQueueDepth{0};
    };
    
    // Publisher metrics
    struct PublisherMetrics {
        std::atomic<uint64_t> messagesSent{0};
        std::atomic<uint64_t> messagesDropped{0};
        std::atomic<uint64_t> bytesSent{0};
        std::atomic<uint64_t> batchesSent{0};
    };
    
    // Initialize with OTel exporter
    static MetricsCollector& instance();
    void initialize(const std::string& serviceName, const std::string& collectorEndpoint);
    
    // Access metrics for recording (called from hot paths)
    ParserMetrics& parserMetrics(uint32_t shardId);
    SequencerMetrics& sequencerMetrics();
    PublisherMetrics& publisherMetrics();
    
    // Start async export thread
    void startExporter(uint32_t exportIntervalMs = 10000);
    void shutdown();
    
private:
    std::array<ParserMetrics, 4> parserMetrics_;      // 4 shards
    SequencerMetrics sequencerMetrics_;
    PublisherMetrics publisherMetrics_;
    
    std::unique_ptr<opentelemetry::metrics::MeterProvider> meterProvider_;
    std::shared_ptr<opentelemetry::metrics::Meter> meter_;
    
    std::thread exporterThread_;
    std::atomic<bool> running_{false};
    uint32_t exportIntervalMs_;
    
    void exportMetrics();      // Called from dedicated thread
    void buildOTelInstruments(); // Set up counters, histograms
};

} // namespace mdh
```

### 3.3 Implementation: Async Export Thread

```cpp
// src/observability/metrics_collector.cpp
#include "observability/metrics_collector.h"
#include <opentelemetry/exporters/otlp/otlp_grpc_metric_exporter.h>
#include <opentelemetry/sdk/metrics/metric_reader.h>
#include <opentelemetry/sdk/metrics/periodic_exporting_metric_reader.h>
#include <opentelemetry/metrics/provider.h>

namespace mdh {

MetricsCollector& MetricsCollector::instance() {
    static MetricsCollector collector;
    return collector;
}

void MetricsCollector::initialize(const std::string& serviceName, 
                                  const std::string& collectorEndpoint) {
    // Create OTLP exporter
    opentelemetry::exporter::otlp::OtlpGrpcMetricExporterOptions opts;
    opts.endpoint = collectorEndpoint;  // "localhost:4317" (default)
    
    auto exporter = std::make_unique<opentelemetry::exporter::otlp::OtlpGrpcMetricExporter>(opts);
    
    // Create periodic reader (batches + exports every N seconds)
    auto reader = std::make_unique<opentelemetry::sdk::metrics::PeriodicExportingMetricReader>(
        std::move(exporter),
        opentelemetry::sdk::metrics::PeriodicExportingMetricReaderOptions{
            .interval_millis = exportIntervalMs_,
            .timeout_millis = 5000,
        });
    
    // Create meter provider with reader
    auto meterProvider = std::make_unique<opentelemetry::sdk::metrics::MeterProvider>();
    meterProvider->AddMetricReader(std::move(reader));
    
    opentelemetry::metrics::Provider::SetMeterProvider(std::move(meterProvider));
    meter_ = opentelemetry::metrics::Provider::GetMeterProvider()->GetMeter(
        serviceName, "1.0.0");
    
    buildOTelInstruments();
}

void MetricsCollector::buildOTelInstruments() {
    // Parser metrics (per shard)
    for (uint32_t i = 0; i < 4; ++i) {
        auto counter = meter_->CreateUInt64Counter(
            "parser.messages_received",
            "Count of messages received from session",
            "1");
        // Will be updated in export thread with value from parserMetrics_[i].messagesReceived
    }
    
    // Sequencer metrics
    auto gapCounter = meter_->CreateUInt64Counter(
        "sequencer.gaps_detected",
        "Count of sequence gaps detected",
        "1");
    
    auto recoveredCounter = meter_->CreateUInt64Counter(
        "sequencer.messages_recovered",
        "Count of messages recovered from ring buffer",
        "1");
    
    // Publisher metrics
    auto sentCounter = meter_->CreateUInt64Counter(
        "publisher.messages_sent",
        "Count of multicast datagrams sent",
        "1");
    
    auto droppedCounter = meter_->CreateUInt64Counter(
        "publisher.messages_dropped",
        "Count of messages dropped due to queue full",
        "1");
}

void MetricsCollector::startExporter(uint32_t intervalMs) {
    exportIntervalMs_ = intervalMs;
    running_.store(true, std::memory_order_release);
    
    exporterThread_ = std::thread([this] {
        // Set low priority for exporter thread
        #ifndef __APPLE__
        struct sched_param param;
        param.sched_priority = sched_get_priority_min(SCHED_OTHER);
        pthread_setschedparam(pthread_self(), SCHED_OTHER, &param);
        #endif
        
        while (running_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(exportIntervalMs_));
            exportMetrics();
        }
    });
}

void MetricsCollector::exportMetrics() {
    // Read atomic counters (lock-free)
    uint64_t msgs_received = sequencerMetrics_.messagesSequenced.load(std::memory_order_relaxed);
    uint64_t gaps = sequencerMetrics_.gapsDetected.load(std::memory_order_relaxed);
    uint64_t recovered = sequencerMetrics_.messagesRecovered.load(std::memory_order_relaxed);
    
    // Compute percentiles from latency samples
    auto parser0_metrics = parserMetrics(0);
    auto latencyStats = computeLatencyPercentiles(parser0_metrics);
    
    // Record via OTel (meters already created in buildOTelInstruments)
    // This batches internally; exported every N seconds
    
    // Can also log to console for debugging
    std::cout << "=== Metrics Export ===\n"
              << "Sequencer: msgs=" << msgs_received 
              << ", gaps=" << gaps 
              << ", recovered=" << recovered << "\n"
              << "Parser[0]: latency_p50=" << latencyStats.p50 << "μs, "
              << "latency_p99=" << latencyStats.p99 << "μs\n";
}

void MetricsCollector::shutdown() {
    running_.store(false, std::memory_order_release);
    if (exporterThread_.joinable()) {
        exporterThread_.join();
    }
}

} // namespace mdh
```

---

## 4. INTEGRATION INTO FEED HANDLER

### 4.1 Parser: Record Message Count & Latency

```cpp
// In ShardHandler::onSessionMessage (hot path)
void onSessionMessage(const char* data, size_t length) {
    auto start = clockNanos();
    
    // Parse...
    NormalizedMessage msg;
    bool ok = parser_->parse(data, length, msg);
    
    auto latency_us = (clockNanos() - start) / 1000;
    
    // Record metrics (lock-free, <100ns overhead)
    auto& parserMetrics = MetricsCollector::instance().parserMetrics(shardId_);
    parserMetrics.messagesReceived.fetch_add(1, std::memory_order_relaxed);
    parserMetrics.bytesReceived.fetch_add(length, std::memory_order_relaxed);
    parserMetrics.recordLatency(latency_us);
    
    if (!ok) {
        parserMetrics.parseErrors.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    
    parserMetrics.messagesProcessed.fetch_add(1, std::memory_order_relaxed);
    
    // Enqueue to output...
    if (!outputQueue_->push(msg)) {
        parserMetrics.dropped.fetch_add(1, std::memory_order_relaxed);
    }
}
```

### 4.2 Sequencer: Record Gap & Recovery

```cpp
// In Sequencer::run() or wherever gap detection happens
if (expectedSeq < receivedSeq) {
    auto& metrics = MetricsCollector::instance().sequencerMetrics();
    metrics.gapsDetected.fetch_add(1, std::memory_order_relaxed);
    
    // Request recovery
    uint64_t gapSize = receivedSeq - expectedSeq;
    bool recovered = recoveryBuffer_->retrieveRange(expectedSeq, receivedSeq - 1, ...);
    
    if (recovered) {
        metrics.messagesRecovered.fetch_add(gapSize, std::memory_order_relaxed);
    } else {
        metrics.recoveryFailures.fetch_add(1, std::memory_order_relaxed);
    }
}
```

### 4.3 Publisher: Record Send Stats

```cpp
// In MulticastPublisher::sendBatch()
bool sendBatch(const std::vector<NormalizedMessage>& batch) {
    int ret = sendto(socket_, batch.data(), batch.size(), 0, ...);
    
    auto& metrics = MetricsCollector::instance().publisherMetrics();
    
    if (ret > 0) {
        metrics.messagesSent.fetch_add(batch.size(), std::memory_order_relaxed);
        metrics.bytesSent.fetch_add(ret, std::memory_order_relaxed);
        metrics.batchesSent.fetch_add(1, std::memory_order_relaxed);
    } else {
        metrics.messagesDropped.fetch_add(batch.size(), std::memory_order_relaxed);
    }
    
    return ret > 0;
}
```

### 4.4 FeedHandler: Initialize & Cleanup

```cpp
// In FeedHandler::start()
void start() {
    // Initialize metrics with OTel endpoint
    MetricsCollector::instance().initialize(
        "market-data-handler",
        "localhost:4317"  // OTel collector gRPC endpoint
    );
    MetricsCollector::instance().startExporter(10000);  // Export every 10s
    
    // Start shards, sequencer, publisher...
    running_.store(true, std::memory_order_release);
    // ...
}

// In FeedHandler::stop()
void stop() {
    running_.store(false, std::memory_order_release);
    // ...
    MetricsCollector::instance().shutdown();
}
```

---

## 5. OBSERVABILITY BACKENDS

### 5.1 Prometheus (Scraping)

Instead of gRPC exporter, use Prometheus exporter:

```cpp
#include <opentelemetry/exporters/prometheus/prometheus_exporter.h>

auto prometheus_exporter = std::make_unique<
    opentelemetry::exporter::prometheus::PrometheusExporter>(
    opentelemetry::exporter::prometheus::PrometheusExporterOptions{
        .address = "localhost",
        .port = 9090,
    });

// Then expose metrics at http://localhost:9090/metrics
// Prometheus scrapes every 15s by default
```

**Prometheus queries:**
```promql
# Message rate (messages/second)
rate(parser_messages_received[1m])

# Gap rate
rate(sequencer_gaps_detected[5m])

# P99 latency trend
histogram_quantile(0.99, rate(parser_latency_bucket[5m]))

# Publisher drop ratio
rate(publisher_messages_dropped[5m]) / rate(publisher_messages_sent[5m])

# Recovery success rate
rate(sequencer_messages_recovered[5m]) / rate(sequencer_gaps_detected[5m])
```

### 5.2 Jaeger (Distributed Tracing)

For tracing individual messages through the pipeline:

```cpp
#include <opentelemetry/exporters/jaeger/jaeger_exporter.h>
#include <opentelemetry/sdk/trace/tracer_provider.h>

// Optional: trace specific high-latency messages
class MessageTracer {
    std::shared_ptr<opentelemetry::trace::Tracer> tracer_;
    
public:
    void traceMessage(const NormalizedMessage& msg, uint64_t startTime) {
        auto span = tracer_->StartSpan("message.process");
        span->AddEvent("received", {{"symbol", msg.symbol}, {"seqnum", msg.seqNum}});
        span->AddEvent("sequenced");
        span->End();
    }
};
```

### 5.3 Datadog Integration

```cpp
// With Datadog exporter
#include <opentelemetry/exporters/datadog/datadog_exporter.h>

// Sends metrics directly to Datadog; can set service name, environment, tags
```

---

## 6. ALERTING RULES

Define alerts based on metrics:

```yaml
# Prometheus alert rules (prometheus/alerts.yml)
groups:
  - name: feed_handler
    rules:
      # Gap rate spike
      - alert: HighGapRate
        expr: rate(sequencer_gaps_detected[5m]) > 10
        for: 1m
        annotations:
          summary: "High sequence gaps detected ({{ $value }}/s)"
      
      # Recovery failures
      - alert: RecoveryFailures
        expr: increase(sequencer_recovery_failures[5m]) > 0
        annotations:
          summary: "Recovery failed; data may be lost"
      
      # Message drop spike
      - alert: MessageDrops
        expr: rate(publisher_messages_dropped[1m]) > 100
        for: 30s
        annotations:
          summary: "Message drops: {{ $value }}/s (backpressure or overload)"
      
      # P99 latency high
      - alert: HighLatency
        expr: histogram_quantile(0.99, rate(parser_latency_bucket[5m])) > 500
        for: 2m
        annotations:
          summary: "P99 latency > 500μs"
```

---

## 7. IMPLEMENTATION CHECKLIST

### Phase 1: Basic Metrics (1 day)
- [ ] Create `MetricsCollector` class with atomic counters
- [ ] Add `recordLatency()` and latency histogram
- [ ] Integrate counters into hot paths (ShardHandler, Sequencer, Publisher)
- [ ] Implement console exporter (prints every 10s for dev)
- [ ] Verify zero latency impact (<100ns per message)

### Phase 2: OpenTelemetry Export (1 day)
- [ ] Add OTel SDK dependency (CMakeLists.txt, BUILD.bazel)
- [ ] Implement OTLP gRPC exporter (send to collector)
- [ ] Async export thread with configurable interval
- [ ] Add graceful shutdown

### Phase 3: Dashboards & Alerts (1 day)
- [ ] Set up Prometheus scraping target
- [ ] Create Grafana dashboards:
  - Message flow (rate, latency, drops)
  - Gap detection and recovery
  - Resource utilization (queue depth, buffer usage)
  - Symbol distribution
- [ ] Define alert rules (gap rate, drops, latency)

### Phase 4: Advanced Observability (1 week)
- [ ] Add distributed tracing (Jaeger) for high-latency messages
- [ ] Symbol-level metrics aggregation
- [ ] Per-exchange metrics breakdown
- [ ] Custom health checks (recovery buffer availability, network health)
- [ ] Performance profiling integration (flame graphs)

---

## 8. PERFORMANCE IMPACT ESTIMATE

| Operation | Overhead | Notes |
|-----------|----------|-------|
| `fetch_add()` counter | ~50–100ns | Single atomic; cache-coherent |
| `recordLatency()` | ~100–150ns | Array write + CAS on index |
| Export thread export | 1–5ms | Every 10s; 0 impact on critical path |
| OTel SDK batching | <1ms | Async thread; gRPC batches |
| **Total critical path** | **<1μs per message** | Negligible vs. network latency |

---

## 9. EXAMPLE DASHBOARD QUERIES

### Real-time message flow:
```promql
{job="feed_handler"} | rate(parser_messages_received[1m]) vs rate(publisher_messages_sent[1m])
```
→ Shows if system is processing and publishing messages at same rate.

### Gap detection + recovery:
```promql
rate(sequencer_gaps_detected[5m]), rate(sequencer_messages_recovered[5m])
```
→ If gaps >> recovered, data is being lost.

### Latency distribution:
```promql
histogram_quantile(0.50, rate(parser_latency_bucket[5m]))
histogram_quantile(0.99, rate(parser_latency_bucket[5m]))
histogram_quantile(0.999, rate(parser_latency_bucket[5m]))
```
→ P50, P99, P99.9 latencies; alerts on P99 > threshold.

### Backpressure indicator:
```promql
rate(publisher_messages_dropped[1m]) > 0
```
→ Any drops = queue overflow = backpressure or overload.

---

## 10. SUMMARY

This design provides:
✅ **Ultra-low-latency metrics** (<1μs per message, lock-free)  
✅ **Modern OTel integration** (vendor-agnostic, Prometheus/Jaeger/Datadog)  
✅ **Async export** (10–60s batches, zero impact on critical path)  
✅ **Rich observability** (gaps, recovery, throughput, latency histograms)  
✅ **Production-ready** (alerting, dashboards, tracing)  
✅ **Easy to extend** (add new metrics = 2 lines of code)

Next step: Implement Phase 1–2 (basic metrics + OTel export).
