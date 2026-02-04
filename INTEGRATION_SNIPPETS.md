# Quick Integration Snippets

Ready-to-use code examples for dashboard integration.

---

## 1. Initialize Metrics in main.cpp

```cpp
#include "core/feed_handler.h"
#include "observability/metrics_collector.h"
#include <iostream>

int main() {
    try {
        // Load config
        FeedConfig config{};
        config.numShards = 4;
        config.mcastAddr = "239.255.0.1";
        config.mcastPort = 30001;
        config.recoveryPort = 30002;
        
        // Initialize metrics with Prometheus export
        auto& collector = MetricsCollector::instance();
        collector.initialize(
            "market-data-handler",      // Service name
            "localhost:4317",            // OTel endpoint (for Phase 2)
            config.numShards             // Shard count
        );
        
        // Start Prometheus /metrics endpoint on port 9090
        collector.initializePrometheus(9090);
        std::cout << "[Main] Prometheus metrics available at http://localhost:9090/metrics\n";
        
        // Start async exporter thread (every 10 seconds)
        collector.startExporter(10000);
        
        // Enable console debug output (optional)
        // collector.setConsoleOutput(true);
        
        // Create and start feed handler
        FeedHandler handler(config);
        handler.start();
        
        // Run forever
        std::cout << "[Main] Feed handler running. Press Ctrl+C to stop.\n";
        pause();
        
        // Cleanup
        handler.stop();
        collector.shutdown();
        
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[Main] ERROR: " << e.what() << "\n";
        return 1;
    }
}
```

---

## 2. Add Optional: Conditional Debug Output

```cpp
// In initialization code:
if (getenv("MDH_DEBUG_METRICS")) {
    MetricsCollector::instance().setConsoleOutput(true);
}

// Run with: MDH_DEBUG_METRICS=1 ./mdh
```

---

## 3. Manual Metric Export (for testing)

```cpp
// Export metrics on-demand
MetricsCollector::instance().exportNow();

// Or print to console
MetricsCollector::instance().setConsoleOutput(true);
MetricsCollector::instance().exportMetrics();
```

---

## 4. Access Metrics Programmatically

```cpp
// Get specific metrics for your own use
auto& parser = MetricsCollector::instance().parserMetrics(0);
auto& sequencer = MetricsCollector::instance().sequencerMetrics();
auto& publisher = MetricsCollector::instance().publisherMetrics();

// Read atomic values
uint64_t msgs_received = parser.messagesReceived.load(std::memory_order_relaxed);
uint64_t bytes_sent = publisher.bytesSent.load(std::memory_order_relaxed);

// Get latency stats
auto latency_stats = parser.latencyHistogram.compute();
std::cout << "P99 latency: " << latency_stats.p99 << " μs\n";
```

---

## 5. Verify Metrics via curl

```bash
# Get all metrics in Prometheus format
curl http://localhost:9090/metrics

# Count metrics
curl http://localhost:9090/metrics | grep "^mdh_" | wc -l

# Get specific metric
curl http://localhost:9090/metrics | grep "mdh_publisher_messages_sent"

# Watch in real-time (updates every second)
watch -n 1 'curl -s http://localhost:9090/metrics | grep "mdh_" | head -20'
```

---

## 6. Prometheus Query Examples

```promql
# Current message rate (messages per second)
rate(mdh_publisher_messages_sent[1m])

# Total messages sent
mdh_publisher_messages_sent

# Drop rate percentage
mdh_publisher_drop_rate

# 99th percentile latency in microseconds
mdh_parser_latency_p99_us

# Gap detection rate (gaps per second)
rate(mdh_sequencer_gaps_detected[1m])

# Recovery success ratio
(mdh_sequencer_messages_recovered / mdh_sequencer_gaps_detected)

# Total bytes sent (MB)
mdh_publisher_bytes_sent / 1024 / 1024

# CPU-like graph: messages over last hour
increase(mdh_publisher_messages_sent[1h])

# Find spikes: latency percentile changes
rate(mdh_parser_latency_p99_us[5m])

# All metrics for debugging
{__name__=~"mdh_.*"}
```

