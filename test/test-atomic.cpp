#include <atomic>
#include <chrono>
#include <climits>
#include <limits>
#include <thread>
#include <vector>
#include <cstdint>
#include <gtest/gtest.h>
#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/cutil/thread.h>

using namespace std;

namespace {

constexpr int kThreads = 8;
constexpr int kPerThread = 20000;

GCU_Atomic_Int shared_int;
GCU_Atomic_Size shared_size;
GCU_Atomic_Flag shared_flag;
GCU_Atomic_Int winners;

GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION hammer_add(GCU_THREAD_FUNC_ARG_T) {
  for (int i = 0; i < kPerThread; ++i) {
    gcu_atomic_int_fetch_add(&shared_int, 1);
  }
  return (GCU_THREAD_FUNC_RETURN_T)0;
}

GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION hammer_add_sub(GCU_THREAD_FUNC_ARG_T) {
  for (int i = 0; i < kPerThread; ++i) {
    gcu_atomic_size_fetch_add(&shared_size, 3);
    gcu_atomic_size_fetch_sub(&shared_size, 2);
  }
  return (GCU_THREAD_FUNC_RETURN_T)0;
}

GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION race_for_the_flag(GCU_THREAD_FUNC_ARG_T) {
  if (!gcu_atomic_flag_test_and_set(&shared_flag)) {
    gcu_atomic_int_fetch_add(&winners, 1);
  }
  return (GCU_THREAD_FUNC_RETURN_T)0;
}

// A counter incremented with load-then-store instead of fetch_add: the
// operation the atomic exists to replace. Used only to show the test can
// detect a lost update at all.
GCU_Atomic_Int unsafe_counter;
GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION hammer_unsafely(GCU_THREAD_FUNC_ARG_T) {
  for (int i = 0; i < kPerThread; ++i) {
    int32_t v = gcu_atomic_int_load(&unsafe_counter);
    gcu_atomic_int_store(&unsafe_counter, v + 1);
  }
  return (GCU_THREAD_FUNC_RETURN_T)0;
}

} // namespace

TEST(Atomic, IntSingleThreadedOperations) {
  GCU_Atomic_Int a;
  gcu_atomic_int_init(&a, 5);
  ASSERT_EQ(5, gcu_atomic_int_load(&a));

  gcu_atomic_int_store(&a, -7);
  ASSERT_EQ(-7, gcu_atomic_int_load(&a));

  ASSERT_EQ(-7, gcu_atomic_int_exchange(&a, 11));
  ASSERT_EQ(11, gcu_atomic_int_load(&a));

  ASSERT_EQ(11, gcu_atomic_int_fetch_add(&a, 4));
  ASSERT_EQ(15, gcu_atomic_int_load(&a));

  ASSERT_EQ(15, gcu_atomic_int_fetch_sub(&a, 20));
  ASSERT_EQ(-5, gcu_atomic_int_load(&a));
}

TEST(Atomic, IntCompareExchangeReportsWhatItFound) {
  GCU_Atomic_Int a;
  gcu_atomic_int_init(&a, 10);

  int32_t expected = 99;
  ASSERT_FALSE(gcu_atomic_int_compare_exchange(&a, &expected, 42));
  // The documented behaviour a retry loop depends on: on failure, `expected`
  // is overwritten with the value actually found, so the caller need not
  // re-read.
  ASSERT_EQ(10, expected);
  ASSERT_EQ(10, gcu_atomic_int_load(&a));

  ASSERT_TRUE(gcu_atomic_int_compare_exchange(&a, &expected, 42));
  ASSERT_EQ(10, expected) << "expected was modified on success";
  ASSERT_EQ(42, gcu_atomic_int_load(&a));
}

TEST(Atomic, SubtractingTheMostNegativeValueDoesNotOverflow) {
  // The Windows branch negates the subtrahend to reuse ExchangeAdd, and
  // -INT32_MIN is undefined in the signed domain. Pinned on both platforms so
  // the branch that cannot run here still has its contract stated.
  GCU_Atomic_Int a;
  gcu_atomic_int_init(&a, 0);
  ASSERT_EQ(0, gcu_atomic_int_fetch_sub(&a, INT32_MIN));
  ASSERT_EQ(INT32_MIN, gcu_atomic_int_load(&a));
}

