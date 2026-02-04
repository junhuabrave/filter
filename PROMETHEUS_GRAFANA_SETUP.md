# Quick Start: Prometheus + Grafana Dashboard Setup

**Time to Setup:** ~15 minutes  
**Difficulty:** Easy  
**Result:** Production-grade metrics visualization

---

## Architecture

```
Feed Handler (localhost:9090/metrics)
       ↓ (scrapes every 5s)
   Prometheus (localhost:9090)
       ↓ (queries)
    Grafana (localhost:3000)
       ↓
   Browser Dashboard
```

---

## Step 1: Docker Compose Setup

**Create `docker-compose.yml`:**

```yaml
version: '3.8'

services:
  prometheus:
    image: prom/prometheus:latest
    ports:
      - "9090:9090"
    volumes:
      - ./config/prometheus.yml:/etc/prometheus/prometheus.yml
      - prometheus-storage:/prometheus
    command:
      - '--config.file=/etc/prometheus/prometheus.yml'
      - '--storage.tsdb.path=/prometheus'
      - '--web.enable-lifecycle'
    networks:
      - metrics

  grafana:
    image: grafana/grafana:latest
    ports:
      - "3000:3000"
    environment:
      - GF_SECURITY_ADMIN_USER=admin
      - GF_SECURITY_ADMIN_PASSWORD=admin
      - GF_INSTALL_PLUGINS=grafana-clock-panel,grafana-simple-json-datasource
    volumes:
      - grafana-storage:/var/lib/grafana
      - ./config/grafana/provisioning:/etc/grafana/provisioning
    networks:
      - metrics
    depends_on:
      - prometheus

volumes:
  prometheus-storage:
  grafana-storage:

networks:
  metrics:
    driver: bridge
```

---

## Step 2: Prometheus Configuration

**Create `config/prometheus.yml`:**

```yaml
global:
  scrape_interval: 5s         # Scrape feed handler every 5 seconds
  evaluation_interval: 15s
  external_labels:
    cluster: 'local'
    service: 'market-data-handler'

scrape_configs:
  - job_name: 'feed-handler'
    static_configs:
      - targets: ['host.docker.internal:9090']  # Or localhost:9090 if not Docker
    scrape_interval: 5s
    scrape_timeout: 3s
    
    # Extract only our metrics
    metric_relabel_configs:
      - source_labels: [__name__]
        regex: '(parser|sequencer|publisher|recovery)_.*'
        action: keep
```

**Note for macOS:** Use `host.docker.internal` instead of `localhost` to connect to host machine from Docker.

---

## Step 3: Grafana Data Source

**Create `config/grafana/provisioning/datasources/prometheus.yml`:**

```yaml
apiVersion: 1

datasources:
  - name: Prometheus
    type: prometheus
    access: proxy
    url: http://prometheus:9090
    isDefault: true
    editable: true
```

---

## Step 4: Grafana Dashboard

**Create `config/grafana/provisioning/dashboards/market-data.json`:**

