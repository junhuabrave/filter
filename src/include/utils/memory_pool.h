#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <cstddef>
#include <cassert>
#include <new>
#include <memory>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace mdh {

// =============================================================================
// Lock-free MPSC (Multi-Producer Single-Consumer) Free List
// Used for returning buffers from multiple consumers to a single pool
// Heap-allocated node pool to avoid stack overflow
// =============================================================================

template<typename T>
class MPSCFreeList {
    struct Node {
        T* item;
        std::atomic<Node*> next;
    };
    
    // Cache-line aligned head pointer
    alignas(64) std::atomic<Node*> head_{nullptr};
    
    // Pre-allocated node pool on heap to avoid stack overflow
    static constexpr size_t NODE_POOL_SIZE = 4096;  // Reduced from 65K
    std::unique_ptr<std::array<Node, NODE_POOL_SIZE>> nodePool_;
    alignas(64) std::atomic<size_t> nodeIdx_{0};
    
    Node* allocNode() {
        size_t idx = nodeIdx_.fetch_add(1, std::memory_order_relaxed);
        if (nodePool_ && idx < NODE_POOL_SIZE) {
            return &(*nodePool_)[idx];
        }
        // Fallback to heap (should be rare)
        return new Node();
    }
    
public:
    MPSCFreeList() : nodePool_(std::make_unique<std::array<Node, NODE_POOL_SIZE>>()) {}
    
    // Move-only
    MPSCFreeList(MPSCFreeList&&) = default;
    MPSCFreeList& operator=(MPSCFreeList&&) = default;
    MPSCFreeList(const MPSCFreeList&) = delete;
    MPSCFreeList& operator=(const MPSCFreeList&) = delete;
    
    void push(T* item) {
        Node* node = allocNode();
        node->item = item;
        Node* oldHead = head_.load(std::memory_order_relaxed);
        node->next.store(oldHead, std::memory_order_relaxed);
        
        while (!head_.compare_exchange_weak(oldHead, node,
                                            std::memory_order_release,
                                            std::memory_order_relaxed)) {
            node->next.store(oldHead, std::memory_order_relaxed);
        }
    }
    
    T* pop() {
        Node* node = head_.load(std::memory_order_acquire);
        while (node && !head_.compare_exchange_weak(node, node->next.load(std::memory_order_relaxed),
                                                     std::memory_order_release,
                                                     std::memory_order_relaxed)) {
            // Retry
        }
        return node ? node->item : nullptr;
    }
};

// =============================================================================
// PooledBuffer - Variable-size buffer with pool ownership
// =============================================================================

class MemoryPool;  // Forward declaration

// Cache-line aligned buffer metadata to prevent false sharing
struct alignas(64) PooledBuffer {
    uint8_t* data{nullptr};           // Pointer to actual data (8 bytes)
    size_t capacity{0};               // Total buffer capacity (8 bytes)
    size_t size{0};                   // Current used size (8 bytes)
    MemoryPool* pool{nullptr};        // Owning pool (for return) (8 bytes)
    uint32_t sizeClass{0};            // Which size class this belongs to (4 bytes)
    uint32_t _pad0{0};                // Padding (4 bytes)
    char _pad1[24];                   // Pad to 64 bytes total
    
    // Convenience accessors
    template<typename T>
    T* as() { return reinterpret_cast<T*>(data); }
    
    template<typename T>
    const T* as() const { return reinterpret_cast<const T*>(data); }
    
    void setSize(size_t s) { 
        assert(s <= capacity);
        size = s; 
    }
    
    void release();  // Return to pool
};

// =============================================================================
// MemoryPool - Lock-free, multi-size-class memory pool
// =============================================================================

class MemoryPool {
public:
    // Size classes: 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536
    static constexpr size_t NUM_SIZE_CLASSES = 11;
    static constexpr size_t MIN_SIZE = 64;
    static constexpr size_t MAX_SIZE = 65536;
    