TEST(Atomic, SizeSingleThreadedOperations) {
  GCU_Atomic_Size a;
  gcu_atomic_size_init(&a, 0);
  ASSERT_EQ(0u, gcu_atomic_size_load(&a));

  ASSERT_EQ(0u, gcu_atomic_size_fetch_add(&a, 100));
  ASSERT_EQ(100u, gcu_atomic_size_load(&a));
  ASSERT_EQ(100u, gcu_atomic_size_fetch_sub(&a, 40));
  ASSERT_EQ(60u, gcu_atomic_size_load(&a));
  ASSERT_EQ(60u, gcu_atomic_size_exchange(&a, 7));
  ASSERT_EQ(7u, gcu_atomic_size_load(&a));

  size_t expected = 7;
  ASSERT_TRUE(gcu_atomic_size_compare_exchange(&a, &expected, SIZE_MAX));
  ASSERT_EQ(SIZE_MAX, gcu_atomic_size_load(&a));
  // Wrapping is defined for an unsigned type and is the documented behaviour.
  ASSERT_EQ(SIZE_MAX, gcu_atomic_size_fetch_add(&a, 1));
  ASSERT_EQ(0u, gcu_atomic_size_load(&a));
}

TEST(Atomic, PointerOperations) {
  int one = 1;
  int two = 2;
  GCU_Atomic_Ptr p;
  gcu_atomic_ptr_init(&p, nullptr);
  ASSERT_EQ(nullptr, gcu_atomic_ptr_load(&p));

  gcu_atomic_ptr_store(&p, &one);
  ASSERT_EQ(&one, gcu_atomic_ptr_load(&p));
  ASSERT_EQ(&one, gcu_atomic_ptr_exchange(&p, &two));
  ASSERT_EQ(&two, gcu_atomic_ptr_load(&p));

  void * expected = &one;
  ASSERT_FALSE(gcu_atomic_ptr_compare_exchange(&p, &expected, nullptr));
  ASSERT_EQ(&two, expected);
  ASSERT_TRUE(gcu_atomic_ptr_compare_exchange(&p, &expected, nullptr));
  ASSERT_EQ(nullptr, gcu_atomic_ptr_load(&p));
}

TEST(Atomic, FlagOperations) {
  GCU_Atomic_Flag f;
  gcu_atomic_flag_init(&f);
  ASSERT_FALSE(gcu_atomic_flag_load(&f));

  ASSERT_FALSE(gcu_atomic_flag_test_and_set(&f)) << "first set reported as a repeat";
  ASSERT_TRUE(gcu_atomic_flag_load(&f));
  ASSERT_TRUE(gcu_atomic_flag_test_and_set(&f)) << "second set reported as first";

  gcu_atomic_flag_clear(&f);
  ASSERT_FALSE(gcu_atomic_flag_load(&f));
  ASSERT_FALSE(gcu_atomic_flag_test_and_set(&f));
}

TEST(Atomic, LoadingThroughAConstPointerCompilesAndReads) {
  // The signatures take const, and the builtins underneath do not, so the
  // const is cast away in one place. If that ever stops compiling, it stops
  // here rather than in a consumer.
  GCU_Atomic_Int a;
  gcu_atomic_int_init(&a, 3);
  const GCU_Atomic_Int * ca = &a;
  ASSERT_EQ(3, gcu_atomic_int_load(ca));
}

TEST(Atomic, FetchAddLosesNothingUnderContention) {
  // The point of the module. 160,000 increments across 8 threads must all
  // land.
  gcu_atomic_int_init(&shared_int, 0);
  GCU_Thread t[kThreads];
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_create(&t[i], hammer_add, nullptr));
  }
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_join(t[i]));
  }
  ASSERT_EQ(kThreads * kPerThread, gcu_atomic_int_load(&shared_int));
}

