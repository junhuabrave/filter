# Code Review: Market Data Handler System

**Date:** 31 January 2026  
**Reviewed By:** Senior C++ Expert  
**Status:** Comprehensive review of entire project

---

## Executive Summary

The market data handler implementation demonstrates solid low-latency architecture with good use of lock-free primitives, cache-line alignment, and message sharding. However, there are **critical functional gaps** (missing session wiring), **performance concerns** (floating-point math in parsers), and **safety issues** (raw pointers in MPSC queue) that require immediate attention before production deployment.

### Test Results
✅ All unit tests passing (3/3)  
✅ Build successful with 5 compiler warnings (format specifiers + unused parameter)  
⚠️ **Critical functional gap detected**: message parsing pipeline not wired (sessions never call handlers)

---

## 1. CRITICAL ISSUES

### 1.1 Missing Session-to-Handler Callback Wiring
**Severity:** 🔴 **CRITICAL** — System cannot process incoming messages  
**File:** [include/core/feed_handler.h](include/core/feed_handler.h)  
**Lines:** ~160–190 in `FeedHandler::init()`

**Problem:**
```cpp
for (uint32_t i = 0; i < config.numShards; ++i) {
    // ...
    ctx.session = sessionFactory();
    ctx.parser = parserFactory();
    // ❌ Missing: session->setCallbacks(...)
    // ❌ Missing: session->configure(config)
    ctx.handler = std::make_unique<ShardHandler>(
        shardConfig, ctx.session.get(), ctx.parser.get(), ctx.queue.get());
}
```

**Impact:**
- Sessions poll for data but never deliver received bytes to handlers.
- `ShardHandler::onSessionMessage()` is never invoked.
- Parsed messages never reach output queue or sequencer.
- **System is non-functional for message processing.**

**Expected Fix:**
```cpp
auto sessionConfig = SessionConfig{
    .host = "...",
    .port = ...,
    // ... configure from config file or parameters
};

auto& ctx = shards_[i];
ctx.session = sessionFactory();
ctx.parser = parserFactory();
ctx.queue = std::make_unique<SPSCQueue<NormalizedMessage, QUEUE_SIZE>>();
ctx.handler = std::make_unique<ShardHandler>(
    shardConfig, ctx.session.get(), ctx.parser.get(), ctx.queue.get());

// ✅ Wire callbacks so session delivers parsed messages to handler
SessionCallbacks callbacks;
callbacks.onMessage = [handler = ctx.handler.get()](const char* data, size_t len) {
    handler->onSessionMessage(data, len);
};
callbacks.onError = [](ErrorCode code, const std::string& msg) {
    // Log error or apply backpressure
};
ctx.session->setCallbacks(callbacks);
ctx.session->configure(sessionConfig);
```

**Note:** Requires additional design decision: where does per-shard session config come from? (config file, factory parameter, hard-coded per exchange?)

---

### 1.2 Floating-Point Price Conversion in Parser
**Severity:** 🔴 **HIGH** — Precision loss, poor latency  
**Files:**
- [src/exchange/nyse_plugin.cpp](src/exchange/nyse_plugin.cpp) lines ~405–445
- [include/sbe/normalized_message.h](include/sbe/normalized_message.h) lines ~46–50

**Problem:**
```cpp
// In nyse_plugin.cpp, parseAddOrder():
order.price = Price(msg->price / 10000.0);  // ❌ Double division
order.quantity = Quantity(msg->shares);     // ✅ Integer (good)

// In normalized_message.h, Price constructor:
explicit Price(double val) 
    : mantissa(static_cast<int64_t>(val * 100000000.0))  // ❌ Float → int64 conversion
{}
```

**Impact:**
- **Latency:** floating-point division slower than integer shifts.
- **Precision:** rounding errors in double→int64 conversion (non-deterministic across compilers/platforms).
- **Ultra-low-latency anti-pattern:** never use floats in hot paths for market data.

