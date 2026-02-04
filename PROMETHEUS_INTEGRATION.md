# Prometheus Integration Guide

Now that you have Prometheus `/metrics` endpoint integrated, here's how to wire it all together.

---

## Step 1: Update FeedHandler Initialization

**In your `main.cpp` or FeedHandler initialization:**

```cpp
#include "core/feed_handler.h"
#include "observability/metrics_collector.h"

// In your main() or init function:
void initializeHandler() {
    // Create handler
    FeedConfig config{};
    config.numShards = 4;
    // ... other config ...
    
    FeedHandler handler(config);
    
    // Initialize metrics with Prometheus export on port 9090
    MetricsCollector::instance().initialize(
        "market-data-handler",
        "localhost:4317",  // OTel collector (Phase 2)
        config.numShards
    );
    
    // **NEW:** Enable Prometheus /metrics endpoint
    MetricsCollector::instance().initializePrometheus(9090);
    
    // Start async exporter (every 10 seconds)
    MetricsCollector::instance().startExporter(10000);
    
    // Start feed handler
    handler.start();
    
    // ... run handler ...
    
    // Cleanup
    MetricsCollector::instance().shutdown();
}
```

---

## Step 2: Test Metrics Endpoint

### Direct Request (CLI):

```bash
# From your terminal, test the /metrics endpoint
curl http://localhost:9090/metrics

# You should see Prometheus format output like:
# HELP mdh_parser_messages_received NYSE messages received
# TYPE mdh_parser_messages_received counter
# mdh_parser_messages_received 12345
```

### Or with watch for real-time updates:

```bash
# Watch metrics update every second
watch -n 1 'curl -s http://localhost:9090/metrics | tail -20'
```

---

## Step 3: Configure Prometheus Scraper

**Your existing `config/prometheus.yml` already has:**

```yaml
scrape_configs:
  - job_name: 'feed-handler'
    static_configs:
      - targets: ['localhost:9090']
    scrape_interval: 5s
```

**On macOS/Docker, if you're running Prometheus in Docker:**

```yaml
# Use host.docker.internal to reach host machine
- job_name: 'feed-handler'
  static_configs:
    - targets: ['host.docker.internal:9090']  # ← macOS/Windows Docker
```

**On Linux Docker:**

```yaml
- job_name: 'feed-handler'
  static_configs:
    - targets: ['172.17.0.1:9090']  # ← Linux Docker bridge network
```

---

## Step 4: Start the Full Stack

```bash
# Terminal 1: Build and run feed handler
cd /Users/monicay/filter
bazel build //src:main
./bazel-bin/src/main

# Terminal 2: Start Docker containers
docker-compose up -d

# Verify Prometheus scraped your handler
open http://localhost:9090/targets  # Should show "UP"

# View Grafana dashboard
open http://localhost:3000
# Login: admin / admin
```

---

## Step 5: Example Prometheus Queries

Once your metrics are flowing, you can query them from Prometheus:

### Throughput (messages/second)
```promql
rate(mdh_publisher_messages_sent[1m])
```

### Drop Rate (percentage)
```promql
mdh_publisher_drop_rate
```

### 99th Percentile Latency
```promql
mdh_parser_latency_p99_us
```

### Total Messages Sent
```promql
mdh_publisher_messages_sent
```

### Gap Detection Rate
```promql
rate(mdh_sequencer_gaps_detected[1m])
```

### Recovery Success (%)
```promql
(mdh_sequencer_messages_recovered / mdh_sequencer_gaps_detected) * 100
```

---

## Step 6: Grafana Dashboard

The dashboard you created (`config/grafana/provisioning/dashboards/market-data.json`) will automatically load.

### Key Panels:

1. **Message Throughput** (top left)
   - Shows messages sent vs dropped per second
   - Query: `rate(mdh_publisher_messages_sent[1m])`

2. **Latency Percentiles** (top right)
   - P50, P90, P99 latencies
   - Query: `mdh_parser_latency_p99_us`

3. **Drop Rate %** (bottom left)
   - Visual gauge showing drop percentage
   - Query: `mdh_publisher_drop_rate`

4. **Gap Detection** (bottom middle)
   - Gaps detected per second
   - Query: `rate(mdh_sequencer_gaps_detected[1m])`

5. **Recovery Success %** (bottom right)
   - Recovery effectiveness
   - Query: `(mdh_sequencer_messages_recovered / mdh_sequencer_gaps_detected) * 100`

---

## Step 7: Set Up Alerts (Optional)

**Create `config/prometheus_alerts.yml`:**

```yaml
groups:
  - name: market_data_alerts
    interval: 30s
    rules:
      - alert: HighLatency
        expr: mdh_parser_latency_p99_us > 200
        for: 1m
        labels:
          severity: warning
        annotations:
          summary: "P99 latency > 200μs"
          description: "{{ $value }}μs"

      - alert: MessageDrops
        expr: rate(mdh_publisher_messages_dropped[1m]) > 0
        for: 30s
        labels:
          severity: critical
        annotations:
          summary: "Messages being dropped"
          description: "{{ $value }} msgs/sec"

      - alert: RecoveryFailures
        expr: mdh_sequencer_recovery_failures > 0
        for: 1m
        labels:
          severity: warning
        annotations:
          summary: "Recovery server failures detected"
          description: "{{ $value }} failures"

      - alert: GapSpike
        expr: rate(mdh_sequencer_gaps_detected[1m]) > 10
        for: 30s
        labels:
          severity: warning
        annotations:
          summary: "Unusual number of gaps detected"
          description: "{{ $value }} gaps/sec"
```

