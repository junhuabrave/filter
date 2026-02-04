# Metrics Dashboard Integration Guide

**Date:** 31 January 2026  
**Purpose:** Connect observability metrics to frontend/dashboard  
**Scope:** Prometheus, Grafana, WebSocket, and custom options

---

## Architecture Overview

```
┌──────────────────────────────┐
│   Feed Handler (Metrics)     │
│  ├─ ParserMetrics (per shard)│
│  ├─ SequencerMetrics         │
│  ├─ PublisherMetrics         │
│  └─ RecoveryServerMetrics    │
└────────────┬─────────────────┘
             │
    ┌────────┴────────┬──────────────────┐
    │                 │                  │
    ▼                 ▼                  ▼
[Export 1]      [Export 2]          [Export 3]
Prometheus      OpenTelemetry      WebSocket Server
(/metrics)      (gRPC to Collector) (Real-time)
    │                 │                  │
    └────────┬────────┴──────────────────┘
             │
    ┌────────▼──────────────────┐
    │   Visualization Layer     │
    ├─ Grafana Dashboard        │
    ├─ Web UI (React/Vue)       │
    └─ Custom Frontend          │
```

---

## Option 1: Prometheus + Grafana (Recommended for Production)

### 1.1 Prometheus Exporter Integration

**Add to metrics_collector.h:**

```cpp
// include/observability/metrics_collector.h

#include <opentelemetry/exporters/prometheus/prometheus_exporter.h>
#include <opentelemetry/sdk/metrics/metric_reader.h>

class MetricsCollector {
    // ... existing code ...
    
    void initializePrometheus(uint16_t port = 9090);
    
private:
    std::unique_ptr<opentelemetry::exporter::prometheus::PrometheusExporter> prometheusExporter_;
};
```

**Implement in metrics_collector.cpp:**

```cpp
void MetricsCollector::initializePrometheus(uint16_t port) {
    using namespace opentelemetry::exporter::prometheus;
    
    PrometheusExporterOptions opts;
    opts.address = "0.0.0.0";
    opts.port = port;
    
    prometheusExporter_ = std::make_unique<PrometheusExporter>(opts);
    
    // Register metrics with Prometheus
    auto meterProvider = std::make_unique<opentelemetry::sdk::metrics::MeterProvider>();
    meterProvider->AddMetricReader(
        std::make_unique<opentelemetry::sdk::metrics::PeriodicExportingMetricReader>(
            std::move(prometheusExporter_),
            opentelemetry::sdk::metrics::PeriodicExportingMetricReaderOptions{
                .interval_millis = 10000,  // 10s batches
            }));
    
    std::cout << "[Metrics] Prometheus exporter listening on http://0.0.0.0:" << port << "/metrics\n";
}
```

**Usage in FeedHandler:**

```cpp
void FeedHandler::start() {
    MetricsCollector::instance().initialize("market-data-handler", "localhost:4317", config_.numShards);
    MetricsCollector::instance().initializePrometheus(9090);  // Expose on :9090
    MetricsCollector::instance().startExporter(10000);
    // ... rest of initialization
}
```

### 1.2 Prometheus Scrape Configuration

**prometheus/prometheus.yml:**

```yaml
global:
  scrape_interval: 15s      # Scrape every 15 seconds
  evaluation_interval: 15s
  external_labels:
    cluster: 'production'
    service: 'market-data'

scrape_configs:
  - job_name: 'feed-handler'
    static_configs:
      - targets: ['localhost:9090']
    metrics_path: '/metrics'
    scrape_interval: 5s      # Fast scrape for low-latency metrics
    scrape_timeout: 3s
    
    # Relabel to add custom labels
    metric_relabel_configs:
      - source_labels: [__name__]
        regex: '(parser|sequencer|publisher|recovery)_.*'
        action: keep  # Keep only our metrics
```

### 1.3 Grafana Dashboard Queries

**Create in Grafana UI or dashboard JSON:**

