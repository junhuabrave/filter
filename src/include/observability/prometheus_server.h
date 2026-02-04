#pragma once

#include <string>
#include <functional>
#include <memory>
#include <thread>
#include <atomic>

namespace mdh {

/// Lightweight HTTP server for Prometheus /metrics endpoint
/// Single-threaded, blocks on incoming request (sufficient for monitoring)
class PrometheusServer {
public:
    using MetricsCallback = std::function<std::string()>;
    
    PrometheusServer(uint16_t port);
    ~PrometheusServer();
    
    /// Start server (non-blocking, runs in background thread)
    void start(MetricsCallback metricsCallback);
    
    /// Stop server
    void stop();
    
    /// Check if server is running
    bool isRunning() const { return running_.load(std::memory_order_acquire); }
    
private:
    uint16_t port_;
    std::atomic<bool> running_{false};
    std::thread serverThread_;
    int serverSocket_{-1};
    
    MetricsCallback metricsCallback_;
    
    void serverLoop();
    void handleClient(int clientSocket);
};

} // namespace mdh