---

## 7. Grafana Dashboard Variables

Add to dashboard for dynamic queries:

```json
{
  "templating": {
    "list": [
      {
        "name": "job",
        "label": "Job",
        "type": "query",
        "query": "label_values(mdh_publisher_messages_sent, job)",
        "current": { "text": "feed-handler", "value": "feed-handler" }
      },
      {
        "name": "interval",
        "label": "Time Range",
        "type": "interval",
        "options": ["1m", "5m", "15m", "1h"],
        "current": { "text": "5m", "value": "5m" }
      }
    ]
  }
}
```

---

## 8. Docker Run: Handler + Prometheus + Grafana

```bash
#!/bin/bash
set -e

# Build handler
cd /Users/monicay/filter
bazel build //src:mdh

# Start handler in background
echo "Starting feed handler..."
timeout 300 ./bazel-bin/src/mdh &
HANDLER_PID=$!

# Give handler time to start
sleep 2

# Start monitoring stack
echo "Starting Prometheus + Grafana..."
docker-compose up -d

# Wait a bit for Prometheus to scrape
sleep 5

# Open dashboards
echo "Opening dashboards..."
open http://localhost:9090/targets   # Prometheus targets
open http://localhost:9090/graph     # Prometheus query UI
open http://localhost:3000           # Grafana

# Keep handler running
wait $HANDLER_PID

# Cleanup
docker-compose down
```

---

## 9. Alert Rules: prometheus_alerts.yml

```yaml
groups:
  - name: market_data
    interval: 30s
    rules:
      # Latency alerts
      - alert: HighP99Latency
        expr: mdh_parser_latency_p99_us > 200
        for: 1m
        labels:
          severity: warning
        annotations:
          summary: "P99 latency > 200μs"
          description: "Current P99: {{ $value }}μs"

      # Drop alerts (critical!)
      - alert: MessageDropsDetected
        expr: rate(mdh_publisher_messages_dropped[1m]) > 0
        for: 30s
        labels:
          severity: critical
        annotations:
          summary: "Messages being dropped!"
          description: "Drop rate: {{ $value }} msgs/sec"

      # Recovery issues
      - alert: RecoveryFailures
        expr: increase(mdh_sequencer_recovery_failures[5m]) > 0
        labels:
          severity: warning
        annotations:
          summary: "Recovery failures detected"
          description: "{{ $value }} failures in last 5 minutes"

      # Gap spikes
      - alert: UnusualGapRate
        expr: rate(mdh_sequencer_gaps_detected[1m]) > 10
        for: 1m
        labels:
          severity: warning
        annotations:
          summary: "Unusual number of gaps"
          description: "{{ $value }} gaps/sec"

      # Recovery lag
      - alert: RecoveryLag
        expr: mdh_sequencer_gaps_detected - mdh_sequencer_messages_recovered > 100
        for: 2m
        labels:
          severity: warning
        annotations:
          summary: "Recovery lagging behind gaps"
          description: "{{ $value }} unreovered gaps"
```

---

## 10. Command Line: One-Liner Monitoring

```bash
# Terminal: Watch key metrics update
while true; do
  clear
  echo "=== Market Data Handler Metrics ==="
  curl -s http://localhost:9090/metrics | grep -E "^mdh_(publisher_messages_sent|publisher_messages_dropped|sequencer_gaps_detected|parser_latency_p99)" | awk '{print $1 " = " $2}'
  sleep 2
done
```

---

## 11. Python: Query Prometheus API

