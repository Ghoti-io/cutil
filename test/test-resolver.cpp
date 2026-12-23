/**
 * @file
 *
 * Tests for the resolver (resolver.h): answers arrive on the loop's thread,
 * cancel and destroy never wait for the system's call, a canceled lookup
 * keeps its place against the cap until its call returns, and the limits
 * refuse rather than shorten.
 *
 * Most tests answer through a scripted query in place of the system's
 * resolver, so that a test decides when a lookup is in its call and when it
 * returns, and needs no name server.  The system's resolver is asked only
 * for numeric addresses, which it answers without one.
 *
 * `make check-network-defects` builds the library with an answer delivered
 * from the lookup's thread, and with a cancel that waits for the call, and
 * requires the two tests named there to fail.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>
#include <ghoti.io/cutil/loop.h>
#include <ghoti.io/cutil/resolver.h>
#include <ghoti.io/cutil/socket.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#endif

#include "hang-guard.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <ghoti.io/cutil/thread.h>

using namespace std;
using namespace std::chrono;

namespace {

/**
 * Answers in place of the system's resolver.  Names it knows:
 *
 *   both.test   two IPv4 and one IPv6 address, whatever was asked
 *   v4.test     one IPv4 address; nothing for IPv6
 *   two.test    exactly two IPv4 addresses
 *   dup.test    192.0.2.1 twice, then 192.0.2.2: duplicates to drop
 *   over.test   claims one address more than it had room for
 *   system.test ERR_OS with EAI_SYSTEM-style codes: error 11, os_error 2
 *   many.test   three addresses: a limit below that is ERR_LIMIT
 *   again.test  TRY_AGAIN
 *   odd.test    a result the contract does not allow
 *
 * Anything else is NOT_FOUND.  While `closed`, every call waits for the
 * gate to open (or for `timeout`, so that a defect cannot hang the test).
 */
struct Script {
  mutex lock;
  condition_variable changed;
  bool closed = false;
  bool closed4 = false;   // Holds only IPv4 lookups.
  bool closed6 = false;   // Holds only IPv6 lookups.
  milliseconds timeout{3000};
  int entered = 0;
  int returned = 0;
  int active = 0;
  int most_active = 0;
  set<thread::id> threads;
  // Whether SIGINT was blocked on the thread of the last call: 1, 0, or -1
  // before any call (and always on Windows, which has no signal masks).
  atomic<int> sigint_blocked{-1};

  void open() {
    lock_guard<mutex> held(lock);
    closed = closed4 = closed6 = false;
    changed.notify_all();
  }

  void openFamily(GCU_Socket_Family family) {
    lock_guard<mutex> held(lock);
    (family == GCU_SOCKET_IPV4 ? closed4 : closed6) = false;
    changed.notify_all();
  }

  /** Wait until @p n calls have entered. */
  bool waitEntered(int n, milliseconds limit = milliseconds(5000)) {
    unique_lock<mutex> held(lock);
    return changed.wait_for(held, limit, [&] { return entered >= n; });
  }

  int returnedNow() {
    lock_guard<mutex> held(lock);
    return returned;
  }

  static GCU_Resolver_Result query(void * data, const char * name,
      GCU_Socket_Family family, GCU_Socket_Type, GCU_Socket_Address * out,
      size_t capacity, size_t * count, int * error, int * os_error) {
    Script * self = static_cast<Script *>(data);
#ifndef _WIN32
    sigset_t mask;
    if (pthread_sigmask(SIG_BLOCK, nullptr, &mask) == 0) {
      self->sigint_blocked = sigismember(&mask, SIGINT) == 1 ? 1 : 0;
    }
#endif
    {
      unique_lock<mutex> held(self->lock);
      self->threads.insert(this_thread::get_id());
      ++self->entered;
      ++self->active;
      self->most_active = max(self->most_active, self->active);
      self->changed.notify_all();
      self->changed.wait_for(held, self->timeout, [&] {
        return !self->closed
          && !(family == GCU_SOCKET_IPV4 && self->closed4)
          && !(family == GCU_SOCKET_IPV6 && self->closed6);
      });
      --self->active;
      ++self->returned;
      self->changed.notify_all();
    }
    string n = name;
    vector<GCU_Socket_Address> found;
    GCU_Socket_Address a;
    if (n == "both.test") {
      gcu_socket_address_parse(&a, "192.0.2.1", 9);
      found.push_back(a);
      gcu_socket_address_parse(&a, "2001:db8::1", 9);
      found.push_back(a);
      gcu_socket_address_parse(&a, "192.0.2.2", 9);
      found.push_back(a);
    }
    else if (n == "v4.test" && family == GCU_SOCKET_IPV4) {
      gcu_socket_address_parse(&a, "198.51.100.7", 0);
      found.push_back(a);
    }
    else if (n == "two.test") {
      for (const char * text : {"203.0.113.8", "203.0.113.9"}) {
        gcu_socket_address_parse(&a, text, 0);
        found.push_back(a);
      }
    }
    else if (n == "dup.test") {
      for (const char * text : {"192.0.2.1", "192.0.2.1", "192.0.2.2"}) {
        gcu_socket_address_parse(&a, text, 0);
        found.push_back(a);
      }
    }
    else if (n == "over.test") {
      *count = capacity + 1;
      return GCU_RESOLVER_OK;
    }
    else if (n == "system.test") {
      *error = 11;
      *os_error = 2;
      return GCU_RESOLVER_ERR_OS;
    }
    else if (n == "many.test") {
      for (const char * text : {"203.0.113.1", "203.0.113.2", "203.0.113.3"}) {
        gcu_socket_address_parse(&a, text, 0);
        found.push_back(a);
      }
    }
    else if (n == "again.test") {
      *error = 77;
      return GCU_RESOLVER_TRY_AGAIN;
    }
    else if (n == "odd.test") {
      *error = 5;
      return static_cast<GCU_Resolver_Result>(999);
    }
    if (found.empty()) {
      return GCU_RESOLVER_NOT_FOUND;
    }
    if (found.size() > capacity) {
      return GCU_RESOLVER_ERR_LIMIT;
    }
    memcpy(out, found.data(), found.size() * sizeof(GCU_Socket_Address));
    *count = found.size();
    return GCU_RESOLVER_OK;
  }
};

/**
 * A lookup record with a copy of what its answer said and the thread its
 * callback ran on.  Never copied or moved: the resolver holds its address.
 */
struct Look {
  GCU_Resolver_Lookup lookup;
  atomic<int> calls{0};
  thread::id tid;
  GCU_Resolver_Result status = GCU_RESOLVER_RESULT_COUNT;
  int error = -1;
  int osError = -1;
  string name;
  GCU_Socket_Family family = (GCU_Socket_Family)0;
  GCU_Socket_Type type = (GCU_Socket_Type)0;
  vector<GCU_Socket_Address> addresses;
  bool addressesNull = false;
  function<void(Look &)> then;

  Look() { gcu_resolver_lookup_init(&lookup, &Look::cb, this); }
  Look(const Look &) = delete;
  Look & operator=(const Look &) = delete;