    static constexpr size_t getSizeClass(size_t size) {
        if (size <= 64) return 0;
        if (size <= 128) return 1;
        if (size <= 256) return 2;
        if (size <= 512) return 3;
        if (size <= 1024) return 4;
        if (size <= 2048) return 5;
        if (size <= 4096) return 6;
        if (size <= 8192) return 7;
        if (size <= 16384) return 8;
        if (size <= 32768) return 9;
        return 10;  // 65536
    }
    
    static constexpr size_t getClassSize(size_t sizeClass) {
        constexpr size_t sizes[] = {64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
        return sizes[sizeClass];
    }

private:
    static constexpr uint32_t END_MARKER = UINT32_MAX;
    
    struct SizeClassPool {
        // === Cold data (rarely accessed after init) ===
        std::unique_ptr<uint8_t[]> storage;
        std::unique_ptr<std::atomic<uint32_t>[]> freeNext;
        std::unique_ptr<PooledBuffer[]> buffers;
        size_t bufferSize{0};
        size_t numBuffers{0};
        
        // === Hot data - each on its own cache line ===
        
        // Free list head - heavily contended
        alignas(64) std::atomic<uint32_t> freeHead{END_MARKER};
        
        // Stats - updated atomically, separate cache line
        alignas(64) std::atomic<uint64_t> allocations{0};
        std::atomic<uint64_t> releases{0};
        std::atomic<uint64_t> exhausted{0};
        
        void init(size_t bufSize, size_t count, MemoryPool* pool, uint32_t sizeClass) {
            if (count == 0) return;
            
            bufferSize = bufSize;
            numBuffers = count;
            
            // Allocate aligned storage (64-byte alignment for cache lines)
            size_t totalSize = bufSize * count + 64;
            storage = std::make_unique<uint8_t[]>(totalSize);
            
            // Align to 64-byte boundary
            uintptr_t rawPtr = reinterpret_cast<uintptr_t>(storage.get());
            uintptr_t alignedPtr = (rawPtr + 63) & ~static_cast<uintptr_t>(63);
            uint8_t* aligned = reinterpret_cast<uint8_t*>(alignedPtr);
            
            // Initialize free list and buffers
            freeNext = std::make_unique<std::atomic<uint32_t>[]>(count);
            buffers = std::make_unique<PooledBuffer[]>(count);
            
            for (size_t i = 0; i < count; ++i) {
                // Link to next free buffer (last one links to END_MARKER)
                uint32_t nextIdx = (i + 1 < count) ? static_cast<uint32_t>(i + 1) : END_MARKER;
                freeNext[i].store(nextIdx, std::memory_order_relaxed);
                
                buffers[i].data = aligned + (i * bufSize);
                buffers[i].capacity = bufSize;
                buffers[i].size = 0;
                buffers[i].pool = pool;
                buffers[i].sizeClass = sizeClass;
            }
            
            freeHead.store(0, std::memory_order_relaxed);
        }
        
        PooledBuffer* allocate() {
            uint32_t head = freeHead.load(std::memory_order_acquire);
            
            while (head != END_MARKER) {
                uint32_t next = freeNext[head].load(std::memory_order_relaxed);
                if (freeHead.compare_exchange_weak(head, next,
                                                   std::memory_order_release,
                                                   std::memory_order_acquire)) {
                    allocations.fetch_add(1, std::memory_order_relaxed);
                    buffers[head].size = 0;
                    return &buffers[head];
                }
            }
            
            exhausted.fetch_add(1, std::memory_order_relaxed);
            return nullptr;  // Pool exhausted
        }
        
        void release(PooledBuffer* buf) {
            uint32_t idx = static_cast<uint32_t>(buf - buffers.get());
            assert(idx < numBuffers);
            
            uint32_t head = freeHead.load(std::memory_order_relaxed);
            do {
                freeNext[idx].store(head, std::memory_order_relaxed);
            } while (!freeHead.compare_exchange_weak(head, idx,
                                                      std::memory_order_release,
                                                      std::memory_order_relaxed));
            releases.fetch_add(1, std::memory_order_relaxed);
        }
    };
    
    std::array<SizeClassPool, NUM_SIZE_CLASSES> pools_;
    
    // Cross-thread return lists (heap-allocated to avoid stack overflow)
    std::unique_ptr<std::array<MPSCFreeList<PooledBuffer>, NUM_SIZE_CLASSES>> returnLists_;
    
public:
    struct Config {
        // Number of buffers per size class
        std::array<size_t, NUM_SIZE_CLASSES> buffersPerClass;
        
        Config() : buffersPerClass{{
            4096,   // 64 bytes   - 256KB total
            4096,   // 128 bytes  - 512KB total  
            2048,   // 256 bytes  - 512KB total
            1024,   // 512 bytes  - 512KB total
            1024,   // 1024 bytes - 1MB total
            512,    // 2048 bytes - 1MB total
            256,    // 4096 bytes - 1MB total
            128,    // 8192 bytes - 1MB total
            64,     // 16384 bytes - 1MB total
            32,     // 32768 bytes - 1MB total
            16      // 65536 bytes - 1MB total
        }} {}
    };
    
    explicit MemoryPool(const Config& config = {}) 
        : returnLists_(std::make_unique<std::array<MPSCFreeList<PooledBuffer>, NUM_SIZE_CLASSES>>()) 
    {
        for (size_t i = 0; i < NUM_SIZE_CLASSES; ++i) {
            pools_[i].init(getClassSize(i), config.buffersPerClass[i], this, static_cast<uint32_t>(i));
        }
    }
    
    // Allocate buffer of at least 'size' bytes
    PooledBuffer* allocate(size_t size) {
        if (size > MAX_SIZE) {
            return nullptr;  // Too large for pool
        }
        
        size_t sizeClass = getSizeClass(size);
        
        // First, try to reclaim from cross-thread return list
        if (returnLists_) {
            if (PooledBuffer* buf = (*returnLists_)[sizeClass].pop()) {
                buf->size = 0;
                return buf;
            }
        }
        
        return pools_[sizeClass].allocate();
    }
    
    // Return buffer to pool
    void release(PooledBuffer* buf) {
        if (!buf) return;
        pools_[buf->sizeClass].release(buf);
    }
    
    // Cross-thread return (uses MPSC queue for thread-safety)
    void releaseFromOtherThread(PooledBuffer* buf) {
        if (!buf || !returnLists_) return;
        (*returnLists_)[buf->sizeClass].push(buf);
    }
    
    // Stats
    struct Stats {
        uint64_t allocations;
        uint64_t releases;
        uint64_t exhausted;
        size_t sizeClass;
        size_t bufferSize;
    };
    
    Stats getStats(size_t sizeClass) const {
        return {
            pools_[sizeClass].allocations.load(std::memory_order_relaxed),
            pools_[sizeClass].releases.load(std::memory_order_relaxed),
            pools_[sizeClass].exhausted.load(std::memory_order_relaxed),
            sizeClass,
            getClassSize(sizeClass)
        };
    }
    
    void printStats() const {
        printf("MemoryPool Stats:\n");
        for (size_t i = 0; i < NUM_SIZE_CLASSES; ++i) {
            auto s = getStats(i);
            if (s.allocations > 0) {
                printf("  [%5zu bytes] alloc=%" PRIu64 " release=%" PRIu64 " exhausted=%" PRIu64 "\n",
                       s.bufferSize, s.allocations, s.releases, s.exhausted);
            }
        }
    }
};

// Inline implementation of PooledBuffer::release()
inline void PooledBuffer::release() {
    if (pool) {
        pool->release(this);
    }
}

// =============================================================================
// PooledMessage - Zero-copy message wrapper
// =============================================================================

class PooledMessage {
    PooledBuffer* buffer_{nullptr};
    
public:
    PooledMessage() = default;
    explicit PooledMessage(PooledBuffer* buf) : buffer_(buf) {}
    