```json
{
  "dashboard": {
    "title": "Market Data Handler Metrics",
    "panels": [
      {
        "title": "Message Throughput (msgs/sec)",
        "targets": [
          {
            "expr": "rate(publisher_messages_sent[1m])",
            "legendFormat": "Sent/sec"
          },
          {
            "expr": "rate(publisher_messages_dropped[1m])",
            "legendFormat": "Dropped/sec"
          }
        ]
      },
      {
        "title": "P99 Latency (μs)",
        "targets": [
          {
            "expr": "histogram_quantile(0.99, rate(parser_latency_bucket[5m]))",
            "legendFormat": "P99"
          },
          {
            "expr": "histogram_quantile(0.90, rate(parser_latency_bucket[5m]))",
            "legendFormat": "P90"
          }
        ]
      },
      {
        "title": "Gap Detection Rate",
        "targets": [
          {
            "expr": "rate(sequencer_gaps_detected[5m])",
            "legendFormat": "Gaps/sec"
          }
        ]
      },
      {
        "title": "Recovery Success Rate (%)",
        "targets": [
          {
            "expr": "(rate(sequencer_messages_recovered[5m]) / (rate(sequencer_gaps_detected[5m]) + 1)) * 100",
            "legendFormat": "Success %"
          }
        ]
      },
      {
        "title": "Drop Rate (%)",
        "targets": [
          {
            "expr": "(rate(publisher_messages_dropped[1m]) / (rate(publisher_messages_sent[1m]) + rate(publisher_messages_dropped[1m]))) * 100",
            "legendFormat": "Drop %"
          }
        ]
      }
    ]
  }
}
```

### 1.4 Prometheus Alerting Rules

**prometheus/alert_rules.yml:**

```yaml
groups:
  - name: market_data_handler
    interval: 30s
    rules:
      - alert: HighMessageDropRate
        expr: (rate(publisher_messages_dropped[1m]) / (rate(publisher_messages_sent[1m]) + rate(publisher_messages_dropped[1m])) * 100) > 0.1
        for: 1m
        annotations:
          summary: "Message drop rate exceeded 0.1%"
          
      - alert: HighLatencyP99
        expr: histogram_quantile(0.99, rate(parser_latency_bucket[5m])) > 500
        for: 2m
        annotations:
          summary: "P99 latency > 500μs"
          
      - alert: HighGapRate
        expr: rate(sequencer_gaps_detected[5m]) > 5
        for: 1m
        annotations:
          summary: "Sequence gap rate > 5 per second"
          
      - alert: RecoveryFailures
        expr: increase(sequencer_recovery_failures[5m]) > 0
        for: 30s
        annotations:
          summary: "Recovery failures detected"
```

---

## Option 2: OpenTelemetry + Jaeger (For Distributed Tracing)

### 2.1 Setup OTEL Collector

**docker-compose.yml:**

```yaml
version: '3'
services:
  otel-collector:
    image: otel/opentelemetry-collector-contrib:latest
    ports:
      - "4317:4317"    # OTLP gRPC
      - "4318:4318"    # OTLP HTTP
      - "13133:13133"  # Health check
    volumes:
      - ./otel-collector-config.yaml:/etc/otel-collector-config.yaml
    command: ["--config=/etc/otel-collector-config.yaml"]
    
  jaeger:
    image: jaegertracing/all-in-one:latest
    ports:
      - "16686:16686"  # Web UI (http://localhost:16686)
    environment:
      - COLLECTOR_OTLP_ENABLED=true
      
  prometheus:
    image: prom/prometheus:latest
    ports:
      - "9090:9090"    # Web UI (http://localhost:9090)
    volumes:
      - ./prometheus.yml:/etc/prometheus/prometheus.yml
```

**otel-collector-config.yaml:**

```yaml
receivers:
  otlp:
    protocols:
      grpc:
        endpoint: 0.0.0.0:4317
      http:
        endpoint: 0.0.0.0:4318

processors:
  batch:
    timeout: 10s
    send_batch_size: 1024

exporters:
  jaeger:
    endpoint: jaeger:14250
  prometheus:
    endpoint: "0.0.0.0:8889"

service:
  pipelines:
    traces:
      receivers: [otlp]
      processors: [batch]
      exporters: [jaeger]
    metrics:
      receivers: [otlp]
      processors: [batch]
      exporters: [prometheus]
```

### 2.2 OTEL Integration Code

**In metrics_collector.cpp:**

