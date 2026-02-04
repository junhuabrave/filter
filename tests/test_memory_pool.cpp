#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include <chrono>
#include "utils/memory_pool.h"

using namespace mdh;

class MemoryPoolTest : public ::testing::Test {
protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(MemoryPoolTest, BasicAllocation) {
    // Use small config for fast tests
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) {
        c = 64;  // Small pool for testing
    }
    MemoryPool pool(config);
    
    // Allocate various sizes
    auto* buf64 = pool.allocate(64);
    auto* buf128 = pool.allocate(100);  // Should get 128-byte buffer
    auto* buf1k = pool.allocate(1000);  // Should get 1024-byte buffer
    
    ASSERT_NE(buf64, nullptr);
    ASSERT_NE(buf128, nullptr);
    ASSERT_NE(buf1k, nullptr);
    
    EXPECT_GE(buf64->capacity, 64u);
    EXPECT_GE(buf128->capacity, 128u);
    EXPECT_GE(buf1k->capacity, 1024u);
    
    // Release back to pool
    buf64->release();
    buf128->release();
    buf1k->release();
}

TEST_F(MemoryPoolTest, SizeClasses) {
    EXPECT_EQ(MemoryPool::getSizeClass(1), 0u);
    EXPECT_EQ(MemoryPool::getSizeClass(64), 0u);
    EXPECT_EQ(MemoryPool::getSizeClass(65), 1u);
    EXPECT_EQ(MemoryPool::getSizeClass(128), 1u);
    EXPECT_EQ(MemoryPool::getSizeClass(129), 2u);
    EXPECT_EQ(MemoryPool::getSizeClass(65536), 10u);
    
    EXPECT_EQ(MemoryPool::getClassSize(0), 64u);
    EXPECT_EQ(MemoryPool::getClassSize(1), 128u);
    EXPECT_EQ(MemoryPool::getClassSize(10), 65536u);
}

TEST_F(MemoryPoolTest, ReuseAfterRelease) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    
    auto* buf1 = pool.allocate(64);
    ASSERT_NE(buf1, nullptr);
    void* ptr1 = buf1->data;
    
    buf1->release();
    
    auto* buf2 = pool.allocate(64);
    ASSERT_NE(buf2, nullptr);
    
    // Should get the same buffer back (LIFO free list)
    EXPECT_EQ(buf2->data, ptr1);
    
    buf2->release();
}

TEST_F(MemoryPoolTest, WriteAndRead) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    
    auto* buf = pool.allocate(256);
    ASSERT_NE(buf, nullptr);
    
    // Write data
    const char* testData = "Hello, zero-copy world!";
    size_t len = strlen(testData) + 1;
    memcpy(buf->data, testData, len);
    buf->setSize(len);
    
    EXPECT_EQ(buf->size, len);
    EXPECT_STREQ(reinterpret_cast<const char*>(buf->data), testData);
    
    buf->release();
}

TEST_F(MemoryPoolTest, PooledMessageRAII) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    
    {
        PooledMessage msg(pool.allocate(128));
        ASSERT_TRUE(msg);
        
        memcpy(msg.data(), "test", 5);
        msg.setSize(5);
        
        EXPECT_EQ(msg.size(), 5u);
    }
    // Buffer should be automatically released when msg goes out of scope
    
    // Verify we can allocate again
    auto* buf = pool.allocate(128);
    EXPECT_NE(buf, nullptr);
    buf->release();
}

TEST_F(MemoryPoolTest, PooledMessageMove) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    
    PooledMessage msg1(pool.allocate(256));
    ASSERT_TRUE(msg1);
    
    memcpy(msg1.data(), "original", 9);
    msg1.setSize(9);
    
    void* origData = msg1.data();
    
    // Move to new message
    PooledMessage msg2 = std::move(msg1);
    
    EXPECT_FALSE(msg1);  // msg1 should be empty
    EXPECT_TRUE(msg2);
    EXPECT_EQ(msg2.data(), origData);  // Same underlying buffer
    EXPECT_EQ(msg2.size(), 9u);
}

TEST_F(MemoryPoolTest, ZeroCopyQueue) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    ZeroCopyQueue<1024> queue;
    
    // Push buffers
    for (int i = 0; i < 10; ++i) {
        auto* buf = pool.allocate(64);
        ASSERT_NE(buf, nullptr);
        buf->data[0] = static_cast<uint8_t>(i);
        buf->setSize(1);
        EXPECT_TRUE(queue.push(buf));
    }
    
    EXPECT_EQ(queue.size(), 10u);
    
    // Pop and verify
    for (int i = 0; i < 10; ++i) {
        auto* buf = queue.pop();
        ASSERT_NE(buf, nullptr);
        EXPECT_EQ(buf->data[0], static_cast<uint8_t>(i));
        buf->release();
    }
    
    EXPECT_TRUE(queue.empty());
}

