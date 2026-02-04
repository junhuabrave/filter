# Market Data Handler

High-performance, low-latency market data handler framework for processing 10M+ messages/second from financial exchanges.

## Features

- **Plugin Architecture**: Easily add support for new exchanges by implementing the plugin interface
- **Sharded Processing**: Symbol-based sharding across CPU cores for horizontal scalability
- **SBE Normalization**: Convert native exchange protocols to Simple Binary Encoding format
- **UDP Multicast**: High-throughput multicast distribution to clients
- **TCP Recovery**: Gap detection with TCP-based message replay
- **Lock-free Queues**: SPSC and MPSC queues for inter-thread communication
- **Zero-copy Design**: Minimal allocations in the hot path

## Architecture

```
Exchange(s) → Session(s) → Parser(s) → Normalizer → Sequencer → Multicast Publisher
                                            │
                                            ↓
                                      Message Store → TCP Recovery Server
```

## Building

```bash
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j$(nproc)
```

### Build Options

| Option | Default | Description |
|--------|---------|-------------|
| `WITH_DPDK` | OFF | Enable DPDK kernel bypass |
| `BUILD_TESTS` | ON | Build unit tests |
| `BUILD_BENCHMARKS` | OFF | Build performance benchmarks |

### With DPDK

```bash
cmake -DWITH_DPDK=ON -DCMAKE_BUILD_TYPE=Release ..
```

## Running

```bash
./mdh \
    --exchange nyse \
    --host 10.0.0.1 \
    --port 12345 \
    --user myuser \
    --pass mypass \
    --shards 8 \
    --mcast-group 239.255.0.1 \
    --mcast-port 30001 \
    --recovery-port 30002
```

## Adding a New Exchange

1. Create a new plugin file in `src/exchange/`:

```cpp
#include "exchange/exchange_plugin.h"

namespace mdh {

class MyExchangeSession : public IExchangeSession {
    // Implement session lifecycle
};

class MyExchangeParser : public ProtocolParserBase {
    // Implement protocol parsing
};

class MyExchangePlugin : public IExchangePlugin {
    ExchangePluginInfo info_{
        .name = "MyExchange",
        .version = "1.0.0",
        .exchangeId = ExchangeId::MY_EXCHANGE,
        .description = "My Exchange Protocol"
    };

public:
    const ExchangePluginInfo& getInfo() const override { return info_; }
    std::unique_ptr<IExchangeSession> createSession() override {
        return std::make_unique<MyExchangeSession>();
    }
    std::unique_ptr<IProtocolParser> createParser() override {
        return std::make_unique<MyExchangeParser>();
    }
    void loadConfig(const std::string&) override {}
};

REGISTER_EXCHANGE_PLUGIN(MyExchangePlugin)

}
```

2. Add `ExchangeId` to `include/core/types.h`
3. Add source file to `CMakeLists.txt`

## Message Formats

All messages are normalized to SBE-style fixed-layout structures:

- **TradeMessage**: Trade executions
- **QuoteMessage**: Best bid/offer updates
- **OrderAddMessage**: New limit orders
- **OrderDeleteMessage**: Order cancellations
- **OrderExecuteMessage**: Order executions

## Performance Tuning

### System Configuration

```bash
# Disable CPU frequency scaling
cpupower frequency-set -g performance

# Set hugepages (for DPDK)
echo 1024 > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages

# Increase network buffer sizes
sysctl -w net.core.rmem_max=134217728
sysctl -w net.core.wmem_max=134217728

# Pin interrupts to specific cores
echo 0 > /proc/irq/<IRQ>/smp_affinity
```

### Application Tuning

- Use `--shards` equal to number of physical cores minus 2 (for sequencer + recovery)
- Pin to NUMA-local cores
- Avoid hyperthreading - use physical cores only
- Pre-warm caches before market open

## Testing

```bash
cd build
ctest --output-on-failure
```

## Benchmarking

```bash
cmake -DBUILD_BENCHMARKS=ON ..
make mdh_bench
./mdh_bench
```

Expected results on modern hardware (AMD EPYC / Intel Xeon):
- SPSC Queue: 50-100M ops/sec
- Message serialization: 5-10M msgs/sec
- Full publish path: 3-5M msgs/sec per core

## License

MIT