```cpp
#include <opentelemetry/exporters/otlp/otlp_grpc_metric_exporter.h>
#include <opentelemetry/sdk/metrics/meter_provider.h>

void MetricsCollector::initializeOTEL(const std::string& collectorEndpoint) {
    using namespace opentelemetry::exporter::otlp;
    
    OtlpGrpcMetricExporterOptions opts;
    opts.endpoint = collectorEndpoint;  // "localhost:4317"
    
    auto exporter = std::make_unique<OtlpGrpcMetricExporter>(opts);
    
    auto meterProvider = std::make_unique<opentelemetry::sdk::metrics::MeterProvider>();
    meterProvider->AddMetricReader(
        std::make_unique<opentelemetry::sdk::metrics::PeriodicExportingMetricReader>(
            std::move(exporter),
            opentelemetry::sdk::metrics::PeriodicExportingMetricReaderOptions{
                .interval_millis = 10000,
            }));
    
    opentelemetry::metrics::Provider::SetMeterProvider(std::move(meterProvider));
    std::cout << "[Metrics] OTEL Collector: " << collectorEndpoint << "\n";
}
```

---

## Option 3: WebSocket Real-Time Dashboard

### 3.1 WebSocket Server

**include/observability/metrics_websocket_server.h:**

```cpp
#pragma once

#include <memory>
#include <thread>
#include <atomic>
#include <set>
#include <websocketpp/server.hpp>
#include <websocketpp/config/asio.hpp>
#include "metrics_collector.h"

namespace mdh {

class MetricsWebSocketServer {
public:
    using WebSocketServer = websocketpp::server<websocketpp::config::asio>;
    using ConnectionHandle = websocketpp::connection_hdl;
    
    MetricsWebSocketServer();
    
    void start(uint16_t port = 8080);
    void stop();
    
private:
    WebSocketServer wsServer_;
    std::thread serverThread_;
    std::atomic<bool> running_{false};
    std::set<ConnectionHandle> connections_;
    
    void onOpen(ConnectionHandle hdl);
    void onClose(ConnectionHandle hdl);
    void onMessage(ConnectionHandle hdl, websocketpp::server<websocketpp::config::asio>::message_ptr msg);
    
    void broadcastMetrics();  // Periodically send metrics to all clients
    std::string getMetricsJSON();
};

} // namespace mdh
```

**src/observability/metrics_websocket_server.cpp:**