TEST(Atomic, TheContentionTestCanDetectALostUpdate) {
  // Without this, FetchAddLosesNothingUnderContention proves nothing: if the
  // threads never actually overlapped, a non-atomic increment would pass it
  // too. Load-then-store over the same shape must lose updates; if it does
  // not, the contention above is not real and the test above is not a test.
  //
  // Attempted more than once, because losing an update needs two threads
  // inside the same load-store window at the same instant, which needs them
  // to be running at the same instant. With every core busy -- which is what
  // running the whole suite looks like -- they time-slice instead, and a
  // slice boundary falls in that window only occasionally. Measured: 0
  // failures in 60 runs on an idle machine, 2 in 30 with all 12 cores
  // saturated. A single attempt is a bet on the scheduler, and losing it
  // reads as a defect in the atomics. Eight attempts were still over in a
  // tenth of a second and lost it in 5 runs of 80 on a loaded machine, so
  // what is bounded is the time: an idle machine stops at the first attempt.
  //
  // The window is deliberately NOT widened to make a loss more likely. This
  // is a control for the test above, so it has to contend the same way that
  // test does; a control with an easier shape would pass while telling you
  // nothing about the shape you care about.
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  int32_t total = 0;
  int attempts = 0;
  do {
    ++attempts;
    gcu_atomic_int_init(&unsafe_counter, 0);
    GCU_Thread t[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      ASSERT_EQ(0, gcu_thread_create(&t[i], hammer_unsafely, nullptr));
    }
    for (int i = 0; i < kThreads; ++i) {
      ASSERT_EQ(0, gcu_thread_join(t[i]));
    }
    total = gcu_atomic_int_load(&unsafe_counter);
    if (total < kThreads * kPerThread) {
      return;
    }
  } while (std::chrono::steady_clock::now() < deadline);
  FAIL() << "load-then-store lost nothing in " << attempts << " attempts, so "
            "the threads never ran concurrently and the atomic test above is "
            "not exercising anything (last total " << total << " of "
         << (kThreads * kPerThread) << ")";
}

TEST(Atomic, SizeAddAndSubtractBalanceUnderContention) {
  gcu_atomic_size_init(&shared_size, 0);
  GCU_Thread t[kThreads];
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_create(&t[i], hammer_add_sub, nullptr));
  }
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_join(t[i]));
  }
  ASSERT_EQ((size_t)(kThreads * kPerThread), gcu_atomic_size_load(&shared_size));
}

TEST(Atomic, ExactlyOneThreadWinsTheFlag) {
  gcu_atomic_flag_init(&shared_flag);
  gcu_atomic_int_init(&winners, 0);

  GCU_Thread t[kThreads];
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_create(&t[i], race_for_the_flag, nullptr));
  }
  for (int i = 0; i < kThreads; ++i) {
    ASSERT_EQ(0, gcu_thread_join(t[i]));
  }
  ASSERT_EQ(1, gcu_atomic_int_load(&winners))
      << gcu_atomic_int_load(&winners) << " threads saw the flag unset";
}

// ---- Fixed-width atomics on an address (CU-5) ----------------------------

