/**
 * @file
 *
 * Tests for the monotonic clock (clock.h): it never moves backwards, from one
 * thread or several; it moves at the rate real time does; its two units
 * agree; and the loop's timers run on it.
 *
 * `make check-network-defects` builds the library with the clock's seconds
 * scaled wrongly, so that the reading falls back at every second boundary,
 * and requires ClockTest.NeverMovesBackwardsAcrossSecondBoundaries to fail.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>
#include <ghoti.io/cutil/clock.h>
#include <ghoti.io/cutil/loop.h>

#include "hang-guard.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

using namespace std;
using namespace std::chrono;

namespace {

class ClockTest : public ghoti_test::HangGuarded<60> {};

TEST_F(ClockTest, NeverMovesBackwardsAcrossSecondBoundaries) {
  // A little over a second of readings, a fraction of a millisecond apart, so
  // that at least one second boundary falls between two of them: the place a
  // reading assembled from seconds and nanoseconds goes wrong.
  int64_t previous = gcu_clock_monotonic_ns();
  int64_t worst = 0;
  size_t readings = 0;
  auto end = steady_clock::now() + milliseconds(1150);
  while (steady_clock::now() < end) {
    int64_t now = gcu_clock_monotonic_ns();
    if (previous - now > worst) {
      worst = previous - now;
    }
    previous = now;
    ++readings;
    this_thread::sleep_for(microseconds(200));
  }
  EXPECT_GT(readings, 100u);
  EXPECT_EQ(0, worst) << "the clock fell back by " << worst << " ns";
}

TEST_F(ClockTest, NeverMovesBackwardsBetweenThreads) {
  // Each reading is taken and compared under one lock, so the readings are
  // totally ordered by the lock, and each must be at least the one before it
  // whichever thread took that one.
  mutex lock;
  int64_t last = gcu_clock_monotonic_ns();
  atomic<int> backwards{0};
  vector<thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      auto end = steady_clock::now() + milliseconds(300);
      while (steady_clock::now() < end) {
        lock_guard<mutex> held(lock);
        int64_t now = gcu_clock_monotonic_ns();
        if (now < last) {
          ++backwards;
        }
        last = now;
      }
    });
  }
  for (auto & t : threads) {
    t.join();
  }
  EXPECT_EQ(0, backwards.load());
}

TEST_F(ClockTest, IsNeverNegative) {
  EXPECT_GE(gcu_clock_monotonic_ns(), 0);
  EXPECT_GE(gcu_clock_monotonic_ms(), 0);
}

TEST_F(ClockTest, MillisecondsAreNanosecondsDividedByAMillion) {
  for (int i = 0; i < 1000; ++i) {
    int64_t before = gcu_clock_monotonic_ns();
    int64_t ms = gcu_clock_monotonic_ms();
    int64_t after = gcu_clock_monotonic_ns();
    ASSERT_LE(before / 1000000, ms);
    ASSERT_GE(after / 1000000, ms);
  }
}

TEST_F(ClockTest, MovesAtTheRateOfRealTime) {
  // Measured against the standard library's steady clock over the same
  // stretch.  Each reading of ours is taken right after one of theirs, so the
  // two intervals differ only by the time between paired reads; the
  // tolerance is for a thread descheduled between them.
  auto s1 = steady_clock::now();
  int64_t o1 = gcu_clock_monotonic_ns();
  this_thread::sleep_for(milliseconds(150));
  auto s2 = steady_clock::now();
  int64_t o2 = gcu_clock_monotonic_ns();
  int64_t theirs = duration_cast<nanoseconds>(s2 - s1).count();
  int64_t ours = o2 - o1;
  EXPECT_GE(theirs, 150 * 1000000LL);
  EXPECT_NEAR(static_cast<double>(theirs), static_cast<double>(ours),
    20.0 * 1000000);
}

TEST_F(ClockTest, LoopTimersRunOnThisClock) {
  if (!GCU_LOOP_SUPPORTED) {
    GTEST_SKIP() << "no event loop on this platform";
  }
  // The contract clock.h states: a timer started for the time left until a
  // deadline read from this clock fires no earlier than the clock reaches it.
  GCU_Loop * loop = nullptr;
  ASSERT_EQ(GCU_LOOP_OK, gcu_loop_create(&loop, nullptr));
  struct Fired {
    GCU_Loop_Op op;
    int64_t at = -1;
  } fired;
  gcu_loop_op_init(&fired.op, [](GCU_Loop_Op *, void * user) {
    static_cast<Fired *>(user)->at = gcu_clock_monotonic_ms();
  }, &fired);
  int64_t deadline = gcu_clock_monotonic_ms() + 40;
  ASSERT_EQ(GCU_LOOP_OK, gcu_loop_timer_start(
    loop, &fired.op, static_cast<unsigned long>(deadline - gcu_clock_monotonic_ms())));
  auto end = steady_clock::now() + seconds(10);
  while (fired.at < 0 && steady_clock::now() < end) {
    ASSERT_EQ(GCU_LOOP_OK, gcu_loop_run_once(loop, 10));
  }
  EXPECT_GE(fired.at, deadline);
  EXPECT_EQ(GCU_LOOP_OK, gcu_loop_destroy(loop));
}

} // namespace

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
