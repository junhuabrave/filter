# Market Data Handler Testing Guide

Complete guide for using the exchange simulator and multicast consumer to test the market data handler system.

## Overview

The testing infrastructure consists of three main components:

```
┌─────────────────────────────────────────────────────────────┐
│ 1. Exchange Simulator                                        │
│    Generates NYSE ITCH protocol messages on TCP port 19999   │
└──────────────────┬──────────────────────────────────────────┘
                   │ NYSE ITCH (raw bytes)
                   ↓
┌─────────────────────────────────────────────────────────────┐
│ 2. Feed Handler (main)                                       │
│    Parses ITCH → Normalizes → Batches → Publishes on        │
│    Multicast 239.255.0.1:30001                              │
└──────────────────┬──────────────────────────────────────────┘
                   │ Normalized Messages (batched datagrams)
                   ↓
┌─────────────────────────────────────────────────────────────┐
│ 3. Multicast Consumer                                        │
│    Receives normalized messages, validates, collects stats   │
└─────────────────────────────────────────────────────────────┘
```

## Quick Start (5 minutes)

### Prerequisites
```bash
cd /Users/monicay/filter
bazel build //... --verbose_failures  # Build everything
```

### Run Full Integration Test
```bash
bash tools/integration_test.sh
```

Expected output:
- Simulator sends 10k+ messages
- Handler processes and publishes without drops
- Consumer receives all messages with 0 sequence gaps

---

## Detailed Setup (Manual Testing)

### Step 1: Terminal A – Start Exchange Simulator

```bash
cd /Users/monicay/filter
bazel run //tools:exchange_simulator -- 127.0.0.1 19999
```

**Expected output:**
```
Exchange simulator listening on 127.0.0.1:19999
Waiting for client connection...
```

*Simulator waits for the feed handler to connect.*

---

### Step 2: Terminal B – Start Feed Handler

In a new terminal:

```bash
cd /Users/monicay/filter
bazel run //src:main
```

**Expected output:**
```
[FeedHandler] Initializing...
[FeedHandler] Started 4 shard handlers
[FeedHandler] Connected to all exchanges
```

*(Note: Current implementation has the session callback wiring issue noted in smartreview.md. See Phase 1 fixes for required changes.)*

In Terminal A, you should now see:
```
Client connected
Sent login accept
```

---

### Step 3: Terminal C – Start Multicast Consumer

In a new terminal:

```bash
cd /Users/monicay/filter
bazel run //tools:multicast_consumer -- 239.255.0.1 30001 0.0.0.0
```

**Expected output:**
```
Multicast consumer listening on 239.255.0.1:30001
Consumer running, waiting for messages...
```

---

### Step 4: Wait and Observe

The system will run for ~30 seconds:

**Simulator (Terminal A):**
- Generates 10k order flow messages
- Completes after ~30 seconds

**Handler (Terminal B):**
- Processes incoming ITCH messages
- Publishes normalized messages to multicast
- Outputs periodic stats

**Consumer (Terminal C):**
- Receives batches of normalized messages
- Prints sample messages (every 100th)
- Displays final statistics

---

## Sample Output

### Multicast Consumer Output

```
Multicast consumer listening on 239.255.0.1:30001
Consumer running, waiting for messages...

Seq: 1 ExchId: 1 TemplateId: 20 ORDER_ADD symbol=AAPL     price=123.4500 qty=5000
Seq: 2 ExchId: 1 TemplateId: 23 ORDER_EXECUTE orderId=1002 qty=2500
Seq: 3 ExchId: 1 TemplateId: 10 TRADE symbol=MSFT    price=345.6700 qty=7500
Seq: 4 ExchId: 1 TemplateId: 20 ORDER_ADD symbol=GOOGL   price=567.8900 qty=1200
...
[every 100 messages sample is printed]
...

=== Multicast Consumer Statistics ===
Datagrams received: 156
Total messages: 9998
Total bytes: 1249750
Sequence gaps: 0
Last sequence number: 9998

Message type breakdown:
  Trades: 2999
  Quotes: 0
  Order Adds: 3502
  Order Deletes: 1997
  Order Executes: 2000
```