TEST_F(MemoryPoolTest, ZeroCopyQueueBatch) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 128;
    MemoryPool pool(config);
    ZeroCopyQueue<1024> queue;
    
    // Push 100 buffers
    for (int i = 0; i < 100; ++i) {
        auto* buf = pool.allocate(128);
        ASSERT_NE(buf, nullptr);
        *reinterpret_cast<int*>(buf->data) = i;
        queue.push(buf);
    }
    
    // Pop in batches
    PooledBuffer* batch[32];
    size_t total = 0;
    
    while (!queue.empty()) {
        size_t count = queue.popBatch(batch, 32);
        for (size_t i = 0; i < count; ++i) {
            EXPECT_EQ(*reinterpret_cast<int*>(batch[i]->data), static_cast<int>(total + i));
            batch[i]->release();
        }
        total += count;
    }
    
    EXPECT_EQ(total, 100u);
}

TEST_F(MemoryPoolTest, MultithreadedProducerConsumer) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 1024;
    MemoryPool pool(config);
    ZeroCopyQueue<65536> queue;
    
    constexpr int NUM_MESSAGES = 100000;
    std::atomic<int> produced{0};
    std::atomic<int> consumed{0};
    std::atomic<bool> done{false};
    
    // Producer thread
    std::thread producer([&]() {
        for (int i = 0; i < NUM_MESSAGES; ++i) {
            auto* buf = pool.allocate(64);
            while (!buf) {
                std::this_thread::yield();
                buf = pool.allocate(64);
            }
            *reinterpret_cast<int*>(buf->data) = i;
            buf->setSize(sizeof(int));
            
            while (!queue.push(buf)) {
                std::this_thread::yield();
            }
            produced.fetch_add(1, std::memory_order_relaxed);
        }
        done.store(true, std::memory_order_release);
    });
    
    // Consumer thread
    std::thread consumer([&]() {
        int expected = 0;
        while (!done.load(std::memory_order_acquire) || !queue.empty()) {
            auto* buf = queue.pop();
            if (buf) {
                EXPECT_EQ(*reinterpret_cast<int*>(buf->data), expected++);
                buf->release();
                consumed.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
            }
        }
    });
    
    producer.join();
    consumer.join();
    
    EXPECT_EQ(produced.load(), NUM_MESSAGES);
    EXPECT_EQ(consumed.load(), NUM_MESSAGES);
}

TEST_F(MemoryPoolTest, Throughput) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 256;
    MemoryPool pool(config);
    
    constexpr int ITERATIONS = 1000000;
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < ITERATIONS; ++i) {
        auto* buf = pool.allocate(64);
        buf->release();
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    
    double nsPerOp = static_cast<double>(ns) / ITERATIONS;
    double opsPerSec = 1e9 / nsPerOp;
    
    printf("Memory pool throughput: %.1f ns/alloc+free, %.1fM ops/sec\n", 
           nsPerOp, opsPerSec / 1e6);
    
    // Should be faster than 500ns per alloc+free (relaxed for sandbox)
    EXPECT_LT(nsPerOp, 500.0);
}

TEST_F(MemoryPoolTest, VariableSizeMessages) {
    MemoryPool::Config config;
    for (auto& c : config.buffersPerClass) c = 64;
    MemoryPool pool(config);
    ZeroCopyQueue<1024> queue;
    
    // Simulate variable-size market data messages
    struct SmallTrade {
        uint64_t timestamp;
        uint32_t symbol;
        int32_t price;
        uint32_t size;
    };  // 24 bytes
    
    struct LargeOrderBook {
        uint64_t timestamp;
        uint32_t symbol;
        int32_t bids[100];
        int32_t asks[100];
        uint32_t bidSizes[100];
        uint32_t askSizes[100];
    };  // 1608 bytes
    
    // Allocate small message
    auto* small = pool.allocate(sizeof(SmallTrade));
    ASSERT_NE(small, nullptr);
    EXPECT_GE(small->capacity, sizeof(SmallTrade));
    auto* trade = small->as<SmallTrade>();
    trade->timestamp = 1234567890;
    trade->symbol = 42;
    trade->price = 10050;
    trade->size = 100;
    small->setSize(sizeof(SmallTrade));
    
    // Allocate large message
    auto* large = pool.allocate(sizeof(LargeOrderBook));
    ASSERT_NE(large, nullptr);
    EXPECT_GE(large->capacity, sizeof(LargeOrderBook));
    auto* book = large->as<LargeOrderBook>();
    book->timestamp = 1234567891;
    book->symbol = 42;
    large->setSize(sizeof(LargeOrderBook));
    
    // Queue them
    queue.push(small);
    queue.push(large);
    
    // Dequeue and process
    auto* msg1 = queue.pop();
    EXPECT_EQ(msg1->size, sizeof(SmallTrade));
    EXPECT_EQ(msg1->as<SmallTrade>()->price, 10050);
    
    auto* msg2 = queue.pop();
    EXPECT_EQ(msg2->size, sizeof(LargeOrderBook));
    EXPECT_EQ(msg2->as<LargeOrderBook>()->symbol, 42u);
    
    msg1->release();
    msg2->release();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
