#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include "core/types.h"

namespace mdh {

// Lock-free ring buffer for message storage (recovery/replay)
// Stores variable-length messages with sequence numbers
class MessageRingBuffer {
public:
    struct MessageHeader {
        SeqNum seqNum;
        uint32_t length;
        uint32_t checksum;
    };

    static constexpr size_t HEADER_SIZE = sizeof(MessageHeader);

private:
    const size_t capacity_;
    const size_t mask_;
    std::unique_ptr<char[]> buffer_;
    
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> writePos_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> readPos_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<SeqNum> minSeqNum_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<SeqNum> maxSeqNum_{0};

    static uint32_t computeChecksum(const char* data, size_t len) {
        uint32_t sum = 0;
        for (size_t i = 0; i < len; ++i) {
            sum = sum * 31 + static_cast<uint8_t>(data[i]);
        }
        return sum;
    }

public:
    explicit MessageRingBuffer(size_t capacityBytes)
        : capacity_(nextPowerOf2(capacityBytes))
        , mask_(capacity_ - 1)
        , buffer_(new char[capacity_]) {
        std::memset(buffer_.get(), 0, capacity_);
    }

    // Store message with sequence number
    bool store(SeqNum seqNum, const char* data, size_t length) {
        const size_t totalSize = HEADER_SIZE + length;
        const size_t alignedSize = (totalSize + 7) & ~7;  // 8-byte aligned
        
        size_t writePos = writePos_.load(std::memory_order_relaxed);
        size_t readPos = readPos_.load(std::memory_order_acquire);
        
        // Check if we have space
        size_t used = (writePos >= readPos) ? 
            (writePos - readPos) : (capacity_ - readPos + writePos);
        
        if (used + alignedSize > capacity_ - 64) {
            // Advance read pointer to make room (drop oldest)
            advanceReadPointer(alignedSize);
        }
        
        // Write header
        MessageHeader header{seqNum, static_cast<uint32_t>(length), 
                            computeChecksum(data, length)};
        writeBytes(writePos, reinterpret_cast<const char*>(&header), HEADER_SIZE);
        
        // Write data
        writeBytes(writePos + HEADER_SIZE, data, length);
        
        // Update positions
        size_t newWritePos = (writePos + alignedSize) & mask_;
        writePos_.store(newWritePos, std::memory_order_release);
        
        // Update sequence range
        SeqNum expectedMin = 0;
        minSeqNum_.compare_exchange_strong(expectedMin, seqNum, std::memory_order_acq_rel);
        
        SeqNum currentMax = maxSeqNum_.load(std::memory_order_relaxed);
        while (seqNum > currentMax) {
            if (maxSeqNum_.compare_exchange_weak(currentMax, seqNum, 
                    std::memory_order_acq_rel)) {
                break;
            }
        }
        
        return true;
    }

    // Retrieve message by sequence number (for recovery)
    bool retrieve(SeqNum seqNum, char* outData, size_t& outLength, size_t maxLength) {
        SeqNum minSeq = minSeqNum_.load(std::memory_order_acquire);
        SeqNum maxSeq = maxSeqNum_.load(std::memory_order_acquire);
        
        if (seqNum < minSeq || seqNum > maxSeq) {
            return false;  // Out of range
        }
        
        // Linear scan (can be optimized with index)
        size_t pos = readPos_.load(std::memory_order_acquire);
        size_t endPos = writePos_.load(std::memory_order_acquire);
        
        while (pos != endPos) {
            MessageHeader header;
            readBytes(pos, reinterpret_cast<char*>(&header), HEADER_SIZE);
            
            if (header.seqNum == seqNum) {
                if (header.length > maxLength) {
                    return false;
                }
                readBytes(pos + HEADER_SIZE, outData, header.length);
                outLength = header.length;
                
                // Verify checksum
                if (computeChecksum(outData, header.length) != header.checksum) {
                    return false;
                }
                return true;
            }
            
            size_t alignedSize = (HEADER_SIZE + header.length + 7) & ~7;
            pos = (pos + alignedSize) & mask_;
        }
        
        return false;
    }

    // Get range of messages for batch recovery
    size_t retrieveRange(SeqNum startSeq, SeqNum endSeq, 
                        char* outBuffer, size_t bufferSize) {
        size_t bytesWritten = 0;
        
        for (SeqNum seq = startSeq; seq <= endSeq && bytesWritten < bufferSize; ++seq) {
            size_t msgLen = 0;
            size_t remaining = bufferSize - bytesWritten - HEADER_SIZE;
            
            if (retrieve(seq, outBuffer + bytesWritten + HEADER_SIZE, msgLen, remaining)) {
                MessageHeader* hdr = reinterpret_cast<MessageHeader*>(
                    outBuffer + bytesWritten);
                hdr->seqNum = seq;
                hdr->length = static_cast<uint32_t>(msgLen);
                hdr->checksum = computeChecksum(outBuffer + bytesWritten + HEADER_SIZE, msgLen);
                
                size_t alignedSize = (HEADER_SIZE + msgLen + 7) & ~7;
                bytesWritten += alignedSize;
            }
        }
        
        return bytesWritten;
    }

    SeqNum getMinSeqNum() const { return minSeqNum_.load(std::memory_order_acquire); }
    SeqNum getMaxSeqNum() const { return maxSeqNum_.load(std::memory_order_acquire); }

private:
    static size_t nextPowerOf2(size_t n) {
        n--;
        n |= n >> 1;
        n |= n >> 2;
        n |= n >> 4;
        n |= n >> 8;
        n |= n >> 16;
        n |= n >> 32;
        return n + 1;
    }

    void writeBytes(size_t pos, const char* data, size_t len) {
        size_t firstPart = std::min(len, capacity_ - (pos & mask_));
        std::memcpy(buffer_.get() + (pos & mask_), data, firstPart);
        if (firstPart < len) {
            std::memcpy(buffer_.get(), data + firstPart, len - firstPart);
        }
    }

    void readBytes(size_t pos, char* data, size_t len) const {
        size_t firstPart = std::min(len, capacity_ - (pos & mask_));
        std::memcpy(data, buffer_.get() + (pos & mask_), firstPart);
        if (firstPart < len) {
            std::memcpy(data + firstPart, buffer_.get(), len - firstPart);
        }
    }

    void advanceReadPointer(size_t needed) {
        size_t pos = readPos_.load(std::memory_order_relaxed);
        size_t freed = 0;
        
        while (freed < needed) {
            MessageHeader header;
            readBytes(pos, reinterpret_cast<char*>(&header), HEADER_SIZE);
            
            size_t alignedSize = (HEADER_SIZE + header.length + 7) & ~7;
            pos = (pos + alignedSize) & mask_;
            freed += alignedSize;
            
            minSeqNum_.store(header.seqNum + 1, std::memory_order_release);
        }
        
        readPos_.store(pos, std::memory_order_release);
    }
};

}  // namespace mdh