  static void cb(GCU_Resolver_Lookup *, const GCU_Resolver_Answer * a,
      void * user) {
    Look * self = static_cast<Look *>(user);
    self->tid = this_thread::get_id();
    self->status = a->status;
    self->error = a->error;
    self->osError = a->os_error;
    self->name = a->name ? a->name : "";
    self->family = a->family;
    self->type = a->type;
    self->addressesNull = a->addresses == nullptr;
    self->addresses.assign(a->addresses, a->addresses + a->count);
    EXPECT_EQ(sizeof(GCU_Resolver_Answer), a->size);
    ++self->calls;
    if (self->then) {
      self->then(*self);
    }
  }
};

string text(const GCU_Socket_Address & a) {
  char buffer[GCU_SOCKET_ADDRESS_STRING_MAX];
  EXPECT_EQ(GCU_SOCKET_OK, gcu_socket_address_format(&a, buffer, sizeof(buffer)));
  return buffer;
}

/** Counts allocations, so a test can see the last free. */
struct Counting {
  atomic<long> live{0};
  atomic<int> failNext{0};
};
void * countMalloc(void * ctx, size_t size) {
  Counting * c = static_cast<Counting *>(ctx);
  if (c->failNext.exchange(0)) return nullptr;
  ++c->live;
  return malloc(size);
}
void * countCalloc(void * ctx, size_t n, size_t size) {
  Counting * c = static_cast<Counting *>(ctx);
  if (c->failNext.exchange(0)) return nullptr;
  ++c->live;
  return calloc(n, size);
}
void * countRealloc(void * ctx, void * p, size_t size) {
  Counting * c = static_cast<Counting *>(ctx);
  if (!p) ++c->live;
  return realloc(p, size);
}
void countFree(void * ctx, void * p) {
  Counting * c = static_cast<Counting *>(ctx);
  if (p) --c->live;
  free(p);
}

/** Runs a function when it goes out of scope. */
struct AtExit {
  std::function<void()> run;
  ~AtExit() { run(); }
};

class ResolverTest : public ghoti_test::HangGuarded<60> {
protected:
  GCU_Loop * loop = nullptr;
  GCU_Resolver * resolver = nullptr;
  Script script;

  void SetUp() override {
    ghoti_test::HangGuarded<60>::SetUp();
    if (!GCU_LOOP_SUPPORTED) {
      GTEST_SKIP() << "no event loop on this platform";
    }
    ASSERT_EQ(GCU_LOOP_OK, gcu_loop_create(&loop, nullptr));
  }

  /**
   * Destroy the resolver and wait for its threads to return every block to
   * @p counts.  A test whose allocator lives on its stack runs this before
   * returning (through an AtExit, so an ASSERT's early return does too):
   * TearDown runs after the allocator is gone.
   */
  void releaseInto(Counting & counts) {
    script.open();
    gcu_resolver_destroy(resolver);
    resolver = nullptr;
    auto end = steady_clock::now() + seconds(10);
    while (counts.live.load() != 0 && steady_clock::now() < end) {
      if (loop) {
        gcu_loop_run_once(loop, 2);
      }
      else {
        this_thread::sleep_for(milliseconds(2));
      }
    }
    EXPECT_EQ(0, counts.live.load()) << "blocks outlived the resolver";
  }

  void TearDown() override {
    // A test that left the gate closed would leave threads waiting out the
    // script's timeout after the script is gone.
    script.open();
    gcu_resolver_destroy(resolver);
    resolver = nullptr;
    if (loop) {
      EXPECT_EQ(GCU_LOOP_OK, gcu_loop_destroy(loop));
      loop = nullptr;
    }
    // Threads still in the script must leave it before it goes out of scope.
    auto end = steady_clock::now() + seconds(10);
    while (steady_clock::now() < end) {
      {
        lock_guard<mutex> held(script.lock);
        if (script.active == 0) break;
      }
      this_thread::sleep_for(milliseconds(5));
    }
    ghoti_test::HangGuarded<60>::TearDown();
  }

  /** A resolver answering through the script, with these limits. */
  void scripted(size_t running = 8, size_t queued = 256, size_t addresses = 64,
      const GCU_Allocator * allocator = nullptr,
      GCU_Resolver_Post post = nullptr) {
    GCU_Resolver_Config config;
    gcu_resolver_config_default(&config);
    config.max_running = running;
    config.max_queued = queued;
    config.max_addresses = addresses;
    config.query = &Script::query;
    config.query_data = &script;
    config.allocator = allocator;
    config.post = post;
    ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, &config));
  }

  GCU_Resolver_Result start(Look & l, const char * name,
      GCU_Socket_Family family = GCU_SOCKET_IPV4, uint16_t port = 443,
      GCU_Socket_Type type = GCU_SOCKET_STREAM) {
    return gcu_resolver_lookup_start(
      resolver, loop, &l.lookup, name, port, family, type);
  }

  /** Run the loop until @p done or the time is up. */
  bool pump(const function<bool()> & done, int limitMs = 8000) {
    auto end = steady_clock::now() + milliseconds(limitMs);
    while (!done()) {
      if (steady_clock::now() > end) return false;
      EXPECT_EQ(GCU_LOOP_OK, gcu_loop_run_once(loop, 10));
    }
    return true;
  }

  /** Run the loop for a fixed time, delivering whatever comes. */
  void settle(int ms) {
    auto end = steady_clock::now() + milliseconds(ms);
    while (steady_clock::now() < end) {
      EXPECT_EQ(GCU_LOOP_OK, gcu_loop_run_once(loop, 5));
    }
  }

  /** Wait, without the loop, until the resolver has nothing running. */
  bool drained(int limitMs = 8000) {
    auto end = steady_clock::now() + milliseconds(limitMs);
    while (gcu_resolver_count_running(resolver) != 0) {
      if (steady_clock::now() > end) return false;
      this_thread::sleep_for(milliseconds(2));
    }
    return true;
  }
};

//
// Delivery.
//

TEST_F(ResolverTest, AnswersArriveOnTheLoopThreadAndNeverInsideStart) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  EXPECT_EQ(0, l.calls.load()) << "answered from inside start";
  EXPECT_TRUE(gcu_resolver_lookup_is_pending(&l.lookup));
  // The lookup itself ran on a thread of the resolver's ...
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  {
    lock_guard<mutex> held(script.lock);
    ASSERT_EQ(1u, script.threads.size());
    EXPECT_EQ(0u, script.threads.count(this_thread::get_id()));
  }
  // ... and its answer came back to this one, the loop's.
  EXPECT_EQ(this_thread::get_id(), l.tid);
  EXPECT_EQ(1, l.calls.load());
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
}

#ifndef _WIN32
TEST_F(ResolverTest, TheResolverThreadsBlockSignalsAndTheStarterKeepsItsMask) {
  // A signal the application handles must reach one of its threads, not a
  // resolver thread blocked in getaddrinfo.
  sigset_t unblock;
  sigemptyset(&unblock);
  sigaddset(&unblock, SIGINT);
  sigset_t saved;
  ASSERT_EQ(0, pthread_sigmask(SIG_UNBLOCK, &unblock, &saved));
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  sigset_t after;
  ASSERT_EQ(0, pthread_sigmask(SIG_BLOCK, nullptr, &after));
  EXPECT_EQ(0, sigismember(&after, SIGINT))
    << "starting a lookup left SIGINT blocked on the starting thread";
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  EXPECT_EQ(1, script.sigint_blocked.load())
    << "a resolver thread can take SIGINT";
  pthread_sigmask(SIG_SETMASK, &saved, nullptr);
}
#endif

