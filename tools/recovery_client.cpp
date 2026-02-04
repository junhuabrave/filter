#include <iostream>
#include <cstring>
#include <cstdlib>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "core/types.h"
#include "sbe/normalized_message.h"
#include "recovery/recovery_server.h"  // For RecoveryRequest/Response structs

using namespace mdh;

void printUsage(const char* prog) {
    std::cerr << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --host <addr>     Recovery server host (default: 127.0.0.1)\n"
              << "  --port <port>     Recovery server port (default: 30002)\n"
              << "  --start <seq>     Start sequence number\n"
              << "  --end <seq>       End sequence number\n"
              << "  --verbose         Print message details\n"
              << "  --help            Show this help\n";
}

void printMessage(const NormalizedMessage& msg) {
    std::cout << "  Seq=" << msg.header.seqNum
              << " Type=" << msg.header.templateId
              << " Exchange=" << static_cast<int>(msg.header.exchangeId)
              << " SendTime=" << msg.header.sendingTime;
    
    switch (msg.getTemplateId()) {
        case TemplateId::TRADE:
            std::cout << " TRADE symbol=" << std::string(msg.body.trade.symbol.data, 8)
                      << " price=" << msg.body.trade.price.toDouble()
                      << " qty=" << msg.body.trade.quantity.value;
            break;
        case TemplateId::QUOTE:
            std::cout << " QUOTE symbol=" << std::string(msg.body.quote.symbol.data, 8)
                      << " bid=" << msg.body.quote.bidPrice.toDouble()
                      << " ask=" << msg.body.quote.askPrice.toDouble();
            break;
        case TemplateId::ORDER_ADD:
            std::cout << " ORDER_ADD id=" << msg.body.orderAdd.orderId
                      << " price=" << msg.body.orderAdd.price.toDouble();
            break;
        default:
            std::cout << " (other)";
            break;
    }
    std::cout << "\n";
}

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    uint16_t port = 30002;
    SeqNum startSeq = 1;
    SeqNum endSeq = 10;
    bool verbose = false;

    // Parse arguments
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--start" && i + 1 < argc) {
            startSeq = std::stoull(argv[++i]);
        } else if (arg == "--end" && i + 1 < argc) {
            endSeq = std::stoull(argv[++i]);
        } else if (arg == "--verbose" || arg == "-v") {
            verbose = true;
        }
    }

    std::cout << "Connecting to recovery server at " << host << ":" << port << "\n";
    std::cout << "Requesting sequences " << startSeq << " - " << endSeq << "\n\n";

    // Create socket
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        std::cerr << "Failed to create socket: " << strerror(errno) << "\n";
        return 1;
    }

    // Connect
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

    if (connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Failed to connect: " << strerror(errno) << "\n";
        close(sock);
        return 1;
    }

    // Configure socket
    int opt = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

    // Send recovery request
    RecoveryRequest request;
    request.magic = 0x52455130;
    request.version = 1;
    request.startSeqNum = startSeq;
    request.endSeqNum = endSeq;
    request.maxMessages = 100000;
    request.reserved = 0;

    if (send(sock, &request, sizeof(request), 0) != sizeof(request)) {
        std::cerr << "Failed to send request: " << strerror(errno) << "\n";
        close(sock);
        return 1;
    }

    std::cout << "Request sent, waiting for response...\n\n";

    // Receive response header
    RecoveryResponse response;
    ssize_t n = recv(sock, &response, sizeof(response), MSG_WAITALL);
    if (n != sizeof(response)) {
        std::cerr << "Failed to receive response header: " << strerror(errno) << "\n";
        close(sock);
        return 1;
    }

    // Validate response
    if (response.magic != 0x52455330) {
        std::cerr << "Invalid response magic: 0x" << std::hex << response.magic << "\n";
        close(sock);
        return 1;
    }

    std::cout << "=== Recovery Response ===\n";
    std::cout << "Status: " << (response.status == ErrorCode::OK ? "OK" : "FAILED") << "\n";
    std::cout << "Sequence range: " << response.startSeqNum << " - " << response.endSeqNum << "\n";
    std::cout << "Message count: " << response.messageCount << "\n";
    std::cout << "Total bytes: " << response.totalBytes << "\n\n";

    if (response.status != ErrorCode::OK) {
        std::cerr << "Recovery failed with error code: " << static_cast<int>(response.status) << "\n";
        close(sock);
        return 1;
    }

    // Receive message payload
    if (response.totalBytes > 0) {
        std::vector<char> buffer(response.totalBytes);
        size_t received = 0;
        
        while (received < response.totalBytes) {
            n = recv(sock, buffer.data() + received, response.totalBytes - received, 0);
            if (n <= 0) {
                std::cerr << "Failed to receive messages: " << strerror(errno) << "\n";
                close(sock);
                return 1;
            }
            received += n;
        }

        std::cout << "=== Recovered Messages ===\n";
        
        // Parse messages from buffer
        size_t offset = 0;
        uint32_t msgCount = 0;
        
        while (offset < response.totalBytes) {
            // Read message store header
            auto* storeHdr = reinterpret_cast<MessageRingBuffer::MessageHeader*>(
                buffer.data() + offset);
            
            // Parse normalized message
            NormalizedMessage msg;
            if (NormalizedMessage::deserialize(
                    buffer.data() + offset + MessageRingBuffer::HEADER_SIZE,
                    storeHdr->length, msg)) {
                
                if (verbose) {
                    printMessage(msg);
                } else {
                    std::cout << "  Seq " << msg.header.seqNum << "\n";
                }
                ++msgCount;
            }
            
            size_t alignedSize = (MessageRingBuffer::HEADER_SIZE + storeHdr->length + 7) & ~7;
            offset += alignedSize;
        }

        std::cout << "\nTotal messages recovered: " << msgCount << "\n";
    }

    close(sock);
    std::cout << "\nDone.\n";
    return 0;
}