```json
{
  "annotations": {
    "list": [
      {
        "builtIn": 1,
        "datasource": "Prometheus",
        "enable": true,
        "hide": true,
        "iconColor": "rgba(0, 211, 255, 1)",
        "name": "Annotations & Alerts",
        "type": "dashboard"
      }
    ]
  },
  "editable": true,
  "gnetId": null,
  "graphTooltip": 0,
  "id": null,
  "links": [],
  "panels": [
    {
      "datasource": "Prometheus",
      "fieldConfig": {
        "defaults": {
          "color": {
            "mode": "palette-classic"
          },
          "custom": {
            "axisLabel": "",
            "axisPlacement": "auto",
            "barAlignment": 0,
            "drawStyle": "line",
            "fillOpacity": 10,
            "gradientMode": "none",
            "hideFrom": {
              "tooltip": false,
              "viz": false,
              "legend": false
            },
            "lineInterpolation": "linear",
            "lineWidth": 1,
            "pointSize": 5,
            "scaleDistribution": {
              "type": "linear"
            },
            "showPoints": "never",
            "spanNulls": false,
            "stacking": {
              "group": "A",
              "mode": "none"
            },
            "thresholdsStyle": {
              "mode": "off"
            }
          },
          "mappings": [],
          "thresholds": {
            "mode": "absolute",
            "steps": [
              {
                "color": "green",
                "value": null
              }
            ]
          }
        },
        "overrides": []
      },
      "gridPos": {
        "h": 8,
        "w": 12,
        "x": 0,
        "y": 0
      },
      "id": 1,
      "options": {
        "legend": {
          "calcs": ["mean", "max"],
          "displayMode": "table",
          "placement": "right"
        },
        "tooltip": {
          "mode": "multi"
        }
      },
      "targets": [
        {
          "expr": "rate(publisher_messages_sent[1m])",
          "legendFormat": "Sent (msgs/sec)",
          "refId": "A"
        },
        {
          "expr": "rate(publisher_messages_dropped[1m])",
          "legendFormat": "Dropped (msgs/sec)",
          "refId": "B"
        }
      ],
      "title": "Message Throughput",
      "type": "timeseries"
    },
    {
      "datasource": "Prometheus",
      "fieldConfig": {
        "defaults": {
          "color": {
            "mode": "palette-classic"
          },
          "custom": {
            "hideFrom": {
              "tooltip": false,
              "viz": false,
              "legend": false
            }
          },
          "mappings": []
        },
        "overrides": []
      },
      "gridPos": {
        "h": 8,
        "w": 12,
        "x": 12,
        "y": 0
      },
      "id": 2,
      "options": {
        "legend": {
          "calcs": ["mean", "last"],
          "displayMode": "table",
          "placement": "right"
        },
        "tooltip": {
          "mode": "multi"
        }
      },
      "targets": [
        {
          "expr": "histogram_quantile(0.50, rate(parser_latency_bucket[5m]))",
          "legendFormat": "P50",
          "refId": "A"
        },
        {
          "expr": "histogram_quantile(0.90, rate(parser_latency_bucket[5m]))",
          "legendFormat": "P90",
          "refId": "B"
        },
        {
          "expr": "histogram_quantile(0.99, rate(parser_latency_bucket[5m]))",
          "legendFormat": "P99",
          "refId": "C"
        }
      ],
      "title": "Latency Percentiles (μs)",
      "type": "timeseries"
    },
    {
      "datasource": "Prometheus",
      "fieldConfig": {
        "defaults": {
          "color": {
            "mode": "thresholds"
          },
          "mappings": [],
          "thresholds": {
            "mode": "percentage",
            "steps": [
              {
                "color": "green",
                "value": null
              },
              {
                "color": "yellow",
                "value": 0.01
              },
              {
                "color": "red",
                "value": 0.1
              }
            ]
          },
          "unit": "percent"
        },
        "overrides": []
      },
      "gridPos": {
        "h": 8,
        "w": 6,
        "x": 0,
        "y": 8
      },
      "id": 3,
      "options": {
        "orientation": "auto",
        "reduceOptions": {
          "values": false,
          "fields": "",
          "calcs": ["lastNotNull"]
        },
        "showThresholdLabels": false,
        "showThresholdMarkers": true
      },
      "pluginVersion": "8.0.0",
      "targets": [
        {
          "expr": "(rate(publisher_messages_dropped[1m]) / (rate(publisher_messages_sent[1m]) + rate(publisher_messages_dropped[1m]))) * 100",
          "refId": "A"
        }
      ],
      "title": "Drop Rate %",
      "type": "gauge"
    },
    {
      "datasource": "Prometheus",
      "fieldConfig": {
        "defaults": {
          "color": {
            "mode": "palette-classic"
          },
          "custom": {
            "hideFrom": {
              "tooltip": false,
              "viz": false,
              "legend": false
            }
          },
          "mappings": []
        },
        "overrides": []
      },
      "gridPos": {
        "h": 8,
        "w": 6,
        "x": 6,
        "y": 8
      },
      "id": 4,
      "options": {
        "legend": {
          "calcs": ["mean"],
          "displayMode": "list",
          "placement": "bottom"
        },
        "tooltip": {
          "mode": "single"
        }
      },
      "targets": [
        {
          "expr": "rate(sequencer_gaps_detected[5m])",
          "legendFormat": "Gaps/sec",
          "refId": "A"
        }
      ],
      "title": "Gap Detection Rate",
      "type": "timeseries"
    },
    {
      "datasource": "Prometheus",
      "fieldConfig": {
        "defaults": {
          "color": {
            "mode": "thresholds"
          },
          "mappings": [],
          "thresholds": {
            "mode": "percentage",
            "steps": [
              {
                "color": "red",
                "value": null
              },
              {
                "color": "yellow",
                "value": 50
              },
              {
                "color": "green",
                "value": 99
              }
            ]
          },
          "unit": "percent"
        },
        "overrides": []
      },
      "gridPos": {
        "h": 8,
        "w": 6,
        "x": 12,
        "y": 8
      },
      "id": 5,
      "options": {
        "orientation": "auto",
        "reduceOptions": {
          "values": false,
          "fields": "",
          "calcs": ["lastNotNull"]
        },
        "showThresholdLabels": false,
        "showThresholdMarkers": true
      },
      "pluginVersion": "8.0.0",
      "targets": [
        {
          "expr": "(rate(sequencer_messages_recovered[5m]) / (rate(sequencer_gaps_detected[5m]) + 1)) * 100",
          "refId": "A"
        }
      ],
      "title": "Recovery Success %",
      "type": "gauge"
    }
  ],
  "schemaVersion": 27,
  "style": "dark",
  "tags": ["market-data", "metrics"],
  "templating": {
    "list": []
  },
  "time": {
    "from": "now-1h",
    "to": "now"
  },
  "timepicker": {},
  "timezone": "",
  "title": "Market Data Handler",
  "uid": "market-data-handler",
  "version": 1
}
```