TEST_F(ResolverTest, AnAnswerHoldsOnlyTheFamilyAskedForEachWithThePort) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look v4, v6;
  ASSERT_EQ(GCU_RESOLVER_OK, start(v4, "both.test", GCU_SOCKET_IPV4, 443));
  ASSERT_EQ(GCU_RESOLVER_OK, start(v6, "both.test", GCU_SOCKET_IPV6, 8443,
    GCU_SOCKET_DATAGRAM));
  ASSERT_TRUE(pump([&] { return v4.calls.load() && v6.calls.load(); }));

  EXPECT_EQ(GCU_RESOLVER_OK, v4.status);
  EXPECT_EQ("both.test", v4.name);
  EXPECT_EQ(GCU_SOCKET_IPV4, v4.family);
  EXPECT_EQ(GCU_SOCKET_STREAM, v4.type);
  ASSERT_EQ(2u, v4.addresses.size());
  // In the order the resolver gave them.
  EXPECT_EQ("192.0.2.1:443", text(v4.addresses[0]));
  EXPECT_EQ("192.0.2.2:443", text(v4.addresses[1]));
  EXPECT_EQ(sizeof(GCU_Socket_Address), v4.addresses[0].size);

  EXPECT_EQ(GCU_RESOLVER_OK, v6.status);
  EXPECT_EQ(GCU_SOCKET_DATAGRAM, v6.type);
  ASSERT_EQ(1u, v6.addresses.size());
  EXPECT_EQ("[2001:db8::1]:8443", text(v6.addresses[0]));
}

TEST_F(ResolverTest, FailuresArriveAsAnswersWithNoAddresses) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look missing, wrongFamily, again, odd;
  ASSERT_EQ(GCU_RESOLVER_OK, start(missing, "nowhere.test"));
  ASSERT_EQ(GCU_RESOLVER_OK, start(wrongFamily, "v4.test", GCU_SOCKET_IPV6));
  ASSERT_EQ(GCU_RESOLVER_OK, start(again, "again.test"));
  ASSERT_EQ(GCU_RESOLVER_OK, start(odd, "odd.test"));
  ASSERT_TRUE(pump([&] {
    return missing.calls.load() && wrongFamily.calls.load()
      && again.calls.load() && odd.calls.load();
  }));
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, missing.status);
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, wrongFamily.status);
  EXPECT_EQ(GCU_RESOLVER_TRY_AGAIN, again.status);
  EXPECT_EQ(77, again.error);
  // A result a query may not give is answered as the system refusing.
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, odd.status);
  EXPECT_EQ(5, odd.error);
  for (Look * l : {&missing, &wrongFamily, &again, &odd}) {
    EXPECT_TRUE(l->addresses.empty());
    EXPECT_TRUE(l->addressesNull);
  }
}

TEST_F(ResolverTest, EachAddressAppearsOnceInOrder) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "dup.test", GCU_SOCKET_IPV4, 80));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  ASSERT_EQ(GCU_RESOLVER_OK, l.status);
  ASSERT_EQ(2u, l.addresses.size());
  EXPECT_EQ("192.0.2.1:80", text(l.addresses[0]));
  EXPECT_EQ("192.0.2.2:80", text(l.addresses[1]));
}

TEST_F(ResolverTest, AQueryThatClaimsMoreThanItHadRoomForIsALimit) {
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 4));
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "over.test"));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, l.status);
  EXPECT_TRUE(l.addresses.empty());
}

TEST_F(ResolverTest, AQuerysSystemErrorAndErrnoReachTheAnswer) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "system.test"));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, l.status);
  EXPECT_EQ(11, l.error);
  EXPECT_EQ(2, l.osError);
}

TEST_F(ResolverTest, MoreAddressesThanTheLimitIsALimitNotAShorterList) {
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 2));
  Look many, two;
  ASSERT_EQ(GCU_RESOLVER_OK, start(many, "many.test"));
  ASSERT_EQ(GCU_RESOLVER_OK, start(two, "two.test"));
  ASSERT_TRUE(pump([&] { return many.calls.load() && two.calls.load(); }));
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, many.status);
  EXPECT_TRUE(many.addresses.empty());
  // Exactly at the limit is not over it.
  EXPECT_EQ(GCU_RESOLVER_OK, two.status);
  EXPECT_EQ(2u, two.addresses.size());
}

//
// Each family's answer on its own (RFC 8305, section 3).
//

TEST_F(ResolverTest, EachFamilysAnswerArrivesWhileTheOtherIsStillHeld) {
  // A dialer racing IPv6 and IPv4 must get each family's answer as soon as
  // it is known.  The IPv6 query is held in the system's call while the IPv4
  // answer is delivered, and then the reverse.
  ASSERT_NO_FATAL_FAILURE(scripted());
  script.timeout = milliseconds(15000);
  for (int round = 0; round < 2; ++round) {
    GCU_Socket_Family held = round == 0 ? GCU_SOCKET_IPV6 : GCU_SOCKET_IPV4;
    GCU_Socket_Family free = round == 0 ? GCU_SOCKET_IPV4 : GCU_SOCKET_IPV6;
    {
      lock_guard<mutex> locked(script.lock);
      (held == GCU_SOCKET_IPV4 ? script.closed4 : script.closed6) = true;
    }
    Look heldLook, freeLook;
    ASSERT_EQ(GCU_RESOLVER_OK, start(heldLook, "both.test", held));
    ASSERT_EQ(GCU_RESOLVER_OK, start(freeLook, "both.test", free));
    EXPECT_TRUE(pump([&] { return freeLook.calls.load() > 0; }, 2000))
      << "round " << round << ": one family's answer waited for the other's";
    EXPECT_EQ(0, heldLook.calls.load());
    EXPECT_EQ(GCU_RESOLVER_OK, freeLook.status);
    script.openFamily(held);
    ASSERT_TRUE(pump([&] {
      return heldLook.calls.load() > 0 && freeLook.calls.load() > 0;
    }));
    EXPECT_EQ(GCU_RESOLVER_OK, heldLook.status);
  }
}

//
// The threads themselves.
//

#ifdef __linux__
// ThreadSanitizer runs a thread of its own from the first pthread_create on.
#ifdef __SANITIZE_THREAD__
constexpr int kThreadsAtRest = 2;
#else
constexpr int kThreadsAtRest = 1;
#endif

/** The threads in this process, from the kernel's own list. */
static int processThreads() {
  int count = 0;
  if (DIR * dir = opendir("/proc/self/task")) {
    while (struct dirent * entry = readdir(dir)) {
      if (entry->d_name[0] != '.') {
        ++count;
      }
    }
    closedir(dir);
  }
  return count;
}