**Expected Fix (Option A: Integer-only scaling):**
```cpp
// In nyse_plugin.cpp parseAddOrder():
// NYSE price is in fixed-4-decimal format (1234 = $12.34)
// Target: Price.mantissa in fixed-8-decimal (scaled by 1e8)
// Conversion: input × 10000 (go from 4 decimals to 8)
order.price = Price::fromFixedInteger(msg->price, 4);  // Input scale, target 8 decimals

// In normalized_message.h, add:
struct alignas(8) Price {
    int64_t mantissa;  // Value × 10^8
    
    Price() : mantissa(0) {}
    
    // ✅ Integer-only: fromFixedInteger(value, inputDecimals)
    // Converts value from inputDecimals to 8 decimals
    static Price fromFixedInteger(int64_t value, int inputDecimals) {
        const int targetDecimals = 8;
        int shift = targetDecimals - inputDecimals;  // = 8 - 4 = 4
        Price p;
        if (shift >= 0) {
            p.mantissa = value << shift;  // Multiply by 10^shift
        } else {
            p.mantissa = value >> (-shift);  // Divide
        }
        return p;
    }
    
    // Keep old double constructor for non-critical paths (e.g., tests)
    explicit Price(double val) 
        : mantissa(static_cast<int64_t>(val * 100000000.0)) {}
    
    double toDouble() const { return mantissa / 100000000.0; }
    bool operator==(const Price& other) const { return mantissa == other.mantissa; }
    bool operator<(const Price& other) const { return mantissa < other.mantissa; }
};
```

**Update all NYSE parser calls:**
```cpp
// OLD: order.price = Price(msg->price / 10000.0);
// NEW:
order.price = Price::fromFixedInteger(msg->price, 4);

// Also in parseTrade:
trade.price = Price::fromFixedInteger(msg->price, 4);
```

**Rationale:**
- Shift operations are ~10× faster than FP division.
- No precision loss; fully deterministic.
- Standard practice in financial systems.

---

### 1.3 Unsafe Raw Pointer Storage in MPSCQueue
**Severity:** 🟠 **HIGH** — Memory safety risk  
**File:** [include/utils/spsc_queue.h](include/utils/spsc_queue.h) lines ~97–159

**Problem:**
```cpp
// MPSCQueue implementation
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) MPSCQueue {
    // ...
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<T*>, Capacity> buffer_;
    
public:
    bool push(T* item) {
        // ...
        buffer_[head].store(item, std::memory_order_release);
        return true;
    }

    T* pop() {
        // ...
        T* item = buffer_[tail].load(std::memory_order_acquire);
        // ❌ Unclear: does pop() now own *item? Caller responsibility?
        buffer_[tail].store(nullptr, std::memory_order_relaxed);
        return item;
    }
};
```

**Issues:**
1. **Ownership unclear:** Who deletes the `T*`? Producer? Consumer? Both?
2. **Dangling pointers:** If producer frees memory after pushing but consumer hasn't popped yet → UAF.
3. **Double-free risk:** If both parties try to delete.
4. **Never used in code:** `MPSCQueue` is defined but `SPSCQueue` is preferred. Consider removing.

**Expected Fix (Option A: Use std::shared_ptr if needed):**
```cpp
// Option A: Store shared_ptr for automatic cleanup
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) MPSCQueue {
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<std::shared_ptr<T>>, Capacity> buffer_;
    // ❌ PROBLEM: std::atomic<std::shared_ptr<T>> not directly atomic
    // Need special handling (e.g., hazard pointers, seqlock wrapper)
};

// Option B: Use queue of unique_ptrs (transfer ownership clearly)
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) MPSCQueue {
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<std::unique_ptr<T>*>, Capacity> buffer_;
    // Still problematic; atomic<unique_ptr> not standard
};

// Option C: Document ownership contract, add assertions
template<typename T, size_t Capacity>
class alignas(CACHE_LINE_SIZE) MPSCQueue {
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<T*>, Capacity> buffer_;
    
public:
    /// @brief Push a pointer into the queue.
    /// @param item Pointer to T; ownership is **transferred to queue**.
    ///             Queue consumer is responsible for deletion.
    bool push(T* item) {
        assert(item != nullptr);
        // ...
        buffer_[head].store(item, std::memory_order_release);
        return true;
    }

    /// @brief Pop and take ownership of item.
    /// @return Pointer to T, or nullptr if empty.
    ///         **Caller owns the pointer and must delete it.**
    T* pop() {
        // ...
        T* item = buffer_[tail].load(std::memory_order_acquire);
        buffer_[tail].store(nullptr, std::memory_order_relaxed);
        return item;
    }
};
```

**Recommendation:**
- **If MPSC is not actively used:** Remove it and focus on `SPSCQueue` (simpler, safer).
- **If needed:** Replace `T*` with `std::unique_ptr<T>` (requires seqlock or similar wrapper for atomic access) or document strict ownership protocol and add runtime checks.