---

## Validation Checklist

After running the test, verify:

### Message Flow
- [ ] Simulator generates 10k+ ITCH messages
- [ ] Handler receives all messages
- [ ] Consumer receives all normalized messages

### Data Integrity
- [ ] Last sequence number matches total messages
- [ ] No sequence gaps detected
- [ ] Message type counts are reasonable (mostly adds and executes)

### Performance
- [ ] Datagrams sent ≈ Total messages / Batch size (10k / 64 ≈ 156)
- [ ] Consumer runtime: ~30 seconds
- [ ] No dropped messages (check handler logs)

### Error-free Execution
- [ ] No deserialization failures
- [ ] No socket errors
- [ ] No memory warnings

---

## Advanced Scenarios

### 1. Long-Running Stress Test

Modify simulator to generate 100k+ messages:

```bash
# Edit tools/exchange_simulator.cpp, change:
const int MAX_ITERATIONS = 100000;  // was 10000

# Rebuild
bazel build //tools:exchange_simulator
bazel run //tools:exchange_simulator
```

### 2. Network Testing (Different Machine)

**Host Machine (runs feed handler):**
```bash
# Listen on all interfaces
bazel run //src:main
```

**Remote Machine (runs simulator and consumer):**
```bash
# Point to host machine's IP
bazel run //tools:exchange_simulator -- 192.168.1.100 19999
bazel run //tools:multicast_consumer -- 239.255.0.1 30001 192.168.1.100
```

### 3. Latency Measurement

Add latency tracking to consumer:

```cpp
// In multicast_consumer.cpp, add:
uint64_t latencyNs = msg.header.receiveTime - msg.header.sendingTime;
std::cout << "Latency: " << latencyNs << " ns\n";
```

Recompile and run. Typical latency: <1ms (on localhost).

### 4. Multiple Concurrent Consumers

Start consumer in multiple terminals:

```bash
# Terminal C1
bazel run //tools:multicast_consumer -- 239.255.0.1 30001

# Terminal C2
bazel run //tools:multicast_consumer -- 239.255.0.1 30001

# Both should receive identical message streams
```

---

## Troubleshooting

### Consumer Receives No Messages

**Possible causes:**

1. **Feed handler not running**
   - Verify Terminal B shows handler startup messages
   - Check for connection errors

2. **Multicast group mismatch**
   - Handler publishes to `239.255.0.1` (see `MulticastConfig` in feed_handler.h)
   - Consumer listens to same group
   - Verify in both source files

3. **Network interface misconfiguration (macOS)**
   - Default `0.0.0.0` may not work on some systems
   - Try: `bazel run //tools:multicast_consumer -- 239.255.0.1 30001 127.0.0.1`

4. **Firewall blocking UDP**
   - Temporarily disable or add exception
   - Check: `sudo lsof -i :30001` to see listening sockets

**Debug steps:**

```bash
# Check if multicast socket is created
sudo lsof -i :30001

# Monitor network traffic (macOS)
sudo tcpdump -i en0 udp port 30001

# Check socket status
netstat -an | grep 30001
```

---

### Sequence Gaps Detected

**Possible causes:**

1. **UDP packet loss**
   - Increase send buffer: `MulticastConfig.sendBufferSize`
   - Check network congestion
   - Run on localhost (no network loss)

2. **Consumer buffer too small**
   - Increase `recvfrom` buffer in multicast_consumer.cpp
   - Current: 65536 bytes

3. **Handler too slow**
   - Enable verbose logging in FeedHandler::sequencerLoop
   - Check CPU affinity (ensure threads bound to cores)
   - Verify no background load

**Fix:**

```bash
# Increase UDP buffer on macOS
sudo sysctl -w net.inet.udp.recvspace=2097152

# Rebuild and retry
bazel build //tools:multicast_consumer
bazel run //tools:multicast_consumer
```

---

### Simulator Connection Refused

**Possible causes:**

1. **Simulator not started**
   - Verify Terminal A shows "Listening on 127.0.0.1:19999"