TEST_F(ResolverTest, NoMoreThreadsThanPlacesAndNoneKeptOnceTheWorkIsDone) {
  // Counted as threads, not as lookups running: three places, ten lookups,
  // three of them canceled while in their calls and replaced.
  // Earlier tests' resolver threads end on their own, after their tests
  // have returned; the baseline is taken once they have (this program starts
  // no other thread of its own).
  auto settled = steady_clock::now() + seconds(10);
  while (processThreads() != kThreadsAtRest && steady_clock::now() < settled) {
    this_thread::sleep_for(milliseconds(2));
  }
  int baseline = processThreads();
  ASSERT_EQ(kThreadsAtRest, baseline) << "threads left over from earlier tests";
  ASSERT_NO_FATAL_FAILURE(scripted(3, 16));
  script.closed = true;
  Look looks[13];
  for (int i = 0; i < 10; ++i) {
    ASSERT_EQ(GCU_RESOLVER_OK, start(looks[i], "both.test"));
  }
  ASSERT_TRUE(script.waitEntered(3));
  this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(baseline + 3, processThreads());
  // Cancel whichever three are in their calls; their threads stay (blocked),
  // so the replacements must wait for them rather than get threads of their
  // own.
  int canceled = 0;
  for (int i = 0; i < 10 && canceled < 3; ++i) {
    if (gcu_resolver_count_running(resolver) == 0) break;
    ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&looks[i].lookup));
    ++canceled;
  }
  for (int i = 10; i < 13; ++i) {
    ASSERT_EQ(GCU_RESOLVER_OK, start(looks[i], "v4.test"));
  }
  this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(baseline + 3, processThreads());
  EXPECT_EQ(3u, gcu_resolver_count_running(resolver));
  script.open();
  ASSERT_TRUE(pump([&] {
    int answered = 0;
    for (Look & l : looks) answered += l.calls.load();
    return answered == 13 - canceled;
  }));
  // Every thread ends once the queue is empty; none is kept idle.
  auto end = steady_clock::now() + seconds(5);
  while (processThreads() != baseline && steady_clock::now() < end) {
    this_thread::sleep_for(milliseconds(2));
  }
  EXPECT_EQ(baseline, processThreads()) << "a resolver thread was kept";
}

TEST(ResolverThreads, AThreadThatCannotStartRefusesOnlyWhenNoThreadWillTakeTheLookup) {
  // pthread_create fails with EAGAIN once the user's thread count is at
  // RLIMIT_NPROC, which a forked child can lower for itself.  Root is
  // exempt from the limit.
  if (geteuid() == 0) {
    GTEST_SKIP() << "RLIMIT_NPROC does not bind root";
  }
  pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    // 2: no thread could start, and the start said so with the record idle.
    // 3: a thread was running, so the start was accepted and answered.
    // 10+: setup failed; 99: the limit did not stop a thread here.
    GCU_Loop * loop = nullptr;
    if (gcu_loop_create(&loop, nullptr) != GCU_LOOP_OK) _exit(10);
    Script script;
    script.closed = true;
    GCU_Resolver_Config config;
    gcu_resolver_config_default(&config);
    config.max_running = 2;
    config.query = &Script::query;
    config.query_data = &script;
    GCU_Resolver * resolver = nullptr;
    if (gcu_resolver_create(&resolver, &config) != GCU_RESOLVER_OK) _exit(11);
    // A first lookup with its thread started before the limit, and held.
    Look first;
    if (gcu_resolver_lookup_start(resolver, loop, &first.lookup, "both.test",
          1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM) != GCU_RESOLVER_OK) _exit(12);
    if (!script.waitEntered(1)) _exit(13);
    struct rlimit none = {1, 1};
    if (setrlimit(RLIMIT_NPROC, &none) != 0) _exit(14);
    pthread_t probe;
    if (pthread_create(&probe, nullptr, [](void *) -> void * { return nullptr; },
          nullptr) == 0) {
      pthread_join(probe, nullptr);
      _exit(99);
    }
    // The second lookup's thread cannot start, but the first lookup's thread
    // will take it after its own: accepted.
    Look second;
    if (gcu_resolver_lookup_start(resolver, loop, &second.lookup, "v4.test",
          1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM) != GCU_RESOLVER_OK) _exit(20);
    script.open();
    auto end = steady_clock::now() + seconds(8);
    while ((!first.calls.load() || !second.calls.load())
        && steady_clock::now() < end) {
      gcu_loop_run_once(loop, 10);
    }
    if (!first.calls.load() || !second.calls.load()) _exit(21);
    // Now no thread runs: the queue emptied and the thread ended.  A start
    // that cannot get a thread has nothing to take its lookup.
    end = steady_clock::now() + seconds(5);
    while (gcu_resolver_count_running(resolver) != 0
        && steady_clock::now() < end) {
      gcu_thread_sleep(1);
    }
    gcu_thread_sleep(50);
    Look third;
    GCU_Resolver_Result r = gcu_resolver_lookup_start(resolver, loop,
      &third.lookup, "v4.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM);
    if (r != GCU_RESOLVER_ERR_OS) _exit(30 + (int)r);
    if (gcu_resolver_lookup_is_pending(&third.lookup)) _exit(40);
    if (gcu_resolver_count_queued(resolver) != 0) _exit(41);
    gcu_resolver_destroy(resolver);
    gcu_loop_destroy(loop);
    _exit(3);
  }
  int status = 0;
  ASSERT_EQ(child, waitpid(child, &status, 0));
  ASSERT_TRUE(WIFEXITED(status)) << "the child died: " << status;
  if (WEXITSTATUS(status) == 99) {
    GTEST_SKIP() << "RLIMIT_NPROC did not stop a thread in this environment";
  }
  EXPECT_EQ(3, WEXITSTATUS(status));
}
#endif

//
// One resolver, several loops.
//

TEST(ResolverLoops, OneResolverServesSeveralLoopsEachOnItsOwnThread) {
  if (!GCU_LOOP_SUPPORTED) {
    GTEST_SKIP() << "no event loop on this platform";
  }
  // A library that runs a loop per thread shares one resolver among them:
  // each lookup's answer arrives on the loop it was started on.
  GCU_Resolver * resolver = nullptr;
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, nullptr));
  const int kLoops = 3;
  const int kEach = 6;
  atomic<int> wrongThread{0};
  atomic<int> answered{0};
  atomic<int> failures{0};
  vector<thread> threads;
  for (int t = 0; t < kLoops; ++t) {
    threads.emplace_back([&, t] {
      GCU_Loop * loop = nullptr;
      if (gcu_loop_create(&loop, nullptr) != GCU_LOOP_OK) {
        ++failures;
        return;
      }
      Look looks[kEach];
      for (int i = 0; i < kEach; ++i) {
        looks[i].then = [&](Look & self) {
          if (self.tid != this_thread::get_id()) ++wrongThread;
          ++answered;
        };
        char name[32];
        snprintf(name, sizeof(name), "127.0.0.%d", t * kEach + i + 1);
        if (gcu_resolver_lookup_start(resolver, loop, &looks[i].lookup, name,
              80, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM) != GCU_RESOLVER_OK) {
          ++failures;
        }
      }
      auto end = steady_clock::now() + seconds(10);
      bool done = false;
      while (!done && steady_clock::now() < end) {
        gcu_loop_run_once(loop, 10);
        done = true;
        for (Look & l : looks) done = done && l.calls.load() > 0;
      }
      for (Look & l : looks) {
        if (gcu_resolver_lookup_is_pending(&l.lookup)) {
          gcu_resolver_lookup_cancel(&l.lookup);
          ++failures;
        }
        else if (l.status != GCU_RESOLVER_OK) {
          ++failures;
        }
      }
      gcu_loop_destroy(loop);
    });
  }
  for (thread & t : threads) t.join();
  gcu_resolver_destroy(resolver);
  EXPECT_EQ(0, failures.load());
  EXPECT_EQ(0, wrongThread.load());
  EXPECT_EQ(kLoops * kEach, answered.load());
}