---

## Step 5: Start Everything

```bash
# Start containers
docker-compose up -d

# Verify containers are running
docker-compose ps

# Check logs
docker-compose logs -f prometheus
docker-compose logs -f grafana
```

---

## Step 6: Access Dashboards

### Prometheus
- URL: http://localhost:9090
- Graph tab: Enter queries like `rate(publisher_messages_sent[1m])`

### Grafana
- URL: http://localhost:3000
- Username: admin
- Password: admin
- Dashboard will auto-load from provisioning

---

## Step 7: Update Feed Handler Code

**In `include/core/feed_handler.h`:**

```cpp
void start() {
    // Initialize metrics with Prometheus exporter
    MetricsCollector::instance().initialize(
        "market-data-handler",
        "localhost:4317",
        config_.numShards
    );
    
    // Enable Prometheus export (port 9090/metrics)
    MetricsCollector::instance().initializePrometheus(9090);
    
    // Start async exporter
    MetricsCollector::instance().startExporter(10000);
    
    running_.store(true, std::memory_order_release);
    // ... rest of setup ...
}
```

---

## Useful Prometheus Queries

```promql
# Current message rate
rate(publisher_messages_sent[1m])

# Drop rate over last 5 minutes
rate(publisher_messages_dropped[5m])

# 99th percentile latency
histogram_quantile(0.99, rate(parser_latency_bucket[5m]))

# Gaps per second
rate(sequencer_gaps_detected[1m])

# Recovery ratio
rate(sequencer_messages_recovered[5m]) / rate(sequencer_gaps_detected[5m])

# Message count over time
increase(publisher_messages_sent[5m])

# Total bytes sent
increase(publisher_bytes_sent[1m])
```

---

## Troubleshooting

### Can't Connect from Docker to Host
```bash
# In prometheus.yml, use:
targets: ['host.docker.internal:9090']  # macOS/Windows
# or
targets: ['172.17.0.1:9090']  # Linux
```

### Metrics Not Appearing
```bash
# Check Prometheus scrape targets
# Go to http://localhost:9090/targets
# Should show 'feed-handler' as UP

# If DOWN, check:
# 1. Feed handler running on port 9090
# 2. curl http://localhost:9090/metrics
# 3. Docker network connectivity
```

### Grafana Can't Access Prometheus
```bash
# Verify Prometheus data source URL
# In Grafana: Configuration → Data Sources → Prometheus
# URL should be: http://prometheus:9090 (Docker networking)
```

---

## Next Steps

1. **Build & Run:** Feed handler exposes metrics on port 9090
2. **Scrape:** Prometheus scrapes every 5 seconds
3. **Query:** Grafana queries Prometheus every 10 seconds
4. **Monitor:** Dashboard updates in real-time
5. **Alert:** Add alert rules to AlertManager

---

## What You Get

✅ **Real-time metrics visualization**  
✅ **Historical data (1-7 days)**  
✅ **Latency percentiles (P50/P90/P99)**  
✅ **Message throughput trends**  
✅ **Drop rate monitoring**  
✅ **Gap detection & recovery tracking**  
✅ **Production-grade dashboards**  

---

**Time to first dashboard:** ~15 minutes  
**Time to production ready:** ~1 hour (add alerts + tuning)
