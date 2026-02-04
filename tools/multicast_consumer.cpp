#include <iostream>
#include <cstring>
#include <cstdlib>
#include <csignal>
#include <atomic>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "core/types.h"
#include "sbe/normalized_message.h"
#include "transport/multicast_publisher.h"  // For DatagramHeader

using namespace mdh;

std::atomic<bool> g_running{true};

void signalHandler(int) {
    g_running.store(false, std::memory_order_release);
}

void printUsage(const char* prog) {
    std::cerr << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --group <addr>    Multicast group (default: 239.255.0.1)\n"
              << "  --port <port>     Multicast port (default: 30001)\n"
              << "  --interface <ip>  Interface to bind (default: 0.0.0.0)\n"
              << "  --verbose         Print message details\n"
              << "  --stats-only      Only print periodic stats\n"
              << "  --help            Show this help\n";
}

void printMessage(const NormalizedMessage& msg) {
    std::cout << "Seq=" << msg.header.seqNum
              << " Type=" << msg.header.templateId
              << " Latency=" << (nowNanos() - msg.header.sendingTime) / 1000 << "us";
    
    switch (msg.getTemplateId()) {
        case TemplateId::TRADE:
            std::cout << " TRADE " << std::string(msg.body.trade.symbol.data, 8)
                      << " " << msg.body.trade.price.toDouble()
                      << " x" << msg.body.trade.quantity.value;
            break;
        case TemplateId::QUOTE:
            std::cout << " QUOTE " << std::string(msg.body.quote.symbol.data, 8)
                      << " " << msg.body.quote.bidPrice.toDouble()
                      << "/" << msg.body.quote.askPrice.toDouble();
            break;
        case TemplateId::ORDER_ADD:
            std::cout << " ORDER_ADD id=" << msg.body.orderAdd.orderId;
            break;
        default:
            std::cout << " (type " << msg.header.templateId << ")";
            break;
    }
    std::cout << "\n";
}

int main(int argc, char* argv[]) {
    std::string group = "239.255.0.1";
    uint16_t port = 30001;
    std::string interface = "0.0.0.0";
    bool verbose = false;
    bool statsOnly = false;

    // Parse arguments
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--group" && i + 1 < argc) {
            group = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--interface" && i + 1 < argc) {
            interface = argv[++i];
        } else if (arg == "--verbose" || arg == "-v") {
            verbose = true;
        } else if (arg == "--stats-only") {
            statsOnly = true;
        }
    }

    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);

    std::cout << "Joining multicast group " << group << ":" << port << "\n";
    std::cout << "Press Ctrl+C to stop\n\n";

    // Create socket
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        std::cerr << "Failed to create socket: " << strerror(errno) << "\n";
        return 1;
    }

    // Allow multiple receivers on same host
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif

    // Increase receive buffer
    int bufSize = 16 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));

    // Bind to port
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Failed to bind: " << strerror(errno) << "\n";
        close(sock);
        return 1;
    }

    // Join multicast group
    struct ip_mreq mreq;
    inet_pton(AF_INET, group.c_str(), &mreq.imr_multiaddr);
    inet_pton(AF_INET, interface.c_str(), &mreq.imr_interface);

    if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        std::cerr << "Failed to join multicast group: " << strerror(errno) << "\n";
        close(sock);
        return 1;
    }

    // Receive loop
    char buffer[65536];
    uint64_t totalMessages = 0;
    uint64_t totalDatagrams = 0;
    uint64_t totalBytes = 0;
    uint64_t gaps = 0;
    SeqNum expectedSeq = 0;
    SeqNum lastSeq = 0;
    
    auto lastStats = std::chrono::steady_clock::now();

    while (g_running.load(std::memory_order_relaxed)) {
        ssize_t n = recv(sock, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            if (errno == EINTR) continue;
            break;
        }

        totalBytes += n;
        ++totalDatagrams;

        // Parse datagram header
        if (static_cast<size_t>(n) < sizeof(DatagramHeader)) {
            std::cerr << "Short datagram: " << n << " bytes\n";
            continue;
        }

        auto* hdr = reinterpret_cast<DatagramHeader*>(buffer);
        if (hdr->magic != 0x4D444831) {
            std::cerr << "Invalid magic: 0x" << std::hex << hdr->magic << std::dec << "\n";
            continue;
        }

        // Check for gaps
        if (expectedSeq > 0 && hdr->firstSeqNum > expectedSeq) {
            gaps += hdr->firstSeqNum - expectedSeq;
            if (!statsOnly) {
                std::cerr << "GAP: expected " << expectedSeq 
                          << ", got " << hdr->firstSeqNum 
                          << " (missing " << (hdr->firstSeqNum - expectedSeq) << ")\n";
            }
        }

        // Parse messages
        size_t offset = sizeof(DatagramHeader);
        for (uint16_t i = 0; i < hdr->count && offset < static_cast<size_t>(n); ++i) {
            NormalizedMessage msg;
            if (!NormalizedMessage::deserialize(buffer + offset, n - offset, msg)) {
                std::cerr << "Failed to parse message at offset " << offset << "\n";
                break;
            }

            lastSeq = msg.header.seqNum;
            ++totalMessages;

            if (verbose && !statsOnly) {
                printMessage(msg);
            }

            offset += msg.totalSize();
        }

        expectedSeq = lastSeq + 1;

        // Print stats every second
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - lastStats).count() >= 1) {
            std::cout << "Messages: " << totalMessages 
                      << " | Datagrams: " << totalDatagrams
                      << " | Bytes: " << totalBytes
                      << " | Gaps: " << gaps
                      << " | Last seq: " << lastSeq << "\n";
            lastStats = now;
        }
    }

    // Leave multicast group
    setsockopt(sock, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
    close(sock);

    std::cout << "\n=== Final Stats ===\n";
    std::cout << "Total messages: " << totalMessages << "\n";
    std::cout << "Total datagrams: " << totalDatagrams << "\n";
    std::cout << "Total bytes: " << totalBytes << "\n";
    std::cout << "Total gaps: " << gaps << "\n";

    return 0;
}