TEST(ResolverLoops, ALookupIsCanceledOnlyFromItsOwnLoopsThread) {
  if (!GCU_LOOP_SUPPORTED) {
    GTEST_SKIP() << "no event loop on this platform";
  }
  GCU_Resolver * resolver = nullptr;
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, nullptr));
  GCU_Loop * mine = nullptr;
  ASSERT_EQ(GCU_LOOP_OK, gcu_loop_create(&mine, nullptr));
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_start(resolver, mine,
    &l.lookup, "127.0.0.1", 80, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));
  GCU_Resolver_Result fromOther = GCU_RESOLVER_OK;
  thread([&] {
    GCU_Loop * other = nullptr;
    gcu_loop_create(&other, nullptr);
    fromOther = gcu_resolver_lookup_cancel(&l.lookup);
    gcu_loop_destroy(other);
  }).join();
  EXPECT_EQ(GCU_RESOLVER_ERR_THREAD, fromOther);
  auto end = steady_clock::now() + seconds(8);
  while (!l.calls.load() && steady_clock::now() < end) {
    gcu_loop_run_once(mine, 10);
  }
  EXPECT_EQ(1, l.calls.load());
  gcu_resolver_destroy(resolver);
  gcu_loop_destroy(mine);
}

//
// Cancel and destroy never wait.
//

TEST_F(ResolverTest, CancelReturnsWhileTheLookupIsStillInTheSystemCall) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  script.closed = true;
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&l.lookup));
  // The call is still blocked: cancel did not wait for it.
  EXPECT_EQ(0, script.returnedNow()) << "cancel waited for the system's call";
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
  EXPECT_EQ(1u, gcu_resolver_count_running(resolver));

  // Its late answer is dropped.
  script.open();
  ASSERT_TRUE(drained());
  settle(100);
  EXPECT_EQ(0, l.calls.load());
}

TEST_F(ResolverTest, ACanceledLookupKeepsItsPlaceUntilItsCallReturns) {
  // One place, one waiting.  The cap is on threads in the system's call, and
  // a canceled lookup's thread is still in it.
  ASSERT_NO_FATAL_FAILURE(scripted(1, 1));
  script.closed = true;
  Look a, b, c;
  ASSERT_EQ(GCU_RESOLVER_OK, start(a, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_EQ(GCU_RESOLVER_OK, start(b, "v4.test"));
  EXPECT_EQ(1u, gcu_resolver_count_running(resolver));
  EXPECT_EQ(1u, gcu_resolver_count_queued(resolver));
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, start(c, "v4.test"));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&c.lookup));

  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&a.lookup));
  EXPECT_EQ(1u, gcu_resolver_count_running(resolver))
    << "a canceled lookup gave up its place while its thread was still busy";
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, start(c, "v4.test"));

  // When the canceled call returns, the waiting lookup takes the place.
  script.open();
  ASSERT_TRUE(pump([&] { return b.calls.load() > 0; }));
  EXPECT_EQ(GCU_RESOLVER_OK, b.status);
  EXPECT_EQ(0, a.calls.load());
  ASSERT_EQ(GCU_RESOLVER_OK, start(c, "v4.test"));
  ASSERT_TRUE(pump([&] { return c.calls.load() > 0; }));
}

TEST_F(ResolverTest, ABurstOfStartsIsHeldToThePlacesPlusTheQueue) {
  // Started back to back, with nothing waited for in between, so the
  // threads may or may not have taken any yet.  Either way exactly
  // max_running + max_queued are accepted: a lookup waiting for a thread
  // that has not started yet still holds a place.
  ASSERT_NO_FATAL_FAILURE(scripted(2, 3));
  script.closed = true;
  Look looks[20];
  int accepted = 0;
  int refused = 0;
  for (Look & l : looks) {
    GCU_Resolver_Result r = start(l, "both.test");
    if (r == GCU_RESOLVER_OK) {
      ++accepted;
    }
    else {
      EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, r);
      EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
      ++refused;
    }
  }
  EXPECT_EQ(5, accepted);
  EXPECT_EQ(15, refused);
  script.open();
  ASSERT_TRUE(pump([&] {
    int answered = 0;
    for (Look & l : looks) answered += l.calls.load();
    return answered == accepted;
  }));
}

#ifndef _WIN32
TEST(ResolverThreads, AQueueIsBoundedWhileAPlaceIsFreeButNoThreadCanStart) {
  // The burst test above depends on timing: if the held threads take their
  // lookups before the burst arrives, every place is running and even a
  // limit that only counts running lookups refuses at the right moment.
  // Here one place stays free for the whole burst, deterministically:
  // one thread is held in its call with a cap of two, and no second thread
  // can start (RLIMIT_NPROC in a forked child).  The free place plus the
  // queue of three admit exactly four.  Root is exempt from the limit.
  if (geteuid() == 0) {
    GTEST_SKIP() << "RLIMIT_NPROC does not bind root";
  }
  pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    // 3: right.  20 + n: n of the burst accepted.  10+: setup failed.
    // 99: the limit did not stop a thread here.
    GCU_Loop * loop = nullptr;
    if (gcu_loop_create(&loop, nullptr) != GCU_LOOP_OK) _exit(10);
    Script script;
    script.closed = true;
    GCU_Resolver_Config config;
    gcu_resolver_config_default(&config);
    config.max_running = 2;
    config.max_queued = 3;
    config.query = &Script::query;
    config.query_data = &script;
    GCU_Resolver * resolver = nullptr;
    if (gcu_resolver_create(&resolver, &config) != GCU_RESOLVER_OK) _exit(11);
    Look first;
    if (gcu_resolver_lookup_start(resolver, loop, &first.lookup, "both.test",
          1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM) != GCU_RESOLVER_OK) _exit(12);
    if (!script.waitEntered(1)) _exit(13);
    struct rlimit none = {1, 1};
    if (setrlimit(RLIMIT_NPROC, &none) != 0) _exit(14);
    pthread_t probe;
    if (pthread_create(&probe, nullptr, [](void *) -> void * { return nullptr; },
          nullptr) == 0) {
      pthread_join(probe, nullptr);
      _exit(99);
    }
    Look burst[20];
    int accepted = 0;
    for (Look & l : burst) {
      if (gcu_resolver_lookup_start(resolver, loop, &l.lookup, "v4.test", 1,
            GCU_SOCKET_IPV4, GCU_SOCKET_STREAM) == GCU_RESOLVER_OK) {
        ++accepted;
      }
    }
    if (accepted != 4) _exit(20 + accepted);
    script.open();
    auto end = steady_clock::now() + seconds(8);
    int answered = 0;
    while (answered != 5 && steady_clock::now() < end) {
      gcu_loop_run_once(loop, 10);
      answered = first.calls.load();
      for (Look & l : burst) answered += l.calls.load();
    }
    if (answered != 5) _exit(50);
    gcu_resolver_destroy(resolver);
    gcu_loop_destroy(loop);
    _exit(3);
  }
  int status = 0;
  ASSERT_EQ(child, waitpid(child, &status, 0));
  ASSERT_TRUE(WIFEXITED(status)) << "the child died: " << status;
  if (WEXITSTATUS(status) == 99) {
    GTEST_SKIP() << "RLIMIT_NPROC did not stop a thread in this environment";
  }
  EXPECT_EQ(3, WEXITSTATUS(status))
    << "20 + n means n of the burst were accepted, where 4 are due";
}
#endif

