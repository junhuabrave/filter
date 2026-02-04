# Exchange Simulator & Multicast Consumer

Testing tools for the Market Data Handler system.

## Components

### 1. Exchange Simulator (`exchange_simulator.cpp`)

Simulates a NYSE ITCH 5.0 market data feed.

**Features:**
- Generates realistic order flow (add, execute, cancel, trade messages)
- Sends NYSE ITCH protocol messages over TCP
- Configurable host/port
- Runs for configurable duration
- Outputs message statistics

**Usage:**
```bash
bazel run //tools:exchange_simulator -- [host] [port]
```

**Example:**
```bash
bazel run //tools:exchange_simulator -- 127.0.0.1 19999
```

**Default:** `127.0.0.1:19999`

**Message types generated:**
- `ADD_ORDER` (A): New order added to book
- `ORDER_EXECUTED` (E): Order partially or fully executed
- `ORDER_CANCEL` (X): Order cancelled
- `TRADE` (P): Trade executed
- `SYSTEM_EVENT` (S): Market open/close events
- `LOGIN_ACCEPT` (+): Login response

**Simulated symbols:** AAPL, MSFT, GOOGL, AMZN, TSLA

**Price range:** $50.00–$500.00 (fixed-point 4 decimals)

---

### 2. Multicast Consumer (`multicast_consumer.cpp`)

Receives and validates normalized market data messages published by the handler.

**Features:**
- Listens on multicast group for batched normalized messages
- Detects sequence gaps and logs warnings
- Collects statistics (messages, datagrams, types)
- Prints sample messages (every 100th)
- Validates datagram magic and deserialization

**Usage:**
```bash
bazel run //tools:multicast_consumer -- [group_addr] [port] [interface]
```

**Example:**
```bash
bazel run //tools:multicast_consumer -- 239.255.0.1 30001 0.0.0.0
```

**Default:**
- Group: `239.255.0.1`
- Port: `30001`
- Interface: `0.0.0.0` (any interface)

**Output:**
- Real-time sample messages
- Final statistics: datagram count, total messages, bytes, sequence gaps
- Per-type message counts (trades, quotes, orders, etc.)

---

## End-to-End Integration Test

### Quick Start

```bash
cd /path/to/filter
bash tools/integration_test.sh
```

This script:
1. Builds all components
2. Starts exchange simulator (generates 10k ITCH messages over ~30s)
3. Starts feed handler (processes and publishes normalized messages)
4. Starts multicast consumer (receives and validates)
5. Displays final statistics

### Manual Multi-Terminal Setup

**Terminal 1: Start simulator**
```bash
bazel run //tools:exchange_simulator -- 127.0.0.1 19999
```

**Terminal 2: Start feed handler**
```bash
bazel run //src:main
# (Feed handler will connect to simulator and publish to multicast)
```

**Terminal 3: Start consumer**
```bash
bazel run //tools:multicast_consumer -- 239.255.0.1 30001
# Displays incoming normalized messages in real-time
```

---

## Expected Output

### Simulator (Terminal 1)
```
Exchange simulator listening on 127.0.0.1:19999
Waiting for client connection...
Client connected
Sent login accept
Order flow simulation complete. Sent 10000 messages
Total messages sent: 10000
```

### Consumer (Terminal 3)
```
Multicast consumer listening on 239.255.0.1:30001
Consumer running, waiting for messages...

Seq: 1 ExchId: 1 TemplateId: 10 TRADE symbol=AAPL     price=123.45 qty=500
Seq: 2 ExchId: 1 TemplateId: 20 ORDER_ADD symbol=MSFT    price=345.67 qty=1000
...

=== Multicast Consumer Statistics ===
Datagrams received: 156
Total messages: 10000
Total bytes: 1250000
Sequence gaps: 0
Last sequence number: 10000

Message type breakdown:
  Trades: 2500
  Quotes: 0
  Order Adds: 3500
  Order Deletes: 2000
  Order Executes: 2000
```

---

## Configuration Notes

### Multicast Address

The default multicast group `239.255.0.1` is in the administratively scoped range.
- **To change:** Edit `MulticastConfig` in `include/transport/multicast_publisher.h`
- **For testing on localhost:** Use standard multicast group (e.g., `224.0.0.1`)

### Network Interface

- Use `0.0.0.0` to listen on all interfaces
- Use specific IP (e.g., `192.168.1.100`) to bind to a particular interface
- On macOS, loopback might not work; try `-I localhost` or a real interface

### Performance Notes

- Simulator generates messages at ~300/sec (1ms sleep per iteration)
- Consumer prints every 100th message (1% sampling) to avoid log spam
- Batch size: 64 messages/datagram (tunable in `MulticastConfig`)

---

## Validation Checklist

After running integration test, verify:

- [ ] Simulator connects and sends 10k+ messages
- [ ] Consumer receives all messages (check "Last sequence number")
- [ ] No sequence gaps reported
- [ ] Message type distribution is reasonable (roughly even split)
- [ ] Datagram count ≈ Total messages / Batch size (e.g., 10k / 64 ≈ 156)
- [ ] Feed handler forwards all messages (0 drops)

---

## Troubleshooting

**Consumer sees no messages:**
- Verify feed handler is running and publishing to correct multicast group/port
- Check firewall allows multicast traffic
- On macOS, ensure network interface is correctly specified
- Try loopback: `bazel run //tools:multicast_consumer -- 127.0.0.1 30001`

**Sequence gaps detected:**
- Check if feed handler dropped messages (enable logging in FeedHandler::sequencerLoop)
- Verify UDP buffer sizes are sufficient (see `MulticastConfig.sendBufferSize`)

**Connection refused (simulator):**
- Verify simulator is running and listening on specified port
- Check port is not already in use: `lsof -i :19999`

---

## Integration with CI/CD

Add to test suite:

```bash
# Run integration test
bash tools/integration_test.sh

# Verify exit code
echo $?
```

Expected exit code: `0` (success)

---

## Future Enhancements

- [ ] Add latency measurement (receive time - exchange timestamp)
- [ ] Support multiple simultaneous feeds (NYSE, NASDAQ, CME)
- [ ] Persistent logging to file
- [ ] Performance profiling mode (disable print, focus on throughput)
- [ ] Replay previously recorded messages for regression testing
- [ ] GTest integration tests
