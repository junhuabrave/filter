#pragma once

#include <atomic>
#include <array>
#include <cstddef>
#include <memory>
#include "core/types.h"

namespace mdh {

// Lock-free Single Producer Single Consumer queue
// Capacity must be power of 2
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) SPSCQueue {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of 2");
    static constexpr size_t MASK = Capacity - 1;

    struct alignas(CACHE_LINE_SIZE) PaddedAtomic {
        std::atomic<size_t> value{0};
        char padding[CACHE_LINE_SIZE - sizeof(std::atomic<size_t>)];
    };

    PaddedAtomic head_;
    PaddedAtomic tail_;
    alignas(CACHE_LINE_SIZE) std::array<T, Capacity> buffer_;

public:
    SPSCQueue() = default;
    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;

    bool push(const T& item) {
        const size_t head = head_.value.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & MASK;
        
        if (next == tail_.value.load(std::memory_order_acquire)) {
            return false;  // Queue full
        }
        
        buffer_[head] = item;
        head_.value.store(next, std::memory_order_release);
        return true;
    }

    bool push(T&& item) {
        const size_t head = head_.value.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & MASK;
        
        if (next == tail_.value.load(std::memory_order_acquire)) {
            return false;
        }
        
        buffer_[head] = std::move(item);
        head_.value.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& item) {
        const size_t tail = tail_.value.load(std::memory_order_relaxed);
        
        if (tail == head_.value.load(std::memory_order_acquire)) {
            return false;  // Queue empty
        }
        
        item = std::move(buffer_[tail]);
        tail_.value.store((tail + 1) & MASK, std::memory_order_release);
        return true;
    }

    // Batch pop for better throughput
    size_t popBatch(T* items, size_t maxCount) {
        const size_t tail = tail_.value.load(std::memory_order_relaxed);
        const size_t head = head_.value.load(std::memory_order_acquire);
        
        if (tail == head) return 0;
        
        size_t available = (head >= tail) ? (head - tail) : (Capacity - tail + head);
        size_t count = std::min(available, maxCount);
        
        for (size_t i = 0; i < count; ++i) {
            items[i] = std::move(buffer_[(tail + i) & MASK]);
        }
        
        tail_.value.store((tail + count) & MASK, std::memory_order_release);
        return count;
    }

    size_t size() const {
        const size_t head = head_.value.load(std::memory_order_acquire);
        const size_t tail = tail_.value.load(std::memory_order_acquire);
        return (head >= tail) ? (head - tail) : (Capacity - tail + head);
    }

    bool empty() const {
        return head_.value.load(std::memory_order_acquire) == 
               tail_.value.load(std::memory_order_acquire);
    }

    static constexpr size_t capacity() { return Capacity; }
};

// Lock-free Multi Producer Single Consumer queue using CAS
// 
// WARNING: Raw pointer API transfers ownership. Caller must ensure:
// - Pushed items remain valid until popped
// - Popped items are properly deleted
// Use unique_ptr overloads for safer memory management.
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) MPSCQueue {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of 2");
    static constexpr size_t MASK = Capacity - 1;

    struct alignas(CACHE_LINE_SIZE) PaddedAtomic {
        std::atomic<size_t> value{0};
        char padding[CACHE_LINE_SIZE - sizeof(std::atomic<size_t>)];
    };

    PaddedAtomic head_;
    PaddedAtomic tail_;
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<T*>, Capacity> buffer_;

public:
    MPSCQueue() {
        for (auto& slot : buffer_) {
            slot.store(nullptr, std::memory_order_relaxed);
        }
    }

    ~MPSCQueue() {
        // Drain remaining items to prevent leaks
        T* item;
        while ((item = pop()) != nullptr) {
            delete item;
        }
    }

    // ========== Raw pointer API (fastest, zero overhead) ==========
    
    bool push(T* item) {
        size_t head = head_.value.load(std::memory_order_relaxed);
        
        while (true) {
            size_t next = (head + 1) & MASK;
            if (next == tail_.value.load(std::memory_order_acquire)) {
                return false;  // Full
            }
            
            if (head_.value.compare_exchange_weak(head, next,
                    std::memory_order_acq_rel, std::memory_order_relaxed)) {
                buffer_[head].store(item, std::memory_order_release);
                return true;
            }
        }
    }

    T* pop() {
        const size_t tail = tail_.value.load(std::memory_order_relaxed);
        
        if (tail == head_.value.load(std::memory_order_acquire)) {
            return nullptr;
        }
        
        T* item = buffer_[tail].load(std::memory_order_acquire);
        if (item == nullptr) {
            return nullptr;  // Producer hasn't finished writing
        }
        
        buffer_[tail].store(nullptr, std::memory_order_relaxed);
        tail_.value.store((tail + 1) & MASK, std::memory_order_release);
        return item;
    }

    // ========== unique_ptr API (safe, minimal overhead) ==========
    
    bool push(std::unique_ptr<T> item) {
        if (push(item.get())) {
            item.release();  // Transfer ownership to queue
            return true;
        }
        return false;
    }

    std::unique_ptr<T> pop_unique() {
        return std::unique_ptr<T>(pop());
    }
};

}  // namespace mdh
