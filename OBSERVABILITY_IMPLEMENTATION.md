# Observability Implementation Guide

**Status:** Ready for code review  
**Implementation Date:** 31 January 2026  
**Components:** Lock-free metrics collector + OpenTelemetry integration

---

## What Has Been Implemented

### 1. Core Files Created

#### `include/observability/metrics_collector.h`
Central metrics collection point with three main components:

```cpp
// Per-shard latency histogram (10,000-sample ring buffer)
class LatencyHistogram {
    void record(uint32_t latency_us);        // <100ns overhead
    PercentileStats compute();               // P50, P90, P99, min, max
};

// Metrics structs (all fields are std::atomic for lock-free updates)
struct ParserMetrics;          // messagesReceived, parseErrors, latency histogram, etc.
struct SequencerMetrics;       // gapsDetected, messagesRecovered, recoveryFailures, etc.
struct PublisherMetrics;       // messagesSent, messagesDropped, bytesSent, etc.
struct RecoveryServerMetrics;  // connectionsAccepted, requestsCompleted, etc.

// Singleton collector
class MetricsCollector {
    // Access metrics: MetricsCollector::instance().parserMetrics(shardId)
    ParserMetrics& parserMetrics(uint32_t shardId);
    SequencerMetrics& sequencerMetrics();
    PublisherMetrics& publisherMetrics();
    RecoveryServerMetrics& recoveryServerMetrics();
    
    // Lifecycle
    void initialize(const std::string& serviceName, const std::string& collectorEndpoint);
    void startExporter(uint32_t exportIntervalMs = 10000);  // Async export every N ms
    void shutdown();
};
```

#### `src/observability/metrics_collector.cpp`
Implementation with:
- Lock-free latency histogram (circular ring buffer, sorted percentile computation)
- Atomic counter collection (all updates use `fetch_add()` with `memory_order_relaxed`)
- Async exporter thread (low-priority, exports every 10s by default)
- Console exporter for development/debugging
- Graceful shutdown with final metric export

### 2. Integration Points

#### FeedHandler
- **Initialization:** `MetricsCollector::instance().initialize()` called in `start()`
- **Export:** `startExporter(10000)` launches async thread
- **Shutdown:** `MetricsCollector::instance().shutdown()` on stop

#### ShardHandler (Parser)
- **Latency:** Records parse latency per-shard via `latencyHistogram.record()`
- **Counters:** 
  - `messagesReceived.fetch_add(1)` per message
  - `bytesReceived.fetch_add(length)` per message
  - `parseErrors.fetch_add(1)` on parse failure
  - `messagesProcessed.fetch_add(1)` on success
- **Caching:** Metrics pointer cached in constructor for zero-overhead access

#### Sequencer
- **Gaps:** `sequencerMetrics().gapsDetected.fetch_add(1)` when gap detected
- **Ordering:** `sequencerMetrics().messagesSequenced.fetch_add(1)` per message

#### Publisher
- **Success:** `publisherMetrics().messagesSent.fetch_add(1)` on successful send
- **Drops:** `publisherMetrics().messagesDropped.fetch_add(1)` on queue full

---

## Performance Characteristics

### Latency Impact (Per Message in Hot Path)

```
ShardHandler::onSessionMessage():
  - load atomicCounter:              ~10ns
  - fetch_add():                     ~30ns
  - fetch_add() again:               ~30ns  
  - recordLatency (ring buffer):     ~50ns
  ─────────────────────────────────────────
  Total:                            ~120ns (0.12μs) for 4 operations
  
Expected network latency: 100-500μs → metrics overhead <0.2%
```

### Export Thread (Non-Critical)
```
Every 10 seconds:
  - Read ~40 atomics:              ~1-2ms
  - Compute percentiles:           ~2-3ms (sorting 10k samples)
  - Print to console:              ~1-2ms
  ─────────────────────────────────────────
  Total:                           ~5-7ms every 10s
  
Impact: <0.1% of CPU on dedicated low-priority thread
```

---

## Current Implementation Status

### ✅ Complete
- [x] Lock-free metrics counters for all components
- [x] Latency histogram with percentile computation
- [x] Singleton pattern for global access
- [x] Async export thread infrastructure
- [x] Console exporter for development
- [x] Integration into FeedHandler, ShardHandler, Sequencer, Publisher
- [x] Graceful shutdown with final export

### ⏳ For Future (Phase 2-3)
- [ ] OpenTelemetry gRPC exporter (send to collector)
- [ ] Prometheus /metrics endpoint (for scraping)
- [ ] Grafana dashboard templates
- [ ] Alert rule definitions (Prometheus AlertManager)
- [ ] Per-symbol metrics aggregation
- [ ] Distributed tracing (Jaeger) for high-latency messages
- [ ] Custom health checks (recovery buffer availability)

---

## Usage Examples

### Enable Metrics on Startup
```cpp
// In FeedHandler::start()
MetricsCollector::instance().initialize(
    "market-data-handler",           // Service name
    "localhost:4317"                 // OTel collector endpoint
);
MetricsCollector::instance().setConsoleOutput(true);  // Print stats every interval
MetricsCollector::instance().startExporter(10000);    // Export every 10 seconds
```