TEST_F(ResolverTest, NoQueueMeansOneLookupPerPlaceEvenInABurst) {
  ASSERT_NO_FATAL_FAILURE(scripted(1, 0));
  script.closed = true;
  Look a, b, c;
  ASSERT_EQ(GCU_RESOLVER_OK, start(a, "both.test"));
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, start(b, "both.test"));
  EXPECT_EQ(GCU_RESOLVER_ERR_LIMIT, start(c, "both.test"));
  script.open();
  ASSERT_TRUE(pump([&] { return a.calls.load() > 0; }));
}

TEST_F(ResolverTest, AQueuedLookupCanceledLeavesTheQueueAtOnce) {
  ASSERT_NO_FATAL_FAILURE(scripted(1, 4));
  script.closed = true;
  Look a, b;
  ASSERT_EQ(GCU_RESOLVER_OK, start(a, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_EQ(GCU_RESOLVER_OK, start(b, "both.test"));
  ASSERT_EQ(1u, gcu_resolver_count_queued(resolver));
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&b.lookup));
  EXPECT_EQ(0u, gcu_resolver_count_queued(resolver));
  script.open();
  ASSERT_TRUE(pump([&] { return a.calls.load() > 0; }));
  settle(50);
  EXPECT_EQ(0, b.calls.load());
  lock_guard<mutex> held(script.lock);
  EXPECT_EQ(1, script.entered) << "a canceled queued lookup was still asked";
}


/** A post that the loop refuses, as when its wake fails. */
GCU_Loop_Result refusePost(GCU_Loop *, GCU_Loop_Op *) {
  return GCU_LOOP_ERR_OS;
}

TEST_F(ResolverTest, ARefusedPostLeavesTheLookupPendingUntilItIsCanceled) {
  Counting counts;
  GCU_Allocator alloc = {&counts, countMalloc, countCalloc, countRealloc,
    countFree};
  AtExit release{[&] { releaseInto(counts); }};
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 64, &alloc, refusePost));
  long before = counts.live.load();
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  // Once nothing is running, the post has been tried (the count drops and
  // the post happen under one lock).
  ASSERT_TRUE(drained());
  settle(30);
  EXPECT_EQ(0, l.calls.load());
  // The lookup's memory is still there, because the record still names it;
  // freeing it here is what left the record dangling.
  ASSERT_EQ(before + 1, counts.live.load())
    << "a refused answer's memory was freed while its record named it";
  EXPECT_TRUE(gcu_resolver_lookup_is_pending(&l.lookup));
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&l.lookup));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
  EXPECT_EQ(before, counts.live.load());
  EXPECT_EQ(GCU_RESOLVER_ERR_STATE, gcu_resolver_lookup_cancel(&l.lookup));
  settle(20);
  EXPECT_EQ(0, l.calls.load());
}

TEST_F(ResolverTest, ARefusedPostIsFreedByDestroyingTheResolver) {
  Counting counts;
  GCU_Allocator alloc = {&counts, countMalloc, countCalloc, countRealloc,
    countFree};
  AtExit release{[&] { releaseInto(counts); }};
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 64, &alloc, refusePost));
  Look a, b;
  ASSERT_EQ(GCU_RESOLVER_OK, start(a, "both.test"));
  ASSERT_EQ(GCU_RESOLVER_OK, start(b, "v4.test"));
  ASSERT_TRUE(script.waitEntered(2));
  ASSERT_TRUE(drained());
  EXPECT_TRUE(gcu_resolver_lookup_is_pending(&a.lookup));
  EXPECT_TRUE(gcu_resolver_lookup_is_pending(&b.lookup));
  gcu_resolver_destroy(resolver);
  resolver = nullptr;
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&a.lookup));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&b.lookup));
  // Threads end on their own; the last reference frees the rest.
  auto end = steady_clock::now() + seconds(8);
  while (counts.live.load() != 0 && steady_clock::now() < end) {
    this_thread::sleep_for(milliseconds(2));
  }
  EXPECT_EQ(0, counts.live.load());
}

TEST_F(ResolverTest, ALoopDestroyedWithAnAnswerPostedDropsAndFreesIt) {
  // Not supported use (a loop is to outlive its lookups), but the one case
  // the library can make safe: the answer is in the loop's queue, the
  // destroy cancels the post, and the delivery frees it without a callback.
  Counting counts;
  GCU_Allocator alloc = {&counts, countMalloc, countCalloc, countRealloc,
    countFree};
  AtExit release{[&] { releaseInto(counts); }};
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 64, &alloc));
  long before = counts.live.load();
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_TRUE(drained());
  EXPECT_EQ(before + 1, counts.live.load());
  ASSERT_EQ(GCU_LOOP_OK, gcu_loop_destroy(loop));
  loop = nullptr;
  EXPECT_EQ(0, l.calls.load());
  EXPECT_EQ(before, counts.live.load());
}

TEST_F(ResolverTest, DestroyNeverWaitsDropsEveryAnswerAndTheThreadsFreeTheRest) {
  Counting counts;
  GCU_Allocator alloc = {&counts, countMalloc, countCalloc, countRealloc,
    countFree};
  ASSERT_NO_FATAL_FAILURE(scripted(1, 4, 64, &alloc));
  script.closed = true;
  Look running, queued;
  ASSERT_EQ(GCU_RESOLVER_OK, start(running, "both.test"));
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_EQ(GCU_RESOLVER_OK, start(queued, "v4.test"));
  EXPECT_GT(counts.live.load(), 0);

  gcu_resolver_destroy(resolver);
  resolver = nullptr;
  EXPECT_EQ(0, script.returnedNow()) << "destroy waited for the system's call";
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&running.lookup));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&queued.lookup));

  // The thread finishes on its own and frees the last of it.
  script.open();
  auto end = steady_clock::now() + seconds(8);
  while (counts.live.load() != 0 && steady_clock::now() < end) {
    EXPECT_EQ(GCU_LOOP_OK, gcu_loop_run_once(loop, 5));
  }
  EXPECT_EQ(0, counts.live.load()) << "memory left after the threads ended";
  settle(50);
  EXPECT_EQ(0, running.calls.load());
  EXPECT_EQ(0, queued.calls.load());
  lock_guard<mutex> held(script.lock);
  EXPECT_EQ(1, script.entered) << "a lookup queued at destroy was still asked";
}

