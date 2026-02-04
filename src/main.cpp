#include <iostream>
#include <csignal>
#include <thread>
#include <chrono>

#include "core/feed_handler.h"
#include "exchange/exchange_plugin.h"
#include "observability/metrics_collector.h"

using namespace mdh;

std::atomic<bool> g_running{true};

void signalHandler(int /*sig*/) {
    g_running.store(false, std::memory_order_release);
}

void printUsage(const char* prog) {
    std::cerr << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --exchange <id>      Exchange ID (nyse, nasdaq, cme)\n"
              << "  --host <addr>        Exchange host address\n"
              << "  --port <port>        Exchange port\n"
              << "  --user <username>    Login username\n"
              << "  --pass <password>    Login password\n"
              << "  --shards <n>         Number of shards (default: 4)\n"
              << "  --mcast-group <addr> Multicast group (default: 239.255.0.1)\n"
              << "  --mcast-port <port>  Multicast port (default: 30001)\n"
              << "  --recovery-port <p>  TCP recovery port (default: 30002)\n"
              << "  --help               Show this help\n";
}

ExchangeId parseExchangeId(const std::string& name) {
    if (name == "nyse") return ExchangeId::NYSE;
    if (name == "nasdaq") return ExchangeId::NASDAQ;
    if (name == "cme") return ExchangeId::CME;
    return ExchangeId::UNKNOWN;
}

int main(int argc, char* argv[]) {
    // Default configuration
    ExchangeId exchangeId = ExchangeId::NYSE;
    SessionConfig sessionConfig{
        .host = "127.0.0.1",
        .port = 12345,
        .username = "user",
        .password = "pass",
        .heartbeatIntervalMs = 1000,
        .connectTimeoutMs = 5000,
        .loginTimeoutMs = 5000,
        .reconnectDelayMs = 1000,
        .maxReconnectAttempts = 10,
        .autoReconnect = true
    };
    
    FeedHandlerConfig handlerConfig{
        .numShards = 4,
        .startCpuCore = 1,
        .messageStoreSize = 1ULL << 30,  // 1GB
        .multicastConfig = {
            .groupAddress = "239.255.0.1",
            .port = 30001,
            .interfaceAddress = "0.0.0.0",
            .ttl = 1,
            .loopback = false,
            .sendBufferSize = 16 * 1024 * 1024,
            .batchSize = 64
        },
        .recoveryConfig = {
            .port = 30002,
            .bindAddress = "0.0.0.0",
            .maxClients = 100,
            .sendBufferSize = 4 * 1024 * 1024,
            .recvBufferSize = 64 * 1024,
            .maxMessagesPerRequest = 100000
        }
    };

    // Parse command line arguments
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        
        if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--exchange" && i + 1 < argc) {
            exchangeId = parseExchangeId(argv[++i]);
        } else if (arg == "--host" && i + 1 < argc) {
            sessionConfig.host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            sessionConfig.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--user" && i + 1 < argc) {
            sessionConfig.username = argv[++i];
        } else if (arg == "--pass" && i + 1 < argc) {
            sessionConfig.password = argv[++i];
        } else if (arg == "--shards" && i + 1 < argc) {
            handlerConfig.numShards = static_cast<uint32_t>(std::stoi(argv[++i]));
        } else if (arg == "--mcast-group" && i + 1 < argc) {
            handlerConfig.multicastConfig.groupAddress = argv[++i];
        } else if (arg == "--mcast-port" && i + 1 < argc) {
            handlerConfig.multicastConfig.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--recovery-port" && i + 1 < argc) {
            handlerConfig.recoveryConfig.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        }
    }

    // Validate exchange
    auto* plugin = ExchangePluginRegistry::instance().getPlugin(exchangeId);
    if (!plugin) {
        std::cerr << "Error: Unknown or unsupported exchange\n";
        return 1;
    }

    std::cout << "Starting Market Data Handler\n"
              << "  Exchange: " << plugin->getInfo().name << "\n"
              << "  Shards: " << handlerConfig.numShards << "\n"
              << "  Multicast: " << handlerConfig.multicastConfig.groupAddress 
              << ":" << handlerConfig.multicastConfig.port << "\n"
              << "  Recovery: " << handlerConfig.recoveryConfig.bindAddress
              << ":" << handlerConfig.recoveryConfig.port << "\n";

    // Setup signal handlers
    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);

    // Create feed handler
    FeedHandler handler;
    
    bool ok = handler.init(
        handlerConfig,
        [&plugin, &sessionConfig]() {
            auto session = plugin->createSession();
            session->configure(sessionConfig);
            session->setCallbacks({
                .onStateChange = [](SessionState state) {
                    std::cout << "Session state: " << static_cast<int>(state) << "\n";
                },
                .onMessage = nullptr,  // Handled internally
                .onError = [](ErrorCode code, const std::string& msg) {
                    std::cerr << "Session error: " << static_cast<int>(code) 
                             << " - " << msg << "\n";
                },
                .onSequenceGap = [](SeqNum seq) {
                    std::cout << "Gap detected at: " << seq << "\n";
                }
            });
            return session;
        },
        [&plugin]() {
            return plugin->createParser();
        }
    );

    if (!ok) {
        std::cerr << "Failed to initialize feed handler\n";
        return 1;
    }

    // Initialize metrics with Prometheus exporter
    auto& collector = MetricsCollector::instance();
    collector.initialize(
        "market-data-handler",           // Service name
        "localhost:4317",                // OTel endpoint (for Phase 2)
        handlerConfig.numShards          // Shard count
    );
    
    // Start Prometheus /metrics endpoint on port 9090
    collector.initializePrometheus(9090);
    std::cout << "Prometheus metrics available at http://localhost:9090/metrics\n";
    
    // Start async exporter thread (every 10 seconds)
    collector.startExporter(10000);

    // Connect to exchange
    std::cout << "Connecting to exchange...\n";
    if (!handler.connectAll()) {
        std::cerr << "Failed to connect to exchange\n";
        return 1;
    }

    std::cout << "Connected and logged in. Starting feed handler...\n";
    handler.start();

    // Stats printing loop
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        handler.printStats();
    }

    std::cout << "\nShutting down...\n";
    handler.disconnectAll();
    handler.stop();
    collector.shutdown();

    std::cout << "Final stats:\n";
    handler.printStats();

    return 0;
}