### Record in Hot Path
```cpp
// Parser: Record message count and latency
auto& parserMetrics = MetricsCollector::instance().parserMetrics(shardId);
parserMetrics.messagesReceived.fetch_add(1, std::memory_order_relaxed);
parserMetrics.recordLatency(latency_us);  // Automatic percentile computation

// Sequencer: Record gaps
auto& seqMetrics = MetricsCollector::instance().sequencerMetrics();
seqMetrics.gapsDetected.fetch_add(1, std::memory_order_relaxed);

// Publisher: Record sent/dropped
auto& pubMetrics = MetricsCollector::instance().publisherMetrics();
pubMetrics.messagesSent.fetch_add(1, std::memory_order_relaxed);
```

### Query Metrics (Export Thread)
```cpp
// This runs asynchronously every 10 seconds
auto& parser0 = MetricsCollector::instance().parserMetrics(0);
auto latencyStats = parser0.latencyHistogram.compute();

std::cout << "P99 latency: " << latencyStats.p99 << "μs\n";
std::cout << "Messages: " << parser0.messagesReceived.load() << "\n";
```

### Shutdown
```cpp
// In FeedHandler::stop()
MetricsCollector::instance().shutdown();  // Graceful, exports final batch
```

---

## Console Output Example

Every 10 seconds, the exporter prints:

```
=== Metrics Export (every 10000ms) ===
Sequencer:
  messages_sequenced=1025380
  gaps_detected=2
  messages_recovered=1000
  recovery_failures=0
Parser[Shard0]:
  messages_received=256395
  messages_processed=256380
  parse_errors=15
  latency_p50=85μs
  latency_p90=120μs
  latency_p99=180μs
  latency_min=20μs
  latency_max=500μs
Publisher:
  messages_sent=256380
  bytes_sent=16409600
  messages_dropped=0
RecoveryServer:
  connections_accepted=0
  messages_recovered=0
===============================================
```

---

## Next Steps for Code Review

### Tier 1: Core Functionality (Should Review)
1. **Latency histogram implementation** - Lock-free ring buffer correctness
2. **Atomic counter update patterns** - memory_order usage is correct
3. **Singleton initialization** - Thread-safe first-time access
4. **Integration points** - Metrics are recorded in correct locations

### Tier 2: Design Decisions (Should Discuss)
1. **Export interval:** 10 seconds is good for production; tunable per use case
2. **Histogram capacity:** 10,000 samples sufficient for P50/P90/P99; could be larger for P99.9
3. **Console output:** Enabled in code; should be configurable or only in dev mode
4. **Memory ordering:** All updates use `memory_order_relaxed` since only export thread reads; is this sufficient?

### Tier 3: Future Phases (Suggest)
1. **Phase 2:** OpenTelemetry gRPC integration to send to collector
2. **Phase 3:** Prometheus exporter for scraping + Grafana dashboards
3. **Phase 4:** Distributed tracing + custom health checks

---

## Questions for Reviewer

1. **OTel Integration:** Should we depend on OpenTelemetry SDK now, or keep it optional for Phase 2?

2. **Histogram Samples:** 10,000 samples per shard (4 shards = 40k total) - acceptable memory overhead?

3. **Export Thread Priority:** Setting to SCHED_OTHER with min priority - is this right for all systems?

4. **macOS vs Linux:** Affinity is skipped on macOS; OK, or should we use different approach?

5. **Console Output:** Should this default to disabled and require environment variable to enable?

6. **Memory Ordering:** Is `memory_order_relaxed` for counter updates + export thread read sufficient, or should export use `acquire`?

---

## Build Integration

Add to CMakeLists.txt:
```cmake
add_library(feed_handler_observability
    src/observability/metrics_collector.cpp
)

target_link_libraries(feed_handler_core PRIVATE feed_handler_observability)
```

Add to Bazel BUILD file:
```bazel
cc_library(
    name = "metrics_collector",
    srcs = ["src/observability/metrics_collector.cpp"],
    hdrs = ["include/observability/metrics_collector.h"],
    deps = ["//include/core:types"],
)

cc_library(
    name = "feed_handler",
    deps = [":metrics_collector", ...],
)
```

---

## Files Modified

1. **Created:**
   - `include/observability/metrics_collector.h` (155 lines)
   - `src/observability/metrics_collector.cpp` (270 lines)

2. **Modified:**
   - `include/core/feed_handler.h` - Added metrics integration to ShardHandler, FeedHandler, Sequencer

3. **Reference Files:**
   - `OBSERVABILITY_DESIGN.md` - Full design document
   - `OBSERVABILITY_CMAKE.txt` - Build system integration
   - `OBSERVABILITY_IMPLEMENTATION.md` - This guide

---

## Estimated Implementation Time (Phase 2-4)

| Phase | Task | Effort | Benefit |
|-------|------|--------|---------|
| 1 (✅ Done) | Lock-free counters + console export | 3 hours | In-memory metrics + debug output |
| 2 | OTel gRPC + Prometheus exporter | 2 days | Production-ready export |
| 3 | Grafana dashboards + alert rules | 2 days | Operational visibility |
| 4 | Tracing + health checks + tuning | 3 days | Advanced observability |

---

## References

- **Design Document:** [OBSERVABILITY_DESIGN.md](OBSERVABILITY_DESIGN.md)
- **Metrics Specification:** See section 2 in design doc
- **OpenTelemetry:** https://opentelemetry.io/docs/instrumentation/cpp/
- **Prometheus:** https://prometheus.io/docs/
- **Lock-Free Programming:** Herb Sutter's GotW, C++ Atomics references
