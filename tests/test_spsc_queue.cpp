#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include "utils/spsc_queue.h"

using namespace mdh;

TEST(SPSCQueueTest, BasicPushPop) {
    SPSCQueue<int, 16> queue;
    
    EXPECT_TRUE(queue.empty());
    EXPECT_EQ(queue.size(), 0);
    
    EXPECT_TRUE(queue.push(42));
    EXPECT_FALSE(queue.empty());
    EXPECT_EQ(queue.size(), 1);
    
    int value;
    EXPECT_TRUE(queue.pop(value));
    EXPECT_EQ(value, 42);
    EXPECT_TRUE(queue.empty());
}

TEST(SPSCQueueTest, Full) {
    SPSCQueue<int, 4> queue;  // Capacity 4, but usable is 3 (one slot reserved)
    
    EXPECT_TRUE(queue.push(1));
    EXPECT_TRUE(queue.push(2));
    EXPECT_TRUE(queue.push(3));
    EXPECT_FALSE(queue.push(4));  // Full
}

TEST(SPSCQueueTest, BatchPop) {
    SPSCQueue<int, 64> queue;
    
    for (int i = 0; i < 32; ++i) {
        queue.push(i);
    }
    
    int items[64];
    size_t count = queue.popBatch(items, 64);
    
    EXPECT_EQ(count, 32);
    for (int i = 0; i < 32; ++i) {
        EXPECT_EQ(items[i], i);
    }
    EXPECT_TRUE(queue.empty());
}

TEST(SPSCQueueTest, ConcurrentAccess) {
    SPSCQueue<uint64_t, 1024> queue;
    constexpr uint64_t COUNT = 100000;
    
    std::atomic<bool> done{false};
    std::atomic<uint64_t> sum{0};
    
    // Consumer thread
    std::thread consumer([&] {
        uint64_t localSum = 0;
        uint64_t received = 0;
        
        while (received < COUNT || !done.load()) {
            uint64_t value;
            if (queue.pop(value)) {
                localSum += value;
                ++received;
            }
        }
        
        // Drain remaining
        uint64_t value;
        while (queue.pop(value)) {
            localSum += value;
        }
        
        sum.store(localSum);
    });
    
    // Producer (main thread)
    uint64_t expectedSum = 0;
    for (uint64_t i = 0; i < COUNT; ++i) {
        while (!queue.push(i)) {
            std::this_thread::yield();
        }
        expectedSum += i;
    }
    
    done.store(true);
    consumer.join();
    
    EXPECT_EQ(sum.load(), expectedSum);
}

TEST(MPSCQueueTest, MultipleProducers) {
    MPSCQueue<int, 1024> queue;
    constexpr int NUM_PRODUCERS = 4;
    constexpr int ITEMS_PER_PRODUCER = 1000;
    
    std::vector<std::thread> producers;
    std::atomic<int> totalProduced{0};
    
    // Start producers
    for (int p = 0; p < NUM_PRODUCERS; ++p) {
        producers.emplace_back([&queue, &totalProduced, p] {
            for (int i = 0; i < ITEMS_PER_PRODUCER; ++i) {
                int* item = new int(p * ITEMS_PER_PRODUCER + i);
                while (!queue.push(item)) {
                    std::this_thread::yield();
                }
                totalProduced.fetch_add(1);
            }
        });
    }
    
    // Consumer
    int consumed = 0;
    std::vector<int> values;
    
    while (consumed < NUM_PRODUCERS * ITEMS_PER_PRODUCER) {
        int* item = queue.pop();
        if (item) {
            values.push_back(*item);
            delete item;
            ++consumed;
        }
    }
    
    for (auto& t : producers) {
        t.join();
    }
    
    EXPECT_EQ(values.size(), NUM_PRODUCERS * ITEMS_PER_PRODUCER);
    
    // Verify all values received (order may vary)
    std::sort(values.begin(), values.end());
    for (int i = 0; i < NUM_PRODUCERS * ITEMS_PER_PRODUCER; ++i) {
        EXPECT_EQ(values[i], i);
    }
}