TEST_F(ResolverTest, AnAnswerAlreadyPostedIsDroppedByACancel) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  // Without running the loop: the answer is posted and waits there.
  ASSERT_TRUE(script.waitEntered(1));
  ASSERT_TRUE(drained());
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&l.lookup));
  settle(50);
  EXPECT_EQ(0, l.calls.load());
}

TEST_F(ResolverTest, MaxRunningBoundsTheCallsInFlight) {
  ASSERT_NO_FATAL_FAILURE(scripted(3, 16));
  script.closed = true;
  Look looks[7];
  for (Look & l : looks) {
    ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  }
  ASSERT_TRUE(script.waitEntered(3));
  this_thread::sleep_for(milliseconds(100));
  EXPECT_EQ(3u, gcu_resolver_count_running(resolver));
  EXPECT_EQ(4u, gcu_resolver_count_queued(resolver));
  script.open();
  ASSERT_TRUE(pump([&] {
    for (Look & l : looks) if (!l.calls.load()) return false;
    return true;
  }));
  lock_guard<mutex> held(script.lock);
  EXPECT_EQ(3, script.most_active);
  EXPECT_EQ(7, script.entered);
}

//
// Records and arguments.
//

TEST_F(ResolverTest, StartRefusesBadArgumentsAndLeavesTheRecordIdle) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_start(
    nullptr, loop, &l.lookup, "a.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_start(
    resolver, nullptr, &l.lookup, "a.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_start(
    resolver, loop, nullptr, "a.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(l, nullptr));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(l, ""));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(l, "a b.test"));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(l, "caf\xc3\xa9.test"))
    << "a name not in its A-label form";
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(l, "a\x7f.test"));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID,
    start(l, "a.test", (GCU_Socket_Family)0));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID,
    start(l, "a.test", (GCU_Socket_Family)9));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID,
    start(l, "a.test", GCU_SOCKET_IPV4, 1, (GCU_Socket_Type)0));

  // A record never initialised, and one without a callback.
  GCU_Resolver_Lookup raw;
  memset(&raw, 0, sizeof(raw));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_start(
    resolver, loop, &raw, "a.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));
  gcu_resolver_lookup_init(&raw, nullptr, nullptr);
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_start(
    resolver, loop, &raw, "a.test", 1, GCU_SOCKET_IPV4, GCU_SOCKET_STREAM));

  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
  settle(30);
  EXPECT_EQ(0, l.calls.load());
  lock_guard<mutex> held(script.lock);
  EXPECT_EQ(0, script.entered);
}

TEST_F(ResolverTest, ANameMayBe253CharactersOr254WithATrailingDot) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  string longest(GCU_RESOLVER_NAME_MAX, 'a');
  Look exact, dotted;
  EXPECT_EQ(GCU_RESOLVER_OK, start(exact, longest.c_str()));
  string withDot = longest + ".";
  EXPECT_EQ(GCU_RESOLVER_OK, start(dotted, withDot.c_str()));
  Look over, overDotted;
  string tooLong = longest + "a";
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(over, tooLong.c_str()));
  string tooLongDotted = tooLong + ".";
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, start(overDotted, tooLongDotted.c_str()));
  ASSERT_TRUE(pump([&] { return exact.calls.load() && dotted.calls.load(); }));
  EXPECT_EQ(longest, exact.name);
  EXPECT_EQ(withDot, dotted.name);
}

TEST_F(ResolverTest, APendingRecordCannotStartAgainAndAnIdleOneCannotBeCanceled) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  script.closed = true;
  Look l;
  EXPECT_EQ(GCU_RESOLVER_ERR_STATE, gcu_resolver_lookup_cancel(&l.lookup));
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  EXPECT_EQ(GCU_RESOLVER_ERR_STATE, start(l, "both.test"));
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_lookup_cancel(&l.lookup));
  EXPECT_EQ(GCU_RESOLVER_ERR_STATE, gcu_resolver_lookup_cancel(&l.lookup));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_cancel(nullptr));
  GCU_Resolver_Lookup raw;
  memset(&raw, 0, sizeof(raw));
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_lookup_cancel(&raw));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(nullptr));
  // A canceled record may be started again at once.
  script.open();
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "v4.test"));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  EXPECT_EQ(1, l.calls.load());
  EXPECT_EQ("v4.test", l.name);
}

TEST_F(ResolverTest, OnlyTheLoopsThreadMayStartOrCancel) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  script.closed = true;
  Look l;
  GCU_Resolver_Result fromThere = GCU_RESOLVER_OK;
  thread([&] { fromThere = start(l, "both.test"); }).join();
  EXPECT_EQ(GCU_RESOLVER_ERR_THREAD, fromThere);
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));

  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  thread([&] { fromThere = gcu_resolver_lookup_cancel(&l.lookup); }).join();
  EXPECT_EQ(GCU_RESOLVER_ERR_THREAD, fromThere);
  EXPECT_TRUE(gcu_resolver_lookup_is_pending(&l.lookup));
  script.open();
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
}

TEST_F(ResolverTest, TheCallbackMayStartItsRecordAgainAndDestroyTheResolver) {
  ASSERT_NO_FATAL_FAILURE(scripted());
  Look l;
  int rounds = 0;
  l.then = [&](Look & self) {
    if (++rounds == 1) {
      EXPECT_EQ(GCU_RESOLVER_OK, start(self, "v4.test"));
    }
    else {
      gcu_resolver_destroy(resolver);
      resolver = nullptr;
    }
  };
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "both.test"));
  ASSERT_TRUE(pump([&] { return l.calls.load() == 2; }));
  EXPECT_EQ(nullptr, resolver);
  EXPECT_EQ("v4.test", l.name);
}

TEST_F(ResolverTest, OutOfMemoryAtStartIsAnErrorAndTheRecordStaysIdle) {
  Counting counts;
  GCU_Allocator alloc = {&counts, countMalloc, countCalloc, countRealloc,
    countFree};
  ASSERT_NO_FATAL_FAILURE(scripted(8, 256, 64, &alloc));
  long before = counts.live.load();
  counts.failNext = 1;
  Look l;
  EXPECT_EQ(GCU_RESOLVER_ERR_OOM, start(l, "both.test"));
  EXPECT_FALSE(gcu_resolver_lookup_is_pending(&l.lookup));
  EXPECT_EQ(before, counts.live.load());
  gcu_resolver_destroy(resolver);
  resolver = nullptr;
  EXPECT_EQ(0, counts.live.load());
}