namespace {

// One width's operations, so each test runs at 8, 16, 32 and 64 bits.
template <typename T>
struct Ops {
  T (*load)(const T *);
  void (*store)(T *, T);
  T (*exchange)(T *, T);
  T (*add)(T *, T);
  T (*sub)(T *, T);
  T (*and_)(T *, T);
  T (*or_)(T *, T);
  T (*xor_)(T *, T);
  bool (*cas)(T *, T *, T);
  T (*load_relaxed)(const T *);
  void (*store_relaxed)(T *, T);
  T (*load_acquire)(const T *);
  void (*store_release)(T *, T);
};

#define OPS(W) Ops<uint##W##_t>{gcu_atomic_load_u##W, gcu_atomic_store_u##W, \
    gcu_atomic_exchange_u##W, gcu_atomic_fetch_add_u##W, gcu_atomic_fetch_sub_u##W, \
    gcu_atomic_fetch_and_u##W, gcu_atomic_fetch_or_u##W, gcu_atomic_fetch_xor_u##W, \
    gcu_atomic_compare_exchange_u##W, gcu_atomic_load_relaxed_u##W, \
    gcu_atomic_store_relaxed_u##W, gcu_atomic_load_acquire_u##W, \
    gcu_atomic_store_release_u##W}

template <typename T>
void check_width(const Ops<T> & o) {
  const T max = std::numeric_limits<T>::max();
  const T high = (T)(T(1) << (sizeof(T) * 8 - 1)); // the top bit alone
  alignas(8) T v = 0;
  o.store(&v, (T)0x5A);
  EXPECT_EQ(o.load(&v), (T)0x5A);
  EXPECT_EQ(o.exchange(&v, high), (T)0x5A);
  EXPECT_EQ(o.load(&v), high) << "the whole width is written";
  EXPECT_EQ(o.add(&v, high), high);
  EXPECT_EQ(o.load(&v), (T)0) << "add wraps";
  EXPECT_EQ(o.sub(&v, 1), (T)0);
  EXPECT_EQ(o.load(&v), max) << "subtract wraps";
  EXPECT_EQ(o.and_(&v, (T)0x0F), max);
  EXPECT_EQ(o.load(&v), (T)0x0F);
  EXPECT_EQ(o.or_(&v, (T)0x30), (T)0x0F);
  EXPECT_EQ(o.load(&v), (T)0x3F);
  EXPECT_EQ(o.xor_(&v, (T)0x11), (T)0x3F);
  EXPECT_EQ(o.load(&v), (T)0x2E);
  T expected = 1;
  EXPECT_FALSE(o.cas(&v, &expected, 9));
  EXPECT_EQ(expected, (T)0x2E) << "a failed compare-exchange writes back what it found";
  EXPECT_EQ(o.load(&v), (T)0x2E) << "and changes nothing";
  EXPECT_TRUE(o.cas(&v, &expected, high));
  EXPECT_EQ(o.load(&v), high);
  o.store_relaxed(&v, max);
  EXPECT_EQ(o.load_relaxed(&v), max);
  o.store_release(&v, (T)7);
  EXPECT_EQ(o.load_acquire(&v), (T)7);
  // Neighbours are untouched: a narrow operation is not done on a wider word.
  alignas(8) T row[3] = {max, 0, max};
  o.store(&row[1], (T)1);
  o.add(&row[1], max);
  o.or_(&row[1], high);
  o.store_relaxed(&row[1], (T)3);
  EXPECT_EQ(row[0], max);
  EXPECT_EQ(row[1], (T)3);
  EXPECT_EQ(row[2], max);
}

template <typename T>
void check_contended_add(const Ops<T> & o) {
  alignas(8) T v = 0;
  constexpr int threads = 4;
  constexpr int each = 20000;
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t) {
    pool.emplace_back([&] {
      for (int i = 0; i < each; ++i) {
        o.add(&v, 3);
        o.sub(&v, 2);
      }
    });
  }
  for (auto & t : pool) {
    t.join();
  }
  EXPECT_EQ(o.load(&v), (T)(threads * each)) << "modulo the width";
}

// A writer alternating two patterns with relaxed stores; a relaxed reader
// must only ever see one of them. A torn 64-bit access on a 32-bit target
// would show a mix.
template <typename T>
void check_no_tearing(const Ops<T> & o) {
  const T a = 0;
  const T b = std::numeric_limits<T>::max();
  alignas(8) T v = a;
  std::atomic<bool> done{false};
  std::thread writer([&] {
    for (int i = 0; i < 200000; ++i) {
      o.store_relaxed(&v, (i & 1) ? a : b);
    }
    done = true;
  });
  size_t torn = 0;
  size_t reads = 0;
  while (!done) {
    T seen = o.load_relaxed(&v);
    torn += seen != a && seen != b;
    ++reads;
  }
  writer.join();
  EXPECT_EQ(torn, 0u) << "of " << reads << " reads";
}

} // namespace

TEST(AtomicFixed, EveryOperationAtEveryWidthReturnsAndWritesTheWholeValue) {
  check_width(OPS(8));
  check_width(OPS(16));
  check_width(OPS(32));
  check_width(OPS(64));
}

TEST(AtomicFixed, AddAndSubtractBalanceUnderContentionAtEveryWidth) {
  check_contended_add(OPS(8));
  check_contended_add(OPS(16));
  check_contended_add(OPS(32));
  check_contended_add(OPS(64));
}

TEST(AtomicFixed, ARelaxedAccessNeverTears) {
  check_no_tearing(OPS(16));
  check_no_tearing(OPS(32));
  check_no_tearing(OPS(64));
}

