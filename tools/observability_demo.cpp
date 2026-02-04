// Observability Demo - Simulates market data and displays metrics
// Run with: bazel run //tools:observability_demo

#include <iostream>
#include <thread>
#include <chrono>
#include <random>
#include <atomic>
#include <csignal>

#include "metrics_collector.h"

using namespace mdh;

std::atomic<bool> g_running{true};

void signalHandler(int) {
    g_running.store(false, std::memory_order_release);
}

// Simulate market data processing
void simulateParserShard(uint32_t shardId, std::atomic<bool>& running) {
    auto& metrics = MetricsCollector::instance().parserMetrics(shardId);
    
    std::mt19937 rng(shardId * 12345);
    std::uniform_int_distribution<uint32_t> latencyDist(5, 500);  // 5-500 microseconds
    std::uniform_int_distribution<uint32_t> batchDist(10, 100);   // Messages per batch
    std::uniform_int_distribution<uint32_t> errorDist(1, 1000);   // 0.1% error rate
    
    while (running.load(std::memory_order_relaxed)) {
        uint32_t batchSize = batchDist(rng);
        
        for (uint32_t i = 0; i < batchSize; ++i) {
            uint64_t startTime = nowNs();
            
            // Simulate processing latency
            uint32_t processingLatency = latencyDist(rng);
            std::this_thread::sleep_for(std::chrono::microseconds(processingLatency / 10));
            
            uint64_t endTime = nowNs();
            uint32_t actualLatency = static_cast<uint32_t>((endTime - startTime) / 1000);
            
            // Record metrics
            metrics.messagesReceived.fetch_add(1, std::memory_order_relaxed);
            metrics.bytesReceived.fetch_add(128, std::memory_order_relaxed);  // Avg msg size
            metrics.latencyHistogram.record(actualLatency, endTime);
            
            // Simulate occasional errors
            if (errorDist(rng) == 1) {
                metrics.parseErrors.fetch_add(1, std::memory_order_relaxed);
            } else {
                metrics.messagesProcessed.fetch_add(1, std::memory_order_relaxed);
            }
        }
        
        // Small pause between batches
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Simulate sequencer
void simulateSequencer(std::atomic<bool>& running) {
    auto& metrics = MetricsCollector::instance().sequencerMetrics();
    
    std::mt19937 rng(42);
    std::uniform_int_distribution<uint32_t> gapDist(1, 10000);  // 0.01% gap rate
    
    while (running.load(std::memory_order_relaxed)) {
        // Simulate sequencing
        metrics.messagesSequenced.fetch_add(50, std::memory_order_relaxed);
        
        // Simulate occasional gaps
        if (gapDist(rng) == 1) {
            metrics.gapsDetected.fetch_add(1, std::memory_order_relaxed);
            metrics.messagesRecovered.fetch_add(5, std::memory_order_relaxed);
        }
        
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Simulate publisher
void simulatePublisher(std::atomic<bool>& running) {
    auto& metrics = MetricsCollector::instance().publisherMetrics();
    
    std::mt19937 rng(99);
    std::uniform_int_distribution<uint32_t> dropDist(1, 5000);  // 0.02% drop rate
    
    while (running.load(std::memory_order_relaxed)) {
        uint32_t batchSize = 50;
        
        for (uint32_t i = 0; i < batchSize; ++i) {
            if (dropDist(rng) == 1) {
                metrics.messagesDropped.fetch_add(1, std::memory_order_relaxed);
                metrics.bytesDropped.fetch_add(64, std::memory_order_relaxed);
            } else {
                metrics.messagesSent.fetch_add(1, std::memory_order_relaxed);
                metrics.bytesSent.fetch_add(64, std::memory_order_relaxed);
            }
        }
        
        metrics.batchesSent.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Simulate recovery server
void simulateRecoveryServer(std::atomic<bool>& running) {
    auto& metrics = MetricsCollector::instance().recoveryServerMetrics();
    
    std::mt19937 rng(77);
    std::uniform_int_distribution<uint32_t> requestDist(1, 100);  // 1% chance per cycle
    
    while (running.load(std::memory_order_relaxed)) {
        // Simulate occasional recovery requests
        if (requestDist(rng) == 1) {
            metrics.connectionsAccepted.fetch_add(1, std::memory_order_relaxed);
            metrics.activeConnections.fetch_add(1, std::memory_order_relaxed);
            metrics.requestsReceived.fetch_add(1, std::memory_order_relaxed);
            metrics.requestsCompleted.fetch_add(1, std::memory_order_relaxed);
            metrics.messagesRecovered.fetch_add(100, std::memory_order_relaxed);
            metrics.bytesRecovered.fetch_add(6400, std::memory_order_relaxed);
            
            // Simulate client disconnect
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            metrics.activeConnections.fetch_sub(1, std::memory_order_relaxed);
        }
        
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void printBanner() {
    std::cout << R"(
╔══════════════════════════════════════════════════════════════════╗
║          Market Data Handler - Observability Demo                ║
╠══════════════════════════════════════════════════════════════════╣
║  This demo simulates market data processing and displays         ║
║  real-time metrics from the observability infrastructure.        ║
║                                                                  ║
║  Prometheus metrics: http://localhost:9090/metrics               ║
║  Console metrics: Every 5 seconds below                          ║
║                                                                  ║
║  Press Ctrl+C to stop                                            ║
╚══════════════════════════════════════════════════════════════════╝
)" << std::endl;
}

int main() {
    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);
    
    printBanner();
    
    const uint32_t numShards = 4;
    
    // Initialize metrics
    auto& collector = MetricsCollector::instance();
    collector.initialize("mdh-observability-demo", "localhost:4317", numShards);
    collector.setConsoleOutput(true);
    
    // Start Prometheus endpoint
    collector.initializePrometheus(9091);
    std::cout << "[Demo] Prometheus metrics available at http://localhost:9091/metrics\n\n";
    
    // Start metric exporter (prints to console every 5 seconds)
    collector.startExporter(5000);
    
    // Start simulation threads
    std::vector<std::thread> threads;
    
    // Parser shards
    for (uint32_t i = 0; i < numShards; ++i) {
        threads.emplace_back(simulateParserShard, i, std::ref(g_running));
    }
    
    // Sequencer
    threads.emplace_back(simulateSequencer, std::ref(g_running));
    
    // Publisher
    threads.emplace_back(simulatePublisher, std::ref(g_running));
    
    // Recovery server
    threads.emplace_back(simulateRecoveryServer, std::ref(g_running));
    
    std::cout << "[Demo] Started " << threads.size() << " simulation threads\n";
    std::cout << "[Demo] Generating simulated market data...\n\n";
    
    // Wait for shutdown signal
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    
    std::cout << "\n[Demo] Shutting down...\n";
    
    // Wait for threads
    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }
    
    // Final metrics export
    std::cout << "\n[Demo] Final Metrics:\n";
    collector.exportNow();
    
    // Print Prometheus format
    std::cout << "\n[Demo] Prometheus Format Output:\n";
    std::cout << "════════════════════════════════════════\n";
    std::cout << collector.getPrometheusMetrics();
    std::cout << "════════════════════════════════════════\n";
    
    collector.shutdown();
    
    std::cout << "\n[Demo] Done!\n";
    return 0;
}