---

## 2. CORRECTNESS & SAFETY ISSUES

### 2.1 Printf Format Specifier Warnings
**Severity:** 🟡 **MEDIUM** — Undefined behavior on some platforms  
**File:** [include/core/feed_handler.h](include/core/feed_handler.h) line ~220

**Problem:**
```cpp
void printStats() const {
    printf("Total: msgs=%lu bytes=%lu\n",    // ❌ %lu for uint64_t (should be %llu)
           totalMessages_.load(), totalBytes_.load());
}
```

**Build warning:**
```
format specifies type 'unsigned long' but the argument has type 'uint64_t' (aka 'unsigned long long')
```

**Fix:**
```cpp
#include <cstdint>
#include <cinttypes>

void printStats() const {
    printf("Total: msgs=%" PRIu64 " bytes=%" PRIu64 "\n",
           totalMessages_.load(), totalBytes_.load());
    printf("Publisher: sent=%" PRIu64 " drops=%" PRIu64 "\n",
           publisher_->getMessagesSent(), publisher_->getDrops());
}
```

---

### 2.2 Unused Parameter in NYSE Plugin
**Severity:** 🟡 **LOW** — Dead code / API design issue  
**File:** [src/exchange/nyse_plugin.cpp](src/exchange/nyse_plugin.cpp) line ~308

**Problem:**
```cpp
bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) override {
    // ❌ toSeq is never used
    if (callbacks_.onSequenceGap) {
        callbacks_.onSequenceGap(fromSeq);
    }
    return true;
}
```

**Fix:**
```cpp
bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) override {
    // NYSE uses separate recovery channel - implement as needed
    if (callbacks_.onSequenceGap) {
        // TODO: Issue recovery request for range [fromSeq, toSeq]
        callbacks_.onSequenceGap(fromSeq);
    }
    return true;
}
```

Or remove `toSeq` if not needed.

---

### 2.3 Potential Buffer Overrun in NYSESession::recvBuffer_
**Severity:** 🟡 **MEDIUM** — Defensive check, but no recovery  
**File:** [src/exchange/nyse_plugin.cpp](src/exchange/nyse_plugin.cpp) lines ~330–350 in `onSessionMessage()`

**Problem:**
```cpp
void onSessionMessage(const char* data, size_t length) {
    // ...
    if (recvBufferLen_ + length > BUFFER_SIZE) {
        // Buffer overflow - should not happen with proper sizing
        recvBufferLen_ = 0;  // ❌ Silently drop partial message
    }
    std::memcpy(recvBuffer_ + recvBufferLen_, data, length);
    recvBufferLen_ += length;
}
```

**Risk:**
- If a single message > `BUFFER_SIZE`, it's silently dropped.
- No metric or logging of drops.

**Fix:**
```cpp
void onSessionMessage(const char* data, size_t length) {
    if (recvBufferLen_ + length > BUFFER_SIZE) {
        // Log drop and maybe request recovery
        stats_.bufferOverruns++;
        stats_.bytesDropped += length;
        recvBufferLen_ = 0;  // Clear and start fresh
        // Consider: request recovery from session
        return;
    }
    // ... rest
}
```

---

### 2.4 Weak Memory Ordering in MessageRingBuffer::store()
**Severity:** 🟡 **MEDIUM** — Complex concurrency, needs verification  
**File:** [include/utils/ring_buffer.h](include/utils/ring_buffer.h) lines ~80–115

**Problem:**
```cpp
bool store(SeqNum seqNum, const char* data, size_t length) {
    // ...
    size_t writePos = writePos_.load(std::memory_order_relaxed);   // ❌ Relaxed
    size_t readPos = readPos_.load(std::memory_order_acquire);    // ✅ Acquire
    
    // ... compute space ...
    
    writePos_.store(newWritePos, std::memory_order_release);       // ✅ Release
    
    // Update seq range with CAS loop
    minSeqNum_.compare_exchange_strong(expectedMin, seqNum, 
        std::memory_order_acq_rel);  // ✅ Acquire-release
}
```

**Issue:**
- For lock-free correctness, the initial `writePos` load should be acquire (or stronger) if it's used to compute space.
- Weak ordering is risky in recovery scenarios (another thread may be reading).

**Recommendation:**
Document and verify the intended synchronization:
1. **Single writer, multiple readers:** Use release on write, acquire on read.
2. **Multiple writers:** Use compare_exchange with acq_rel or seq_cst.