TEST(AtomicFixed, AnAcquireLoadSeesWhatTheReleasingThreadWroteBefore) {
  // Message passing: the payload is written plainly, then published with a
  // release store; whoever sees the flag with an acquire load sees the payload.
  for (int round = 0; round < 200; ++round) {
    uint64_t payload = 0;
    alignas(8) uint32_t flag = 0;
    std::thread writer([&] {
      payload = 0xC0FFEE00u + (uint64_t)round;
      gcu_atomic_store_release_u32(&flag, 1);
    });
    while (gcu_atomic_load_acquire_u32(&flag) == 0) {
    }
    EXPECT_EQ(payload, 0xC0FFEE00u + (uint64_t)round);
    writer.join();
  }
}

TEST(AtomicFixed, TheFourWidthsAndNoOthersAreLockFree) {
  EXPECT_TRUE(gcu_atomic_is_lock_free(1));
  EXPECT_TRUE(gcu_atomic_is_lock_free(2));
  EXPECT_TRUE(gcu_atomic_is_lock_free(4));
  // 8 bytes are lock-free only where the target has them; check-atomic-locked64
  // builds the other arm, and a 32-bit PowerPC build is one by itself.
#if defined(GCU_ATOMIC_FORCE_LOCKED_64) || \
    (defined(__GCC_ATOMIC_LLONG_LOCK_FREE) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2)
  EXPECT_FALSE(gcu_atomic_is_lock_free(8));
#else
  EXPECT_TRUE(gcu_atomic_is_lock_free(8));
#endif
  EXPECT_FALSE(gcu_atomic_is_lock_free(0));
  EXPECT_FALSE(gcu_atomic_is_lock_free(3));
  EXPECT_FALSE(gcu_atomic_is_lock_free(16));
}

// ---- Waiting on an address ------------------------------------------------

namespace {

template <typename T>
GCU_Atomic_Wait wait_on(const T * address, T expected, int64_t timeout_ns) {
  if constexpr (sizeof(T) == 4) {
    return gcu_atomic_wait_u32(address, expected, timeout_ns);
  } else {
    return gcu_atomic_wait_u64(address, expected, timeout_ns);
  }
}

template <typename T>
void check_wait_basics() {
  alignas(8) T v = 5;
  EXPECT_EQ(wait_on<T>(&v, 4, -1), GCU_ATOMIC_WAIT_NOT_EQUAL) << "never sleeps";
  EXPECT_EQ(wait_on<T>(&v, 5, 0), GCU_ATOMIC_WAIT_TIMED_OUT) << "zero only checks";
  EXPECT_EQ(wait_on<T>(&v, 4, 0), GCU_ATOMIC_WAIT_NOT_EQUAL);
  auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(wait_on<T>(&v, 5, 20000000), GCU_ATOMIC_WAIT_TIMED_OUT);
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(20))
      << "a timeout never ends early";
  gcu_atomic_notify_one(&v); // nobody waits: nothing happens
  gcu_atomic_notify_all(&v);
}

// A waiter sleeps on 0; the main thread stores 1 and notifies. The waiter
// must return, and a value it re-reads is 1. Bounded, so a lost wake fails
// rather than hangs.
template <typename T>
void check_woken(bool all) {
  alignas(8) T v = 0;
  std::atomic<int> state{0}; // 1 waiting, 2 returned
  GCU_Atomic_Wait got = GCU_ATOMIC_WAIT_TIMED_OUT;
  std::thread waiter([&] {
    state = 1;
    // A spurious wake is allowed, so loop on the value as a caller does.
    do {
      got = wait_on<T>(&v, 0, 5000000000);
    } while (got == GCU_ATOMIC_WAIT_WOKEN && (sizeof(T) == 4
        ? gcu_atomic_load_u32(reinterpret_cast<uint32_t *>(&v))
        : gcu_atomic_load_u64(reinterpret_cast<uint64_t *>(&v))) == 0);
    state = 2;
  });
  while (state != 1) {
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20)); // let it sleep
  EXPECT_EQ(state.load(), 1) << "it slept while the value was unchanged";
  if constexpr (sizeof(T) == 4) {
    gcu_atomic_store_u32(reinterpret_cast<uint32_t *>(&v), 1);
  } else {
    gcu_atomic_store_u64(reinterpret_cast<uint64_t *>(&v), 1);
  }
  if (all) {
    gcu_atomic_notify_all(&v);
  } else {
    gcu_atomic_notify_one(&v);
  }
  waiter.join();
  EXPECT_NE(got, GCU_ATOMIC_WAIT_TIMED_OUT) << "woken, not timed out";
}