    // Move-only semantics
    PooledMessage(PooledMessage&& other) noexcept : buffer_(other.buffer_) {
        other.buffer_ = nullptr;
    }
    
    PooledMessage& operator=(PooledMessage&& other) noexcept {
        if (this != &other) {
            release();
            buffer_ = other.buffer_;
            other.buffer_ = nullptr;
        }
        return *this;
    }
    
    PooledMessage(const PooledMessage&) = delete;
    PooledMessage& operator=(const PooledMessage&) = delete;
    
    ~PooledMessage() {
        release();
    }
    
    void release() {
        if (buffer_) {
            buffer_->release();
            buffer_ = nullptr;
        }
    }
    
    // Accessors
    PooledBuffer* buffer() { return buffer_; }
    const PooledBuffer* buffer() const { return buffer_; }
    
    uint8_t* data() { return buffer_ ? buffer_->data : nullptr; }
    const uint8_t* data() const { return buffer_ ? buffer_->data : nullptr; }
    
    size_t size() const { return buffer_ ? buffer_->size : 0; }
    size_t capacity() const { return buffer_ ? buffer_->capacity : 0; }
    
    void setSize(size_t s) { if (buffer_) buffer_->setSize(s); }
    
    template<typename T>
    T* as() { return buffer_ ? buffer_->as<T>() : nullptr; }
    