```python
import requests
import json

# Query Prometheus API
prometheus_url = "http://localhost:9090"

def query_metric(metric_name):
    url = f"{prometheus_url}/api/v1/query"
    params = {"query": metric_name}
    response = requests.get(url, params=params)
    return response.json()

# Examples
if __name__ == "__main__":
    # Current message rate
    result = query_metric("rate(mdh_publisher_messages_sent[1m])")
    print(f"Message rate: {result['data']['result'][0]['value']}")
    
    # Current latency
    result = query_metric("mdh_parser_latency_p99_us")
    print(f"P99 latency: {result['data']['result'][0]['value']} μs")
    
    # Drop rate
    result = query_metric("mdh_publisher_drop_rate")
    print(f"Drop rate: {result['data']['result'][0]['value']}%")
```

---

## 12. Health Check Endpoint

```cpp
// Add to feed handler for healthchecks
bool healthCheck() {
    auto& metrics = MetricsCollector::instance();
    auto pub = metrics.publisherMetrics();
    
    // Check no drops
    if (pub.messagesDropped.load(std::memory_order_relaxed) > 0) {
        return false;  // UNHEALTHY: Messages being dropped
    }
    
    // Check latency reasonable
    auto latency = metrics.parserMetrics(0).latencyHistogram.compute();
    if (latency.p99 > 1000) {
        return false;  // UNHEALTHY: Latency too high
    }
    
    return true;  // HEALTHY
}

// Use in main:
if (healthCheck()) {
    std::cout << "Health: OK\n";
} else {
    std::cout << "Health: DEGRADED\n";
}
```

---

## 13. Structured Logging with Metrics

```cpp
#include <iostream>
#include <iomanip>
#include <chrono>

void logMetrics(const std::string& context) {
    auto& collector = MetricsCollector::instance();
    auto now = std::chrono::system_clock::now();
    auto timestamp = std::chrono::system_clock::to_time_t(now);
    
    auto& parser = collector.parserMetrics(0);
    auto& publisher = collector.publisherMetrics();
    auto latency = parser.latencyHistogram.compute();
    
    std::cout << std::put_time(std::localtime(&timestamp), "%H:%M:%S")
              << " [" << context << "]"
              << " msgs=" << publisher.messagesSent.load(std::memory_order_relaxed)
              << " drops=" << publisher.messagesDropped.load(std::memory_order_relaxed)
              << " p99=" << latency.p99 << "μs"
              << "\n";
}

// Usage:
logMetrics("startup");
// ... run ...
logMetrics("steady-state");
```

---

## 14. Conditional Alert Notification

```cpp
#include <iostream>

void checkAndAlert() {
    auto& metrics = MetricsCollector::instance();
    auto pub = metrics.publisherMetrics();
    auto latency = metrics.parserMetrics(0).latencyHistogram.compute();
    
    // High latency alert
    if (latency.p99 > 200) {
        std::cerr << "⚠️  ALERT: P99 latency " << latency.p99 << "μs > 200μs threshold\n";
        // Could call webhook, send email, etc.
    }
    
    // Drop alert (most critical)
    if (pub.messagesDropped.load(std::memory_order_relaxed) > 0) {
        std::cerr << "🚨 CRITICAL: Messages being dropped!\n";
        // Trigger incident response
    }
}
```

---

## 15. Test: Verify Prometheus Format

```bash
# Verify output is valid Prometheus format
curl -s http://localhost:9090/metrics | \
  awk '
  /^#/ { next }  # Skip comments
  /^$/ { next }  # Skip empty lines
  { 
    if ($1 ~ /^mdh_/ && $2 ~ /^[0-9]/ || $2 ~ /^[0-9.e+-]/) print "✓ " $0
    else print "✗ INVALID: " $0
  }
'

# Count metrics
echo "Total metrics: $(curl -s http://localhost:9090/metrics | grep -c '^mdh_')"
```

---

**Pro Tips:**
- Use `rate()` for counters over 1-5 minute windows
- Use gauges for instantaneous values (latency, connections)
- Set Grafana refresh to 10s or 30s (match export interval)
- Use `increase()` to see totals over time periods
- Set appropriate alert thresholds based on your SLA

Ready to deploy! 🚀