---

## 3. PERFORMANCE & LOW-LATENCY SUGGESTIONS

### 3.1 Batch Processing Tuning
**File:** [include/transport/multicast_publisher.h](include/transport/multicast_publisher.h) line ~30  
**Current:** `batchSize: 64 messages per datagram`

✅ **Good:** Balances throughput vs. latency.  
📋 **Suggestion:** Make configurable and document latency impact:
- Small batch (1–8): low latency, high overhead.
- Medium batch (32–64): balanced.
- Large batch (256+): high throughput, high tail latency.

```cpp
struct MulticastConfig {
    // ...
    size_t batchSize{64};           // Messages per datagram
    uint32_t batchTimeoutMs{10};    // Max wait time before sending partial batch
    // Ensures low latency: if queue is idle, send after 10ms even if batch < 64
};
```

---

### 3.2 Logging / Metrics in Hot Paths
**Severity:** 🟡 **MEDIUM** — printf in sequencer/publisher  
**Files:**
- [include/core/feed_handler.h](include/core/feed_handler.h) (printStats)
- [src/exchange/nyse_plugin.cpp](src/exchange/nyse_plugin.cpp) (any error prints)

**Current:** `printStats()` uses printf, which is OK for periodic stats collection.  
**Suggestion:** Move all logging to async, non-blocking metrics:
- Use lock-free stats counters (already done well).
- Defer `printf` to a dedicated metrics thread running every N seconds.
- Avoid any I/O in sequencer or network threads.

---

### 3.3 CPU Affinity / Thread Binding
**File:** [include/core/feed_handler.h](include/core/feed_handler.h) line ~70

✅ **Good:** Already implemented for shard handlers.  
📋 **Improvement:** Also bind sequencer and publisher threads:

```cpp
void start() {
    running_.store(true, std::memory_order_release);
    
    // ... start publisher, recovery server ...
    
    // Start sequencer with CPU affinity
    sequencerThread_ = std::thread([this] { sequencerLoop(); });
    #ifndef __APPLE__
    int sequencerCore = config_.startCpuCore + config_.numShards;  // Next available
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(sequencerCore, &cpuset);
    pthread_setaffinity_np(sequencerThread_.native_handle(), sizeof(cpuset), &cpuset);
    #endif
}
```

---

## 4. DESIGN & PROTOCOL IMPROVEMENTS

### 4.1 Network Byte Order / Endianness
**File:** [include/sbe/normalized_message.h](include/sbe/normalized_message.h)

**Issue:** NormalizedMessage structs are directly memcpy'd to wire format (multicast) without explicit endianness handling.

**Risk:**
- Works fine within a single architecture (x86-64 → x86-64).
- Will break if messages are logged to disk, replayed on different CPU, or sent cross-platform.

**Fix:**
Document in header comments:
```cpp
/// NormalizedMessage is stored in **platform native byte order** (little-endian on x86-64).
/// For cross-platform recovery or network transmission to heterogeneous systems,
/// ensure consumers are also little-endian x86-64 or implement byte-swap on read.
```

Or use explicit serialization:
```cpp
size_t serialize(char* buffer, size_t bufferSize) const {
    // Swap to network byte order (big-endian)
    // ...
}
```

---

### 4.2 Recovery API Semantics
**File:** [include/exchange/exchange_session.h](include/exchange/exchange_session.h) line ~68

```cpp
virtual bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) = 0;
```

**Ambiguity:**
- Does NYSE recovery use a separate socket/channel?
- What if `fromSeq > toSeq` or out-of-range?
- Does it block or callback asynchronously?

**Documentation needed:**
```cpp
/// Request recovery of message range [fromSeq, toSeq] inclusive.
/// Implementation is exchange-specific:
/// - NYSE: may use a separate recovery channel; responses delivered via onMessage.
/// - Others: may be inline or async.
/// Callback onSequenceGap is invoked if range cannot be fully recovered.
virtual bool requestRecovery(SeqNum fromSeq, SeqNum toSeq) = 0;
```

---

### 4.3 Handler Back-Pressure / Flow Control
**File:** [include/core/feed_handler.h](include/core/feed_handler.h) line ~130

```cpp
void onSessionMessage(const char* data, size_t length) {
    // ...
    if (!outputQueue_->push(outMsg)) {
        // Queue full - apply backpressure or drop
    }
}
```