**Add to `prometheus.yml`:**

```yaml
rule_files:
  - '/etc/prometheus/alerts.yml'

alerting:
  alertmanagers:
    - static_configs:
        - targets: ['localhost:9093']
```

---

## Step 8: Verify Everything Works

```bash
# 1. Check feed handler is exposing metrics
curl http://localhost:9090/metrics | head -20

# 2. Check Prometheus can scrape it
open http://localhost:9090/targets
# Should show: feed-handler → UP

# 3. Check you can query metrics
open http://localhost:9090/graph
# Try: mdh_publisher_messages_sent

# 4. Check Grafana sees data
open http://localhost:3000
# Should see dashboard with live data
```

---

## Metrics Available

### Parser Metrics (Per-Shard)
- `mdh_parser_messages_received` - Total messages from NYSE
- `mdh_parser_bytes_received` - Raw bytes
- `mdh_parser_messages_processed` - Normalized messages
- `mdh_parser_errors` - Parse errors
- `mdh_parser_latency_p50_us` - P50 latency
- `mdh_parser_latency_p90_us` - P90 latency
- `mdh_parser_latency_p99_us` - P99 latency

### Sequencer Metrics
- `mdh_sequencer_messages_sequenced` - In-order count
- `mdh_sequencer_gaps_detected` - Sequence gaps
- `mdh_sequencer_messages_recovered` - Recovery success
- `mdh_sequencer_recovery_failures` - Recovery failures
- `mdh_sequencer_reorders_applied` - Out-of-order corrections

### Publisher Metrics
- `mdh_publisher_messages_sent` - Total multicast packets
- `mdh_publisher_bytes_sent` - Total bytes sent
- `mdh_publisher_messages_dropped` - Dropped messages
- `mdh_publisher_drop_rate` - Drop percentage
- `mdh_publisher_send_errors` - Network errors

### Recovery Server Metrics
- `mdh_recovery_connections_accepted` - Total connections
- `mdh_recovery_active_connections` - Current connections
- `mdh_recovery_messages_recovered` - Recovery messages sent
- `mdh_recovery_requests_completed` - Successful requests
- `mdh_recovery_requests_failed` - Failed requests

---

## Troubleshooting

### Prometheus Shows "DOWN" for Feed Handler

**Problem:** Prometheus can't reach your feed handler

**Solution:**
```bash
# 1. Verify handler is running on port 9090
lsof -i :9090

# 2. Test directly
curl http://localhost:9090/metrics

# 3. Check if using Docker - use host.docker.internal
# Edit prometheus.yml:
targets: ['host.docker.internal:9090']

# 4. Restart Prometheus
docker-compose restart prometheus
```

### No Data in Grafana

**Problem:** Grafana can query Prometheus but sees no data

**Solution:**
```bash
# 1. Check Prometheus stored data
open http://localhost:9090/graph
# Type: mdh_publisher_messages_sent
# Should show results

# 2. Check data source in Grafana
# Settings → Data Sources → Prometheus
# URL should be: http://prometheus:9090 (in Docker)

# 3. Check scrape interval hasn't caused data to expire
# Default retention: 15 days
# If handler just started, data is fresh
```

### High CPU from Exporter Thread

**Problem:** Exporter thread taking too much CPU

**Solution:**
```cpp
// Increase export interval (default: 10 seconds)
MetricsCollector::instance().startExporter(30000);  // 30 seconds

// Or disable console output
MetricsCollector::instance().setConsoleOutput(false);
```

---

## Next Steps (Phase 2)

1. **OpenTelemetry Integration**
   - Replace Prometheus export with OTel gRPC
   - Send to Jaeger for distributed tracing

2. **Alert Rules**
   - Add AlertManager for alert routing
   - Send to Slack/PagerDuty

3. **Custom Dashboards**
   - React/Vue dashboard with WebSocket streaming
   - Real-time market data visualization

4. **Performance Tuning**
   - Per-shard latency histograms (labeled metrics)
   - Symbol-level metrics
   - Compression for high-throughput scenarios

---

## Quick Start Commands

```bash
# Build everything
cd /Users/monicay/filter && bazel build //...

# Start handler (exposes /metrics on 9090)
./bazel-bin/src/main &

# Start monitoring stack
docker-compose up -d

# View metrics
curl http://localhost:9090/metrics

# Open dashboards
open http://localhost:9090       # Prometheus
open http://localhost:3000       # Grafana

# Check scrape status
open http://localhost:9090/targets

# Query metrics (CLI)
curl 'http://localhost:9090/api/v1/query?query=mdh_publisher_messages_sent'
```

**Time to first metrics:** ~5 minutes  
**Time to full observability:** ~30 minutes with alerts