template <typename T>
void check_notify_all_wakes_every_waiter() {
  alignas(8) T v = 0;
  constexpr int n = 4;
  std::atomic<int> asleep{0};
  std::atomic<int> returned{0};
  std::vector<std::thread> pool;
  for (int i = 0; i < n; ++i) {
    pool.emplace_back([&] {
      ++asleep;
      while (wait_on<T>(&v, 0, 5000000000) == GCU_ATOMIC_WAIT_WOKEN && (sizeof(T) == 4
          ? gcu_atomic_load_u32(reinterpret_cast<uint32_t *>(&v))
          : gcu_atomic_load_u64(reinterpret_cast<uint64_t *>(&v))) == 0) {
      }
      ++returned;
    });
  }
  while (asleep != n) {
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  if constexpr (sizeof(T) == 4) {
    gcu_atomic_store_u32(reinterpret_cast<uint32_t *>(&v), 1);
  } else {
    gcu_atomic_store_u64(reinterpret_cast<uint64_t *>(&v), 1);
  }
  auto start = std::chrono::steady_clock::now();
  gcu_atomic_notify_all(&v);
  for (auto & t : pool) {
    t.join();
  }
  EXPECT_EQ(returned.load(), n);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(4))
      << "they were woken, not timed out";
}

} // namespace

namespace {

// A waiter and a notifier pass a counter back and forth with no pause, so the
// notifier's store and notify land at every point of the waiter's path into
// its sleep -- including between its first check of the value and the sleep,
// where a wait that did not re-check under its lock would miss the wake and
// sleep its whole timeout. Each lost wake shows as a timed-out wait.
template <typename T>
void check_no_lost_wake() {
  alignas(8) T v = 0;
  constexpr int rounds = 20000;
  std::atomic<int> timed_out{0};
  std::atomic<int> ready{0}; // rounds the waiter has reached
  auto load = [&] {
    if constexpr (sizeof(T) == 4) {
      return (T)gcu_atomic_load_u32(reinterpret_cast<uint32_t *>(&v));
    } else {
      return (T)gcu_atomic_load_u64(reinterpret_cast<uint64_t *>(&v));
    }
  };
  auto store = [&](T x) {
    if constexpr (sizeof(T) == 4) {
      gcu_atomic_store_u32(reinterpret_cast<uint32_t *>(&v), (uint32_t)x);
    } else {
      gcu_atomic_store_u64(reinterpret_cast<uint64_t *>(&v), (uint64_t)x);
    }
  };
  std::thread waiter([&] {
    // Waits for each odd value to become the next even one.
    for (int i = 0; i < rounds; ++i) {
      T odd = (T)(2 * i + 1);
      while (load() != odd) {
      }
      ready = i + 1;
      while (load() == odd) {
        if (wait_on<T>(&v, odd, 1000000000) == GCU_ATOMIC_WAIT_TIMED_OUT) {
          ++timed_out;
        }
      }
    }
  });
  for (int i = 0; i < rounds; ++i) {
    store((T)(2 * i + 1));
    while (ready != i + 1) {
    }
    // The waiter is somewhere between its announcement and its sleep.
    store((T)(2 * i + 2));
    gcu_atomic_notify_one(&v);
  }
  waiter.join();
  EXPECT_EQ(timed_out.load(), 0) << "a wake was lost";
}

} // namespace

TEST(AtomicWait, NoWakeIsLostWhenTheStoreRacesTheSleep) {
  check_no_lost_wake<uint32_t>();
  check_no_lost_wake<uint64_t>();
}

TEST(AtomicWait, NotEqualTimeoutAndZeroAt32Bits) {
  check_wait_basics<uint32_t>();
}

TEST(AtomicWait, NotEqualTimeoutAndZeroAt64Bits) {
  check_wait_basics<uint64_t>();
}

TEST(AtomicWait, ANotifyWakesASleeperAtEachWidth) {
  check_woken<uint32_t>(false);
  check_woken<uint32_t>(true);
  check_woken<uint64_t>(false);
  check_woken<uint64_t>(true);
}

TEST(AtomicWait, NotifyAllWakesEveryWaiter) {
  check_notify_all_wakes_every_waiter<uint32_t>();
  check_notify_all_wakes_every_waiter<uint64_t>();
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