```cpp
#include "observability/metrics_websocket_server.h"
#include <nlohmann/json.hpp>
#include <chrono>

using json = nlohmann::json;

namespace mdh {

MetricsWebSocketServer::MetricsWebSocketServer() {
    wsServer_.set_access_channels(websocketpp::log::alevel::none);
    wsServer_.set_error_channels(websocketpp::log::elevel::none);
    
    wsServer_.init_asio();
    wsServer_.set_open_handler([this](ConnectionHandle hdl) { onOpen(hdl); });
    wsServer_.set_close_handler([this](ConnectionHandle hdl) { onClose(hdl); });
    wsServer_.set_message_handler([this](ConnectionHandle hdl, auto msg) { onMessage(hdl, msg); });
}

void MetricsWebSocketServer::start(uint16_t port) {
    if (running_.exchange(true, std::memory_order_release)) {
        return;
    }
    
    wsServer_.listen(websocketpp::lib::asio::ip::tcp::v4(), port);
    wsServer_.start_accept();
    
    serverThread_ = std::thread([this] {
        wsServer_.run();
    });
    
    // Broadcast metrics every second
    std::thread broadcastThread([this] {
        while (running_.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            broadcastMetrics();
        }
    });
    broadcastThread.detach();
    
    std::cout << "[WebSocket] Server listening on ws://0.0.0.0:" << port << "\n";
}

void MetricsWebSocketServer::onOpen(ConnectionHandle hdl) {
    connections_.insert(hdl);
    std::cout << "[WebSocket] Client connected\n";
    
    // Send initial metrics
    json response = json::parse(getMetricsJSON());
    wsServer_.send(hdl, response.dump(), websocketpp::frame::opcode::text);
}

void MetricsWebSocketServer::onClose(ConnectionHandle hdl) {
    connections_.erase(hdl);
    std::cout << "[WebSocket] Client disconnected\n";
}

std::string MetricsWebSocketServer::getMetricsJSON() {
    auto& collector = MetricsCollector::instance();
    auto& seqMetrics = collector.sequencerMetrics();
    auto& pubMetrics = collector.publisherMetrics();
    auto& parser0 = collector.parserMetrics(0);
    
    auto latencyStats = parser0.latencyHistogram.compute();
    
    json metrics = {
        {"timestamp", std::chrono::system_clock::now().time_since_epoch().count()},
        {"sequencer", {
            {"messages_sequenced", seqMetrics.messagesSequenced.load(std::memory_order_relaxed)},
            {"gaps_detected", seqMetrics.gapsDetected.load(std::memory_order_relaxed)},
            {"messages_recovered", seqMetrics.messagesRecovered.load(std::memory_order_relaxed)},
        }},
        {"publisher", {
            {"messages_sent", pubMetrics.messagesSent.load(std::memory_order_relaxed)},
            {"bytes_sent", pubMetrics.bytesSent.load(std::memory_order_relaxed)},
            {"messages_dropped", pubMetrics.messagesDropped.load(std::memory_order_relaxed)},
        }},
        {"parser", {
            {"messages_received", parser0.messagesReceived.load(std::memory_order_relaxed)},
            {"latency", {
                {"p50", latencyStats.p50},
                {"p90", latencyStats.p90},
                {"p99", latencyStats.p99},
                {"min", latencyStats.min},
                {"max", latencyStats.max},
            }},
        }},
    };
    
    return metrics.dump();
}

void MetricsWebSocketServer::broadcastMetrics() {
    std::string metricsJson = getMetricsJSON();
    
    for (auto hdl : connections_) {
        try {
            wsServer_.send(hdl, metricsJson, websocketpp::frame::opcode::text);
        } catch (const std::exception& e) {
            std::cerr << "[WebSocket] Error sending: " << e.what() << "\n";
        }
    }
}

void MetricsWebSocketServer::stop() {
    running_.store(false);
    wsServer_.stop();
    if (serverThread_.joinable()) {
        serverThread_.join();
    }
}

} // namespace mdh
```

### 3.2 Web Frontend (React/Vue Example)

**dashboard/src/MetricsDashboard.jsx:**

```jsx
import React, { useState, useEffect } from 'react';
import { LineChart, Line, XAxis, YAxis, CartesianGrid, Tooltip, Legend } from 'recharts';

export function MetricsDashboard() {
  const [metrics, setMetrics] = useState(null);
  const [history, setHistory] = useState([]);
  
  useEffect(() => {
    const ws = new WebSocket('ws://localhost:8080');
    
    ws.onopen = () => {
      console.log('Connected to metrics WebSocket');
    };
    
    ws.onmessage = (event) => {
      const data = JSON.parse(event.data);
      setMetrics(data);
      
      // Keep last 60 data points for charting
      setHistory(prev => {
        const newHistory = [...prev, {
          time: new Date(data.timestamp / 1000000).toLocaleTimeString(),
          throughput: data.publisher.messages_sent,
          latencyP99: data.parser.latency.p99,
          dropRate: (data.publisher.messages_dropped / (data.publisher.messages_sent + 1) * 100).toFixed(2),
        }];
        return newHistory.slice(-60);
      });
    };
    
    ws.onerror = (error) => {
      console.error('WebSocket error:', error);
    };
    
    return () => ws.close();
  }, []);
  
  if (!metrics) return <div>Connecting to metrics...</div>;
  
  const dropRate = (metrics.publisher.messages_dropped / (metrics.publisher.messages_sent + 1) * 100).toFixed(4);
  const recoveryRate = (metrics.sequencer.messages_recovered / (metrics.sequencer.gaps_detected + 1) * 100).toFixed(2);
  
  return (
    <div className="dashboard">
      <h1>Market Data Handler Metrics</h1>
      
      {/* KPI Cards */}
      <div className="kpi-row">
        <KPICard 
          label="Messages Sent" 
          value={metrics.publisher.messages_sent}
          unit="msgs"
        />
        <KPICard 
          label="P99 Latency" 
          value={metrics.parser.latency.p99}
          unit="μs"
        />
        <KPICard 
          label="Drop Rate" 
          value={dropRate}
          unit="%"
        />
        <KPICard 
          label="Gaps Detected" 
          value={metrics.sequencer.gaps_detected}
          unit="gaps"
        />
        <KPICard 
          label="Recovery Rate" 
          value={recoveryRate}
          unit="%"
        />
      </div>
      
      {/* Time Series Charts */}
      <div className="charts">
        <LineChart width={800} height={300} data={history}>
          <CartesianGrid />
          <XAxis dataKey="time" />
          <YAxis yAxisId="left" />
          <YAxis yAxisId="right" orientation="right" />
          <Tooltip />
          <Legend />
          <Line yAxisId="left" type="monotone" dataKey="throughput" stroke="#8884d8" name="Throughput (msgs)" />
          <Line yAxisId="right" type="monotone" dataKey="latencyP99" stroke="#82ca9d" name="P99 Latency (μs)" />
        </LineChart>
      </div>
    </div>
  );
}

function KPICard({ label, value, unit }) {
  return (
    <div className="kpi-card">
      <div className="kpi-label">{label}</div>
      <div className="kpi-value">{value} {unit}</div>
    </div>
  );
}
```