    template<typename T>
    const T* as() const { return buffer_ ? buffer_->as<T>() : nullptr; }
    
    explicit operator bool() const { return buffer_ != nullptr; }
    
    // Detach buffer (caller takes ownership)
    PooledBuffer* detach() {
        PooledBuffer* buf = buffer_;
        buffer_ = nullptr;
        return buf;
    }
};

// =============================================================================
// Zero-Copy SPSC Queue for PooledBuffer pointers
// =============================================================================

template<size_t Capacity>
class ZeroCopyQueue {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of 2");
    static constexpr size_t MASK = Capacity - 1;
    
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    alignas(64) std::array<std::atomic<PooledBuffer*>, Capacity> buffer_;
    
public:
    ZeroCopyQueue() {
        for (auto& slot : buffer_) {
            slot.store(nullptr, std::memory_order_relaxed);
        }
    }
    
    // Producer: push buffer pointer (zero-copy)
    bool push(PooledBuffer* buf) {
        size_t t = tail_.load(std::memory_order_relaxed);
        size_t next = (t + 1) & MASK;
        
        if (next == head_.load(std::memory_order_acquire)) {
            return false;  // Queue full
        }
        
        buffer_[t].store(buf, std::memory_order_relaxed);
        tail_.store(next, std::memory_order_release);
        return true;
    }
    
    // Consumer: pop buffer pointer (zero-copy)
    PooledBuffer* pop() {
        size_t h = head_.load(std::memory_order_relaxed);
        
        if (h == tail_.load(std::memory_order_acquire)) {
            return nullptr;  // Queue empty
        }
        
        PooledBuffer* buf = buffer_[h].load(std::memory_order_relaxed);
        head_.store((h + 1) & MASK, std::memory_order_release);
        return buf;
    }
    
    // Pop batch (returns count)
    size_t popBatch(PooledBuffer** out, size_t maxCount) {
        size_t count = 0;
        while (count < maxCount) {
            PooledBuffer* buf = pop();
            if (!buf) break;
            out[count++] = buf;
        }
        return count;
    }
    
    bool empty() const {
        return head_.load(std::memory_order_relaxed) == 
               tail_.load(std::memory_order_relaxed);
    }
    
    size_t size() const {
        size_t h = head_.load(std::memory_order_relaxed);
        size_t t = tail_.load(std::memory_order_relaxed);
        return (t - h) & MASK;
    }
};

}  // namespace mdh