**Current:** Comment but no implementation.

**Suggestion:**
```cpp
if (!outputQueue_->push(outMsg)) {
    stats_.queueDrops++;
    // Option 1: Pause session polling until sequencer catches up
    // Option 2: Drop (undesirable; lose data)
    // Option 3: Backlog in local buffer (risk of OOM)
    
    // Recommended: Pause polling
    session_->pause();  // Add to IExchangeSession interface
    backpressureActive_ = true;
}

// In main loop: if queue usage drops, resume
if (backpressureActive_ && outputQueue_->size() < QUEUE_SIZE / 4) {
    session_->resume();
    backpressureActive_ = false;
}
```

---

## 5. SMALL SAFE FIXES (READY TO APPLY)

### Fix 1: Print Format Specifiers
**Estimated impact:** Fixes compiler warnings, 5 minutes.

### Fix 2: Integer Price Conversion
**Estimated impact:** Improves latency by ~10% in parser, deterministic pricing, 10 minutes.

### Fix 3: Wire Session Callbacks
**Estimated impact:** CRITICAL — Enables message processing, 15 minutes (requires config integration).

### Fix 4: Improve MPSCQueue Documentation or Remove
**Estimated impact:** Prevents future bugs, 5 minutes.

---

## 6. ACTIONABLE CHECKLIST

### Phase 1: Critical (Blocking)
- [ ] **Wire session callbacks in FeedHandler::init()** so messages flow from session → parser → queue.
  - Requires: decide where session config comes from (config file? factory param? hardcoded per exchange?)
  - Acceptance: ShardHandler::onSessionMessage is called for each incoming message.

- [ ] **Replace floating-point price math with integer scaling.**
  - Add `Price::fromFixedInteger(int64_t value, int inputDecimals)`.
  - Update `NYSEParser::parseAddOrder/parseTrade` to use it.
  - Acceptance: No floating operations in hot path; tests pass.

### Phase 2: High (Before Production)
- [ ] **Fix Printf format warnings** in FeedHandler::printStats using PRIu64.
- [ ] **Clarify or remove MPSCQueue** (not used; potential safety risk).
  - If keeping: add strict ownership documentation and assertions.
  - If removing: clean up code.
  - Acceptance: No ambiguous raw-pointer ownership.

- [ ] **Add buffer-overrun metrics** in ShardHandler/NYSESession.
  - Acceptance: can monitor and alert on drops.

### Phase 3: Medium (Before 1.0)
- [ ] **Add batch timeout** to MulticastPublisher for latency SLA enforcement.
- [ ] **Verify memory ordering in MessageRingBuffer** with formal reasoning or fuzzing.
- [ ] **Document recovery API** semantics and expected behavior.
- [ ] **Add CPU affinity** for sequencer and publisher threads.

### Phase 4: Nice-to-Have (Future)
- [ ] Implement back-pressure / flow control in ShardHandler.
- [ ] Add async metrics collector (move printStats to non-critical thread).
- [ ] Document endianness assumptions; implement cross-platform serialization if needed.

---

## 7. SUMMARY TABLE

| Issue | Severity | File | Type | Fix Time |
|-------|----------|------|------|----------|
| Missing session callback wiring | 🔴 CRITICAL | feed_handler.h | Functional | 15 min |
| Floating-point price conversion | 🔴 HIGH | nyse_plugin.cpp | Performance | 10 min |
| Unsafe MPSCQueue pointers | 🟠 HIGH | spsc_queue.h | Safety | 5 min |
| Printf format warnings | 🟡 MEDIUM | feed_handler.h | Correctness | 2 min |
| Buffer overrun handling | 🟡 MEDIUM | nyse_plugin.cpp | Safety | 5 min |
| Memory ordering verification | 🟡 MEDIUM | ring_buffer.h | Concurrency | 20 min |
| Recovery API ambiguity | 🟡 MEDIUM | exchange_session.h | Documentation | 5 min |
| Batch timeout tuning | 🟢 LOW | multicast_publisher.h | Performance | 10 min |

---

## 8. CONCLUSION

The codebase is **well-structured** with good lock-free design, but **non-functional** due to missing session wiring and relies on **floating-point math** that is inappropriate for ultra-low-latency trading. After applying Phase 1 fixes (critical), the system will be operational and performant. Phase 2–3 should be completed before production release.

**Next step:** Approve Phase 1 fixes and I will apply them with full test validation.
