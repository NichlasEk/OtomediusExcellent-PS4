#pragma once
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace std {
template <class To, class From>
inline To bit_cast(const From& src) noexcept {
  static_assert(sizeof(To) == sizeof(From));
  To dst;
  std::memcpy(&dst, &src, sizeof(To));
  return dst;
}
template <class T>
constexpr T byteswap(T v) noexcept {
  if constexpr (sizeof(T) == 1) return v;
  else if constexpr (sizeof(T) == 2) return static_cast<T>(__builtin_bswap16(static_cast<uint16_t>(v)));
  else if constexpr (sizeof(T) == 4) return static_cast<T>(__builtin_bswap32(static_cast<uint32_t>(v)));
  else if constexpr (sizeof(T) == 8) return static_cast<T>(__builtin_bswap64(static_cast<uint64_t>(v)));
  return v;
}
template <class T>
constexpr T bit_width(T x) noexcept {
  return x == 0 ? 0 : static_cast<T>(sizeof(T) * 8 - std::countl_zero(x));
}
template <class T>
struct atomic_ref {
  T* ptr;
  static constexpr bool is_always_lock_free = true;
  static constexpr size_t required_alignment = alignof(T);
  explicit atomic_ref(T& obj) noexcept : ptr(&obj) {}
  T load(std::memory_order mo = std::memory_order_seq_cst) const noexcept {
    T out;
    __atomic_load(ptr, &out, static_cast<int>(mo));
    return out;
  }
  void store(T val, std::memory_order mo = std::memory_order_seq_cst) const noexcept {
    __atomic_store(ptr, &val, static_cast<int>(mo));
  }
};
}  // namespace std
