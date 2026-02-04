#include <iostream>
#include <chrono>
#include <thread>
#include <vector>
#include <atomic>
#include <cstring>

#include "utils/spsc_queue.h"
#include "utils/ring_buffer.h"
#include "sbe/normalized_message.h"

using namespace mdh;

// Benchmark result
struct BenchResult {
    std::string name;
    uint64_t operations;
    double durationMs;
    double opsPerSec;
    double latencyNs;
};

void printResult(const BenchResult& r) {
    printf("%-40s %12lu ops, %8.2f ms, %10.2f M ops/sec, %8.2f ns/op\n",
           r.name.c_str(), r.operations, r.durationMs,
           r.opsPerSec / 1e6, r.latencyNs);
}

// SPSC Queue throughput benchmark
BenchResult benchSPSCThroughput() {
    constexpr size_t QUEUE_SIZE = 1 << 16;
    constexpr uint64_t NUM_OPS = 10'000'000;
    
    SPSCQueue<uint64_t, QUEUE_SIZE> queue;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> consumed{0};
    
    // Consumer thread
    std::thread consumer([&] {
        uint64_t count = 0;
        uint64_t value;
        while (!done.load(std::memory_order_relaxed) || !queue.empty()) {
            if (queue.pop(value)) {
                ++count;
            }
        }
        consumed.store(count);
    });
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // Producer
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        while (!queue.push(i)) {
            // Spin
        }
    }
    
    done.store(true);
    consumer.join();
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    return {
        "SPSC Queue Throughput",
        consumed.load(),
        durationMs,
        consumed.load() / (durationMs / 1000.0),
        durationMs * 1e6 / consumed.load()
    };
}

// SPSC Queue batch throughput
BenchResult benchSPSCBatch() {
    constexpr size_t QUEUE_SIZE = 1 << 16;
    constexpr uint64_t NUM_OPS = 10'000'000;
    constexpr size_t BATCH_SIZE = 64;
    
    SPSCQueue<uint64_t, QUEUE_SIZE> queue;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> consumed{0};
    
    std::thread consumer([&] {
        uint64_t count = 0;
        uint64_t buffer[BATCH_SIZE];
        while (!done.load(std::memory_order_relaxed) || !queue.empty()) {
            size_t n = queue.popBatch(buffer, BATCH_SIZE);
            count += n;
        }
        consumed.store(count);
    });
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        while (!queue.push(i)) {}
    }
    
    done.store(true);
    consumer.join();
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    return {
        "SPSC Queue Batch Pop",
        consumed.load(),
        durationMs,
        consumed.load() / (durationMs / 1000.0),
        durationMs * 1e6 / consumed.load()
    };
}

// Message serialization benchmark
BenchResult benchMessageSerialization() {
    constexpr uint64_t NUM_OPS = 1'000'000;
    char buffer[256];
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        NormalizedMessageBuilder builder;
        builder.setSeqNum(i)
               .setExchangeId(ExchangeId::NYSE)
               .setSendingTime(i * 1000);
        
        auto& trade = builder.buildTrade();
        trade.symbol = SymbolId("AAPL");
        trade.tradeId = i;
        trade.price = Price(150.25);
        trade.quantity = Quantity(100);
        trade.side = Side::BUY;
        
        builder.getMessage().serialize(buffer, sizeof(buffer));
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    return {
        "Message Build + Serialize",
        NUM_OPS,
        durationMs,
        NUM_OPS / (durationMs / 1000.0),
        durationMs * 1e6 / NUM_OPS
    };
}

// Ring buffer store/retrieve benchmark
BenchResult benchRingBufferStore() {
    constexpr uint64_t NUM_OPS = 1'000'000;
    constexpr size_t BUFFER_SIZE = 256 * 1024 * 1024;  // 256MB
    
    MessageRingBuffer buffer(BUFFER_SIZE);
    char msg[128];
    std::memset(msg, 'X', sizeof(msg));
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        buffer.store(i + 1, msg, sizeof(msg));
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    return {
        "Ring Buffer Store",
        NUM_OPS,
        durationMs,
        NUM_OPS / (durationMs / 1000.0),
        durationMs * 1e6 / NUM_OPS
    };
}

// Multicast publish simulation (without actual network)
BenchResult benchPublishPath() {
    constexpr uint64_t NUM_OPS = 1'000'000;
    constexpr size_t BUFFER_SIZE = 64 * 1024 * 1024;
    
    MessageRingBuffer store(BUFFER_SIZE);
    char buffer[256];
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        // Build message
        NormalizedMessageBuilder builder;
        builder.setSeqNum(i + 1)
               .setExchangeId(ExchangeId::NYSE)
               .setReceiveTime(nowNanos());
        
        auto& trade = builder.buildTrade();
        trade.symbol = SymbolId("AAPL");
        trade.tradeId = i;
        trade.price = Price(150.0 + (i % 100) * 0.01);
        trade.quantity = Quantity(100 + i % 1000);
        
        const auto& msg = builder.getMessage();
        
        // Serialize
        size_t len = msg.serialize(buffer, sizeof(buffer));
        
        // Store for recovery
        store.store(msg.header.seqNum, buffer, len);
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    return {
        "Full Publish Path (no network)",
        NUM_OPS,
        durationMs,
        NUM_OPS / (durationMs / 1000.0),
        durationMs * 1e6 / NUM_OPS
    };
}

// Symbol sharding benchmark
BenchResult benchSharding() {
    constexpr uint64_t NUM_OPS = 10'000'000;
    constexpr uint32_t NUM_SHARDS = 8;
    
    std::vector<SymbolId> symbols;
    symbols.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        char buf[8];
        snprintf(buf, sizeof(buf), "SYM%04d", i);
        symbols.emplace_back(buf);
    }
    
    uint64_t shardCounts[NUM_SHARDS] = {};
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (uint64_t i = 0; i < NUM_OPS; ++i) {
        const auto& sym = symbols[i % symbols.size()];
        uint32_t shard = getShardId(sym, NUM_SHARDS);
        ++shardCounts[shard];
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
    
    // Print distribution
    printf("  Shard distribution: ");
    for (uint32_t i = 0; i < NUM_SHARDS; ++i) {
        printf("%lu ", shardCounts[i]);
    }
    printf("\n");
    
    return {
        "Symbol Sharding",
        NUM_OPS,
        durationMs,
        NUM_OPS / (durationMs / 1000.0),
        durationMs * 1e6 / NUM_OPS
    };
}

int main() {
    printf("=== Market Data Handler Benchmarks ===\n\n");
    
    std::vector<BenchResult> results;
    
    results.push_back(benchSPSCThroughput());
    printResult(results.back());
    
    results.push_back(benchSPSCBatch());
    printResult(results.back());
    
    results.push_back(benchMessageSerialization());
    printResult(results.back());
    
    results.push_back(benchRingBufferStore());
    printResult(results.back());
    
    results.push_back(benchPublishPath());
    printResult(results.back());
    
    results.push_back(benchSharding());
    printResult(results.back());
    
    printf("\n=== Summary ===\n");
    for (const auto& r : results) {
        printf("%-40s %.2f M ops/sec\n", r.name.c_str(), r.opsPerSec / 1e6);
    }
    
    return 0;
}
