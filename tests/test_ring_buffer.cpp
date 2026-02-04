#include <gtest/gtest.h>
#include <string>
#include <cstring>
#include "utils/ring_buffer.h"

using namespace mdh;

TEST(MessageRingBufferTest, StoreAndRetrieve) {
    MessageRingBuffer buffer(1024 * 1024);  // 1MB
    
    const char* msg1 = "Hello, World!";
    const char* msg2 = "Test message 2";
    
    EXPECT_TRUE(buffer.store(1, msg1, strlen(msg1)));
    EXPECT_TRUE(buffer.store(2, msg2, strlen(msg2)));
    
    EXPECT_EQ(buffer.getMinSeqNum(), 1);
    EXPECT_EQ(buffer.getMaxSeqNum(), 2);
    
    char retrieved[256];
    size_t len;
    
    EXPECT_TRUE(buffer.retrieve(1, retrieved, len, sizeof(retrieved)));
    EXPECT_EQ(len, strlen(msg1));
    EXPECT_EQ(std::string(retrieved, len), msg1);
    
    EXPECT_TRUE(buffer.retrieve(2, retrieved, len, sizeof(retrieved)));
    EXPECT_EQ(len, strlen(msg2));
    EXPECT_EQ(std::string(retrieved, len), msg2);
}

TEST(MessageRingBufferTest, OutOfRange) {
    MessageRingBuffer buffer(1024);
    
    buffer.store(100, "test", 4);
    
    char retrieved[256];
    size_t len;
    
    EXPECT_FALSE(buffer.retrieve(99, retrieved, len, sizeof(retrieved)));
    EXPECT_FALSE(buffer.retrieve(101, retrieved, len, sizeof(retrieved)));
}

TEST(MessageRingBufferTest, RangeRetrieval) {
    MessageRingBuffer buffer(1024 * 1024);
    
    // Store multiple messages
    for (SeqNum seq = 1; seq <= 10; ++seq) {
        std::string msg = "Message-" + std::to_string(seq);
        buffer.store(seq, msg.c_str(), msg.length());
    }
    
    char outBuffer[4096];
    size_t bytesRetrieved = buffer.retrieveRange(3, 7, outBuffer, sizeof(outBuffer));
    
    EXPECT_GT(bytesRetrieved, 0);
    
    // Parse retrieved messages
    size_t offset = 0;
    SeqNum expectedSeq = 3;
    while (offset < bytesRetrieved) {
        auto* hdr = reinterpret_cast<MessageRingBuffer::MessageHeader*>(outBuffer + offset);
        EXPECT_EQ(hdr->seqNum, expectedSeq);
        
        size_t alignedSize = (MessageRingBuffer::HEADER_SIZE + hdr->length + 7) & ~7;
        offset += alignedSize;
        ++expectedSeq;
    }
    
    EXPECT_EQ(expectedSeq, 8);  // Retrieved 3, 4, 5, 6, 7
}

TEST(MessageRingBufferTest, Wraparound) {
    MessageRingBuffer buffer(1024);  // Small buffer to force wraparound
    
    // Fill buffer multiple times with larger messages
    for (SeqNum seq = 1; seq <= 100; ++seq) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Message-%03lu-padding-to-make-it-bigger", seq);
        buffer.store(seq, msg, strlen(msg));
    }
    
    char retrieved[256];
    size_t len;
    
    // Recent messages should be retrievable
    EXPECT_TRUE(buffer.retrieve(100, retrieved, len, sizeof(retrieved)));
    
    // Very old messages should be gone (check minSeqNum)
    SeqNum minSeq = buffer.getMinSeqNum();
    EXPECT_GT(minSeq, 1);  // Some messages should have been evicted
}