TEST_F(ResolverTest, CreateRefusesZeroLimitsAndNullAndTheDefaultsAreTheDocumentedOnes) {
  GCU_Resolver_Config config;
  gcu_resolver_config_default(&config);
  EXPECT_EQ(nullptr, config.allocator);
  EXPECT_EQ(8u, config.max_running);
  EXPECT_EQ(256u, config.max_queued);
  EXPECT_EQ(64u, config.max_addresses);
  EXPECT_EQ(nullptr, config.query);
  gcu_resolver_config_default(nullptr);

  GCU_Resolver * made = reinterpret_cast<GCU_Resolver *>(0x1);
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_create(nullptr, &config));
  config.max_running = 0;
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_create(&made, &config));
  config.max_running = 1;
  config.max_addresses = 0;
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_create(&made, &config));
  config.max_addresses = SIZE_MAX;
  EXPECT_EQ(GCU_RESOLVER_ERR_INVALID, gcu_resolver_create(&made, &config));
  EXPECT_EQ(reinterpret_cast<GCU_Resolver *>(0x1), made);
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&made, nullptr));
  EXPECT_EQ(0u, gcu_resolver_count_running(made));
  EXPECT_EQ(0u, gcu_resolver_count_queued(made));
  gcu_resolver_destroy(made);
  gcu_resolver_destroy(nullptr);
  EXPECT_EQ(0u, gcu_resolver_count_running(nullptr));
}

TEST_F(ResolverTest, EveryResultHasADistinctName) {
  set<string> names;
  for (int r = 0; r < GCU_RESOLVER_RESULT_COUNT; ++r) {
    const char * name = gcu_resolver_result_string((GCU_Resolver_Result)r);
    ASSERT_NE(nullptr, name);
    names.insert(name);
  }
  EXPECT_EQ(static_cast<size_t>(GCU_RESOLVER_RESULT_COUNT), names.size());
  EXPECT_STREQ("unknown resolver result",
    gcu_resolver_result_string(GCU_RESOLVER_RESULT_COUNT));
}

//
// The system's resolver: its error codes, numbers, and the hosts file.  No
// name server is needed for any of these.
//

TEST(ResolverMapping, EachSystemCodeMapsToItsResult) {
  EXPECT_EQ(GCU_RESOLVER_OK, gcu_resolver_result_from_system(0));
#ifdef _WIN32
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, gcu_resolver_result_from_system(WSAHOST_NOT_FOUND));
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, gcu_resolver_result_from_system(WSANO_DATA));
  EXPECT_EQ(GCU_RESOLVER_TRY_AGAIN, gcu_resolver_result_from_system(WSATRY_AGAIN));
  EXPECT_EQ(GCU_RESOLVER_ERR_OOM, gcu_resolver_result_from_system(WSA_NOT_ENOUGH_MEMORY));
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, gcu_resolver_result_from_system(WSANO_RECOVERY));
#else
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, gcu_resolver_result_from_system(EAI_NONAME));
#ifdef EAI_NODATA
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, gcu_resolver_result_from_system(EAI_NODATA));
#endif
#ifdef EAI_ADDRFAMILY
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, gcu_resolver_result_from_system(EAI_ADDRFAMILY));
#endif
  EXPECT_EQ(GCU_RESOLVER_TRY_AGAIN, gcu_resolver_result_from_system(EAI_AGAIN));
  EXPECT_EQ(GCU_RESOLVER_ERR_OOM, gcu_resolver_result_from_system(EAI_MEMORY));
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, gcu_resolver_result_from_system(EAI_SYSTEM));
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, gcu_resolver_result_from_system(EAI_FAIL));
  EXPECT_EQ(GCU_RESOLVER_ERR_OS, gcu_resolver_result_from_system(EAI_FAMILY));
#endif
}

TEST_F(ResolverTest, LocalhostComesFromTheHostsFileOnceOverIPv4) {
  // glibc lists 127.0.0.1 twice for "localhost" when the hosts file names it
  // on two lines; the answer has it once.
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, nullptr));
  Look l;
  ASSERT_EQ(GCU_RESOLVER_OK, start(l, "localhost", GCU_SOCKET_IPV4, 8080));
  ASSERT_TRUE(pump([&] { return l.calls.load() > 0; }));
  ASSERT_EQ(GCU_RESOLVER_OK, l.status) << l.error;
  ASSERT_EQ(1u, l.addresses.size());
  EXPECT_EQ("127.0.0.1:8080", text(l.addresses[0]));
}

TEST_F(ResolverTest, TheSystemResolverAnswersNumericAddressesForTheirFamily) {
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, nullptr));
  Look v4, v6, v4AsV6, v6AsV4, udp;
  ASSERT_EQ(GCU_RESOLVER_OK, start(v4, "127.0.0.1", GCU_SOCKET_IPV4, 80));
  ASSERT_EQ(GCU_RESOLVER_OK, start(v6, "::1", GCU_SOCKET_IPV6, 81));
  ASSERT_EQ(GCU_RESOLVER_OK, start(v4AsV6, "127.0.0.1", GCU_SOCKET_IPV6, 82));
  ASSERT_EQ(GCU_RESOLVER_OK, start(v6AsV4, "::1", GCU_SOCKET_IPV4, 83));
  ASSERT_EQ(GCU_RESOLVER_OK, start(udp, "192.0.2.9", GCU_SOCKET_IPV4, 53,
    GCU_SOCKET_DATAGRAM));
  ASSERT_TRUE(pump([&] {
    return v4.calls.load() && v6.calls.load() && v4AsV6.calls.load()
      && v6AsV4.calls.load() && udp.calls.load();
  }));
  ASSERT_EQ(GCU_RESOLVER_OK, v4.status);
  ASSERT_EQ(1u, v4.addresses.size());
  EXPECT_EQ("127.0.0.1:80", text(v4.addresses[0]));
  ASSERT_EQ(GCU_RESOLVER_OK, v6.status);
  ASSERT_EQ(1u, v6.addresses.size());
  EXPECT_EQ("[::1]:81", text(v6.addresses[0]));
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, v4AsV6.status) << v4AsV6.error;
  EXPECT_EQ(GCU_RESOLVER_NOT_FOUND, v6AsV4.status) << v6AsV4.error;
  ASSERT_EQ(GCU_RESOLVER_OK, udp.status);
  ASSERT_EQ(1u, udp.addresses.size());
  EXPECT_EQ("192.0.2.9:53", text(udp.addresses[0]));
}

#ifdef __GLIBC__
TEST_F(ResolverTest, NumericNamesFollowTheSystemResolversRules) {
  // Documented, not chosen: the module passes literals to the system and
  // does not narrow its rules.  These are glibc's.
  ASSERT_EQ(GCU_RESOLVER_OK, gcu_resolver_create(&resolver, nullptr));
  Look shortForm, mapped;
  ASSERT_EQ(GCU_RESOLVER_OK, start(shortForm, "127.1", GCU_SOCKET_IPV4, 80));
  ASSERT_EQ(GCU_RESOLVER_OK,
    start(mapped, "::ffff:192.0.2.4", GCU_SOCKET_IPV4, 80));
  ASSERT_TRUE(pump([&] {
    return shortForm.calls.load() && mapped.calls.load();
  }));
  ASSERT_EQ(GCU_RESOLVER_OK, shortForm.status);
  ASSERT_EQ(1u, shortForm.addresses.size());
  EXPECT_EQ("127.0.0.1:80", text(shortForm.addresses[0]));
  ASSERT_EQ(GCU_RESOLVER_OK, mapped.status);
  ASSERT_EQ(1u, mapped.addresses.size());
  EXPECT_EQ("192.0.2.4:80", text(mapped.addresses[0]));
}
#endif

} // namespace

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
