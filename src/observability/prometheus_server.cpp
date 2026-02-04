#include "prometheus_server.h"
#include <iostream>
#include <sstream>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

namespace mdh {

PrometheusServer::PrometheusServer(uint16_t port)
    : port_(port) {
}

PrometheusServer::~PrometheusServer() {
    stop();
}

void PrometheusServer::start(MetricsCallback metricsCallback) {
    if (running_.load(std::memory_order_acquire)) {
        return;  // Already running
    }
    
    metricsCallback_ = metricsCallback;
    running_.store(true, std::memory_order_release);
    
    serverThread_ = std::thread([this]() {
        serverLoop();
    });
    
    std::cout << "[Prometheus] Server started on port " << port_ << std::endl;
}

void PrometheusServer::stop() {
    running_.store(false, std::memory_order_release);
    
    // Close server socket to interrupt accept()
    if (serverSocket_ >= 0) {
        close(serverSocket_);
        serverSocket_ = -1;
    }
    
    if (serverThread_.joinable()) {
        serverThread_.join();
    }
}

void PrometheusServer::serverLoop() {
    // Create server socket
    serverSocket_ = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket_ < 0) {
        std::cerr << "[Prometheus] Failed to create socket: " << strerror(errno) << std::endl;
        return;
    }
    
    // Allow reuse of port
    int optval = 1;
    setsockopt(serverSocket_, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
    
    // Bind to port
    struct sockaddr_in serverAddr;
    std::memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    serverAddr.sin_port = htons(port_);
    
    if (bind(serverSocket_, (struct sockaddr *)&serverAddr, sizeof(serverAddr)) < 0) {
        std::cerr << "[Prometheus] Failed to bind to port " << port_ << ": " 
                  << strerror(errno) << std::endl;
        close(serverSocket_);
        return;
    }
    
    // Listen for connections
    if (listen(serverSocket_, 5) < 0) {
        std::cerr << "[Prometheus] Failed to listen: " << strerror(errno) << std::endl;
        close(serverSocket_);
        return;
    }
    
    std::cout << "[Prometheus] Listening on port " << port_ << std::endl;
    
    // Accept connections
    while (running_.load(std::memory_order_acquire)) {
        struct sockaddr_in clientAddr;
        socklen_t clientAddrLen = sizeof(clientAddr);
        
        int clientSocket = accept(serverSocket_, (struct sockaddr *)&clientAddr, &clientAddrLen);
        if (clientSocket < 0) {
            if (running_.load(std::memory_order_acquire)) {
                std::cerr << "[Prometheus] Accept failed: " << strerror(errno) << std::endl;
            }
            break;
        }
        
        handleClient(clientSocket);
    }
    
    close(serverSocket_);
    serverSocket_ = -1;
}

void PrometheusServer::handleClient(int clientSocket) {
    // Read HTTP request (simplified - just look for GET /metrics)
    char buffer[4096] = {0};
    ssize_t bytesRead = recv(clientSocket, buffer, sizeof(buffer) - 1, 0);
    
    if (bytesRead <= 0) {
        close(clientSocket);
        return;
    }
    
    // Check if it's a GET request
    std::string request(buffer);
    if (request.find("GET") == std::string::npos) {
        // Return 405 Method Not Allowed
        const char* response = "HTTP/1.1 405 Method Not Allowed\r\n"
                             "Content-Type: text/plain\r\n"
                             "Content-Length: 18\r\n"
                             "\r\n"
                             "Method Not Allowed";
        send(clientSocket, response, strlen(response), 0);
        close(clientSocket);
        return;
    }
    
    // Get metrics
    std::string metrics = metricsCallback_();
    
    // Build HTTP response
    std::ostringstream response;
    response << "HTTP/1.1 200 OK\r\n"
             << "Content-Type: text/plain; version=0.0.4\r\n"
             << "Content-Length: " << metrics.length() << "\r\n"
             << "Connection: close\r\n"
             << "\r\n"
             << metrics;
    
    std::string responseStr = response.str();
    send(clientSocket, responseStr.c_str(), responseStr.length(), 0);
    close(clientSocket);
}

} // namespace mdh