2. **Port already in use**
   - Check: `lsof -i :19999`
   - Kill process: `kill -9 <PID>`

3. **Handler connecting to wrong host/port**
   - Verify SessionConfig in main.cpp
   - Currently hard-coded; see smartreview.md for config design issue

**Debug:**

```bash
# Test connectivity
nc -zv 127.0.0.1 19999

# Use different port if needed
bazel run //tools:exchange_simulator -- 127.0.0.1 29999
```

---

### Deserialization Failures

**In multicast_consumer.cpp output:**
```
Failed to deserialize message
```

**Possible causes:**

1. **Message format mismatch**
   - Handler uses NormalizedMessage::serialize
   - Consumer uses NormalizedMessage::deserialize
   - Verify both use same struct definitions

2. **Buffer overflow**
   - Message larger than 65536 bytes
   - Unlikely; max message ≈ 256 bytes

3. **Datagram corruption**
   - Check: UDP checksums enabled
   - Re-run on same machine (no network loss)

**Debug:**

```cpp
// Add logging in multicast_consumer.cpp
std::cerr << "Deserialize failed at offset " << offset 
          << " total size=" << (n - offset) << "\n";
```

---

## Performance Analysis

### Throughput

Expected throughput with default settings:

```
Batch size: 64 messages/datagram
Datagrams per second: ~156 datagrams/30s ≈ 5 datagrams/sec
Messages per second: ~333 messages/sec
```

To improve:
- Increase batch size (trade-off: latency)
- Reduce sleep in simulator
- Add dedicated kernel bypass (DPDK) for production

### Latency

Expected latency (on localhost):

```
Exchange timestamp → Handler parse → Sequencer → Multicast → Consumer
~1-5 microseconds per hop
Total: <100 microseconds end-to-end
```

To measure:

```cpp
// In handler and consumer, add:
uint64_t latency = nowNanos() - msg.header.sendingTime;
std::cout << "E2E Latency: " << latency / 1000.0 << " µs\n";
```

### Memory Usage

- Simulator: ~10 MB (buffers, order map)
- Handler: ~1.5 GB (1GB message store + queues)
- Consumer: ~50 MB (receive buffers)

---

## Integration with CI/CD

### GitHub Actions Example

```yaml
name: Integration Tests

on: [push, pull_request]

jobs:
  integration-test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v2
      
      - name: Setup
        run: |
          apt-get update
          apt-get install -y bazel
      
      - name: Build
        run: bazel build //...
      
      - name: Run Integration Test
        run: bash tools/integration_test.sh
        timeout-minutes: 2
      
      - name: Verify Results
        run: |
          # Parse output and verify stats
          grep "Sequence gaps: 0" integration_test.log
```

---

## Next Steps

### Phase 1 Fixes (Blocking)

Before the system is fully functional, apply:

1. **Wire session callbacks** in FeedHandler::init()
   - See smartreview.md, Section 1.1
   - Enables message flow from session → handler

2. **Integer price conversion**
   - See smartreview.md, Section 1.2
   - Replaces floating-point math

3. **Session configuration**
   - Decide: config file, factory params, or hardcoded?
   - Current: None (blocks functional test)

### Phase 2 Validation

After Phase 1:

- [ ] Run full integration test successfully
- [ ] Verify 0 message drops
- [ ] Measure latency
- [ ] Load test with 100k+ messages

### Phase 3 Optimization

For production:

- [ ] Tune batch sizes and buffer sizes
- [ ] Profile CPU usage per thread
- [ ] Enable kernel timestamping
- [ ] Add metrics/monitoring

---

## Further Reading

- [tools/README.md](README.md) – Detailed tool documentation
- [smartreview.md](../smartreview.md) – Full code review with bugs/fixes
- [include/core/feed_handler.h](../include/core/feed_handler.h) – FeedHandler design
- [include/sbe/normalized_message.h](../include/sbe/normalized_message.h) – Message format

---

## Contact

For questions on testing or issues, refer to smartreview.md for detailed analysis and recommended fixes.
