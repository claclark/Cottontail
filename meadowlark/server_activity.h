#ifndef COTTONTAIL_MEADOWLARK_SERVER_ACTIVITY_H_
#define COTTONTAIL_MEADOWLARK_SERVER_ACTIVITY_H_

#include <chrono>
#include <cstddef>
#include <mutex>

#include "src/warren.h"

namespace cottontail::meadowlark {

// Shared by the listener, its connection threads, and the monitor worker.
class ServerActivity {
public:
  using Clock = std::chrono::steady_clock;

  void connected() {
    std::lock_guard lock(mutex_);
    ++clients_;
  }

  void disconnected() {
    std::lock_guard lock(mutex_);
    if (--clients_ == 0)
      last_activity_ = Clock::now();
  }

  bool begin_sync() {
    std::lock_guard lock(mutex_);
    if (stopping_)
      return false;
    syncing_ = true;
    last_activity_ = Clock::now();
    return true;
  }

  void end_sync() {
    std::lock_guard lock(mutex_);
    syncing_ = false;
  }

  bool stop_if_idle(Warren &warren, Clock::time_point now) {
    std::lock_guard lock(mutex_);
    if (clients_ || syncing_ || now - last_activity_ < std::chrono::minutes(5)
        || !warren.consolidated())
      return false;
    stopping_ = true;
    return true;
  }

private:
  std::mutex mutex_;
  Clock::time_point last_activity_ = Clock::now();
  size_t clients_ = 0;
  bool syncing_ = false;
  bool stopping_ = false;
};

} // namespace cottontail::meadowlark
#endif // COTTONTAIL_MEADOWLARK_SERVER_ACTIVITY_H_
