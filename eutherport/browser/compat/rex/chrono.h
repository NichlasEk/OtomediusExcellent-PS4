#pragma once
#include <cstdint>
namespace rex {
class Clock {
 public:
  static uint64_t QueryGuestTickCount();
};
}  // namespace rex
