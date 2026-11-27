#pragma once

#include "fmtlog/config.hpp"

#include <atomic>
#include <cstdint>

namespace fmtlog::detail {

#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
FMTLOG_ALWAYS_INLINE void atomic_store_u32_release(uint32_t& dst, uint32_t val) noexcept {
  std::atomic_ref<uint32_t>(dst).store(val, std::memory_order_release);
}
FMTLOG_ALWAYS_INLINE void atomic_store_u32_relaxed(uint32_t& dst, uint32_t val) noexcept {
  std::atomic_ref<uint32_t>(dst).store(val, std::memory_order_relaxed);
}
FMTLOG_ALWAYS_INLINE uint32_t atomic_load_u32_acquire(const uint32_t& src) noexcept {
  return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(src)).load(std::memory_order_acquire);
}
FMTLOG_ALWAYS_INLINE uint32_t atomic_load_u32_relaxed(const uint32_t& src) noexcept {
  return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(src)).load(std::memory_order_relaxed);
}
#else
// Fallback for standard libraries lacking std::atomic_ref (e.g. older Apple Clang libc++).
FMTLOG_ALWAYS_INLINE void atomic_store_u32_release(uint32_t& dst, uint32_t val) noexcept {
  __atomic_store_n(&dst, val, __ATOMIC_RELEASE);
}
FMTLOG_ALWAYS_INLINE void atomic_store_u32_relaxed(uint32_t& dst, uint32_t val) noexcept {
  __atomic_store_n(&dst, val, __ATOMIC_RELAXED);
}
FMTLOG_ALWAYS_INLINE uint32_t atomic_load_u32_acquire(const uint32_t& src) noexcept {
  return __atomic_load_n(&src, __ATOMIC_ACQUIRE);
}
FMTLOG_ALWAYS_INLINE uint32_t atomic_load_u32_relaxed(const uint32_t& src) noexcept {
  return __atomic_load_n(&src, __ATOMIC_RELAXED);
}
#endif

// Single-Producer Single-Consumer lock-free variable-length ring queue.
// Uses atomic acquire/release semantics on block headers and read_idx_ for
// memory safety across strong (x86-64) and weak (ARM64/RISC-V) memory models.
class SPSCVarQueue
{
public:
  struct MsgHeader
  {
    uint32_t size;
    uint32_t log_id;

    FMTLOG_ALWAYS_INLINE void publish(uint32_t payload_bytes) noexcept {
      atomic_store_u32_release(size, payload_bytes + static_cast<uint32_t>(sizeof(MsgHeader)));
    }

    FMTLOG_ALWAYS_INLINE uint32_t total_size() const noexcept {
      return atomic_load_u32_relaxed(size);
    }

    FMTLOG_ALWAYS_INLINE uint32_t payload_size() const noexcept {
      return total_size() - static_cast<uint32_t>(sizeof(MsgHeader));
    }

    FMTLOG_ALWAYS_INLINE char* payload() noexcept { return reinterpret_cast<char*>(this + 1); }

    FMTLOG_ALWAYS_INLINE const char* payload() const noexcept {
      return reinterpret_cast<const char*>(this + 1);
    }
  };

  static_assert(sizeof(MsgHeader) == 8, "MsgHeader must remain 8 bytes");
#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
  static_assert(alignof(MsgHeader) >= std::atomic_ref<uint32_t>::required_alignment,
                "MsgHeader alignment must satisfy atomic_ref<uint32_t>");
  static_assert(std::atomic_ref<uint32_t>::is_always_lock_free,
                "atomic_ref<uint32_t> must be lock-free");
#endif

  static constexpr uint32_t kWrapSentinel = 1;
  static constexpr uint32_t kBlockCount = FMTLOG_QUEUE_SIZE / sizeof(MsgHeader);
  static_assert(kBlockCount >= 16, "FMTLOG_QUEUE_SIZE too small");

  static constexpr uint32_t max_payload_size() noexcept {
    return (kBlockCount - 2) * static_cast<uint32_t>(sizeof(MsgHeader));
  }

  FMTLOG_ALWAYS_INLINE MsgHeader* alloc(uint32_t payload_bytes) noexcept {
    if (payload_bytes > max_payload_size()) [[unlikely]] {
      return nullptr;
    }
    uint32_t total_size = payload_bytes + static_cast<uint32_t>(sizeof(MsgHeader));
    uint32_t blk_sz = (total_size + static_cast<uint32_t>(sizeof(MsgHeader)) - 1) /
                      static_cast<uint32_t>(sizeof(MsgHeader));

    if (blk_sz >= free_write_cnt_) [[unlikely]] {
      uint32_t r = read_idx_.load(std::memory_order_acquire);
      if (r <= write_idx_) {
        free_write_cnt_ = kBlockCount - write_idx_;
        if (blk_sz >= free_write_cnt_ && r != 0) {
          // Wrap around: clear slot 0 header before publishing wrap sentinel at write_idx_.
          atomic_store_u32_relaxed(blk_[0].size, 0);
          atomic_store_u32_release(blk_[write_idx_].size, kWrapSentinel);
          write_idx_ = 0;
          free_write_cnt_ = r;
        }
      }
      else {
        free_write_cnt_ = r - write_idx_;
      }
      if (free_write_cnt_ <= blk_sz) [[unlikely]] {
        return nullptr;
      }
    }

    MsgHeader* ret = &blk_[write_idx_];
    write_idx_ += blk_sz;
    free_write_cnt_ -= blk_sz;
    atomic_store_u32_relaxed(blk_[write_idx_].size, 0);
    return ret;
  }

  FMTLOG_ALWAYS_INLINE const MsgHeader* front() noexcept {
    uint32_t r = read_idx_.load(std::memory_order_relaxed);
    uint32_t sz = atomic_load_u32_acquire(blk_[r].size);
    if (sz == kWrapSentinel) [[unlikely]] {
      r = 0;
      read_idx_.store(0, std::memory_order_release);
      sz = atomic_load_u32_acquire(blk_[0].size);
    }
    if (sz == 0) {
      return nullptr;
    }
    return &blk_[r];
  }

  FMTLOG_ALWAYS_INLINE void pop() noexcept {
    uint32_t r = read_idx_.load(std::memory_order_relaxed);
    uint32_t sz = atomic_load_u32_relaxed(blk_[r].size);
    uint32_t blk_sz = (sz + static_cast<uint32_t>(sizeof(MsgHeader)) - 1) /
                      static_cast<uint32_t>(sizeof(MsgHeader));
    read_idx_.store(r + blk_sz, std::memory_order_release);
  }

private:
  alignas(kCacheLineSize) MsgHeader blk_[kBlockCount]{};
  alignas(kCacheLineSize) uint32_t write_idx_{0};
  uint32_t free_write_cnt_{kBlockCount};
  alignas(kCacheLineSize) std::atomic<uint32_t> read_idx_{0};
};

} // namespace fmtlog::detail