---

## Option 4: Custom HTTP API Endpoint

### 4.1 Metrics REST API

**include/observability/metrics_http_server.h:**

```cpp
#pragma once

#include <memory>
#include <thread>
#include <atomic>
#include "metrics_collector.h"

namespace mdh {

class MetricsHTTPServer {
public:
    MetricsHTTPServer();
    
    void start(uint16_t port = 8081);
    void stop();
    
private:
    std::thread serverThread_;
    std::atomic<bool> running_{false};
    
    std::string getMetricsJSON();
    std::string getMetricsPrometheus();
};

} // namespace mdh
```

**Implementation would provide:**
- GET /metrics/json - Full metrics as JSON
- GET /metrics/prometheus - Prometheus text format
- GET /health - Health check endpoint
- GET /metrics/history - Time-series data

---

## Integration Recommendation: Layered Approach

### Phase 1 (Current): Console Output ✅
```
Feed Handler → Console Export (every 10s)
```

### Phase 2 (Next): Prometheus + Grafana
```
Feed Handler → Prometheus Exporter (port 9090)
            ↓
        Prometheus (scrapes every 5s)
            ↓
         Grafana (visualize)
         http://localhost:3000
```

**Setup:** 
```bash
docker-compose up -d prometheus grafana
# Add data source: http://prometheus:9090
# Import dashboard from JSON
```

### Phase 3 (Advanced): Real-Time WebSocket
```
Feed Handler → WebSocket Server (port 8080)
            ↓
      Web Frontend (React/Vue)
      http://localhost:3000/dashboard
      (updates every 1s)
```

### Phase 4 (Optional): OTEL + Jaeger
```
Feed Handler → OTEL Collector (port 4317)
            ↓
    Jaeger (tracing)
    Prometheus (metrics)
```

---

## Recommended Dashboard Queries

### For Production Monitoring:

```promql
# Real-time throughput
rate(publisher_messages_sent[1m])

# Latency percentiles
histogram_quantile(0.50, rate(parser_latency_bucket[5m]))
histogram_quantile(0.99, rate(parser_latency_bucket[5m]))

# Message drop rate
rate(publisher_messages_dropped[1m]) / (rate(publisher_messages_sent[1m]) + 1)

# Gap detection rate
rate(sequencer_gaps_detected[5m])

# Recovery success rate
rate(sequencer_messages_recovered[5m]) / (rate(sequencer_gaps_detected[5m]) + 1)
```

---

## Next Steps

1. **Quick Start:** Use Prometheus + Grafana (Option 1)
   - Simplest to set up
   - Industry standard
   - Battle-tested

2. **For Real-Time:** Add WebSocket Server (Option 3)
   - Live updates
   - Custom UI
   - 1-second refresh

3. **For Enterprise:** Use OpenTelemetry (Option 2)
   - Future-proof
   - Supports multiple exporters
   - Distributed tracing

Which approach interests you most?
