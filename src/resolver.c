/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2023-2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io CUtil.
 *
 * Ghoti.io CUtil is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io CUtil is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// getaddrinfo(), EAI_NODATA and EAI_ADDRFAMILY are not in strict ISO C.
#ifndef _WIN32
#define _GNU_SOURCE
#endif

/**
 * @file
 *
 * The system resolver on threads of the resolver's own.  See resolver.h for
 * the contract and `documentation/resolver.md` for the reasoning.
 *
 * ## The life of a lookup
 *
 * A lookup's memory (the "job") is the resolver's, not the caller's, so that
 * a thread still in the system's call after a cancel writes only into memory
 * nobody else will touch.  The job is `QUEUED` when started, `RUNNING` once a
 * thread has taken it, and `POSTED` once its answer is on its way to the
 * loop; the record points at the job until the callback is entered or the
 * lookup is canceled, and the job points back at the record until then.
 * Cancel only marks the job and forgets it: a queued job is freed on the
 * spot, a running one by its thread when the call returns, a posted one by
 * the loop when the post is delivered.  A job whose post the loop refused is
 * `DROPPED`: nothing but its record holds it, so it stays pending until the
 * record's owner cancels it (or destroys the resolver), which frees it.
 *
 * Every field below `mutex` is under it, as is every job's `state`,
 * `canceled`, `lookup` and list links.  The order is the resolver's mutex,
 * then the loop's (a post is made holding the first): nothing takes them the
 * other way round, because the loop runs a posted callback holding nothing.
 *
 * The resolver lives while anything can still reach it: the caller's handle,
 * every job and every thread each hold a reference.  Destroy drops the
 * handle's, so the memory goes when the last thread leaves, and nobody waits
 * for that.
 *
 * ## Planted defects
 *
 * The `GCU_RESOLVER_PLANT_*` macros each compile one deliberate defect, for
 * `make check-network-defects`.  No ordinary build defines one.
 *
 *   - `GCU_RESOLVER_PLANT_WRONG_THREAD`: the answer is delivered from the
 *     lookup's thread instead of being posted to the loop.
 *   - `GCU_RESOLVER_PLANT_CANCEL_WAITS`: canceling a lookup that is in the
 *     system's resolver waits for the call to return.
 *   - `GCU_RESOLVER_PLANT_FREE_REFUSED`: a job whose post the loop refused
 *     is freed while its record still points at it.
 *   - `GCU_RESOLVER_PLANT_LOOSE_QUEUE`: the queue limit is enforced only
 *     while every place is taken, so a burst is accepted whole.
 *   - `GCU_RESOLVER_PLANT_WAIT_BOTH_FAMILIES`: an answer is held until the
 *     other family's lookup for the same name has been answered too.
 */

#include <stdlib.h>
#include <string.h>

#include <ghoti.io/cutil/macros.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include <ghoti.io/cutil/mutex.h>
#include <ghoti.io/cutil/resolver.h>

#include "loop_internal.h"
#include "socket_internal.h"

#ifndef _WIN32
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#endif

#if defined(GCU_RESOLVER_PLANT_CANCEL_WAITS) \
  || defined(GCU_RESOLVER_PLANT_WAIT_BOTH_FAMILIES)
#include <ghoti.io/cutil/thread.h>
#endif

static const char * const gcu_resolver_result_names[GCU_RESOLVER_RESULT_COUNT] = {
  [GCU_RESOLVER_OK] = "ok",
  [GCU_RESOLVER_ERR_INVALID] = "invalid argument",
  [GCU_RESOLVER_ERR_OOM] = "out of memory",
  [GCU_RESOLVER_ERR_UNSUPPORTED] = "no event loop on this platform",
  [GCU_RESOLVER_ERR_THREAD] = "not the thread that owns the loop",
  [GCU_RESOLVER_ERR_STATE] = "not valid now",
  [GCU_RESOLVER_ERR_LIMIT] = "a resolver limit was reached",
  [GCU_RESOLVER_ERR_OS] = "the operating system refused",
  [GCU_RESOLVER_NOT_FOUND] = "no address of that family",
  [GCU_RESOLVER_TRY_AGAIN] = "no answer now; try again later",
};

const char * gcu_resolver_result_string(GCU_Resolver_Result result) {
  if ((unsigned)result >= (unsigned)GCU_RESOLVER_RESULT_COUNT) {
    return "unknown resolver result";
  }
  return gcu_resolver_result_names[result];
}

typedef enum {
  GCU_RESOLVER_JOB_QUEUED = 1,
  GCU_RESOLVER_JOB_RUNNING,
  GCU_RESOLVER_JOB_POSTED,
  GCU_RESOLVER_JOB_DROPPED,   ///< The loop refused the post: no thread and
                              ///<   no loop holds it, the record still does.
} GCU_Resolver_Job_State;

typedef struct GCU_Resolver_Job GCU_Resolver_Job;

struct GCU_Resolver {
  const GCU_Allocator * allocator;
  size_t max_running;
  size_t max_queued;
  size_t max_addresses;
  GCU_Resolver_Query query;
  void * query_data;
  GCU_Resolver_Post post;

  GCU_MUTEX_T mutex;
  size_t references;          ///< The handle, each job, each thread.
  size_t threads;             ///< Threads started and not yet ended.
  size_t running;             ///< Jobs RUNNING: in the system's call.
  size_t queued;              ///< Jobs QUEUED.
  GCU_Resolver_Job * queue_head;
  GCU_Resolver_Job * queue_tail;
  GCU_Resolver_Job * active;  ///< Every RUNNING, POSTED or DROPPED job.
};

struct GCU_Resolver_Job {
  GCU_Resolver * resolver;
  GCU_Loop * loop;
  GCU_Resolver_Lookup * lookup; ///< NULL once canceled.
  GCU_Loop_Op post;
  GCU_Resolver_Job * next;      ///< The queue, or the active list.
  GCU_Resolver_Job * prev;      ///< The active list.
  GCU_Resolver_Job_State state;
  bool canceled;

  uint16_t port;
  GCU_Socket_Family family;
  GCU_Socket_Type type;
  GCU_Resolver_Result status;
  int error;
  int os_error;
  size_t count;
  char name[GCU_RESOLVER_NAME_MAX + 2];
  GCU_Socket_Address addresses[];
};

void gcu_resolver_config_default(GCU_Resolver_Config * config) {
  if (!config) {
    return;
  }
  memset(config, 0, sizeof(*config));
  config->allocator = NULL;
  config->max_running = 8;
  config->max_queued = 256;
  config->max_addresses = 64;
  config->query = NULL;
  config->query_data = NULL;
  config->post = NULL;
}

GCU_Resolver_Result gcu_resolver_create(
  GCU_Resolver ** out_resolver, const GCU_Resolver_Config * config) {
  if (!out_resolver) {
    return GCU_RESOLVER_ERR_INVALID;
  }
  GCU_Resolver_Config defaults;
  if (!config) {
    gcu_resolver_config_default(&defaults);
    config = &defaults;
  }
  if (config->max_running == 0 || config->max_addresses == 0
      || config->max_addresses
         > (SIZE_MAX - sizeof(GCU_Resolver_Job)) / sizeof(GCU_Socket_Address)) {
    return GCU_RESOLVER_ERR_INVALID;
  }
  if (!GCU_LOOP_SUPPORTED) {
    return GCU_RESOLVER_ERR_UNSUPPORTED;
  }
  const GCU_Allocator * allocator =
    config->allocator ? config->allocator : gcu_allocator_default();
  GCU_Resolver * resolver = gcu_allocator_calloc(allocator, 1, sizeof(*resolver));
  if (!resolver) {
    return GCU_RESOLVER_ERR_OOM;
  }
  resolver->allocator = allocator;
  resolver->max_running = config->max_running;
  resolver->max_queued = config->max_queued;
  resolver->max_addresses = config->max_addresses;
  resolver->query = config->query;
  resolver->query_data = config->query_data;
  resolver->post = config->post ? config->post : gcu_loop_post;
  // pthread_mutex_init() can fail (EAGAIN, ENOMEM); a resolver without its
  // lock would be no resolver.  No test reaches this:  nothing in the
  // library can make a default mutex fail to initialize.
  if (GCU_MUTEX_CREATE(resolver->mutex) != 0) {
    gcu_allocator_free(allocator, resolver);
    return GCU_RESOLVER_ERR_OS;
  }
  resolver->references = 1;
  *out_resolver = resolver;
  return GCU_RESOLVER_OK;
}

/**
 * Drop one reference.  The last one frees the resolver; only the handle's
 * absence (destroy) lets the count reach zero.
 */
static void gcu_resolver_release(GCU_Resolver * resolver) {
  GCU_MUTEX_LOCK(resolver->mutex);
  bool last = --resolver->references == 0;
  GCU_MUTEX_UNLOCK(resolver->mutex);
  if (last) {
    GCU_MUTEX_DESTROY(resolver->mutex);
    gcu_allocator_free(resolver->allocator, resolver);
  }
}

/** Free a job no list holds any more, and drop its reference. */
static void gcu_resolver_job_free(GCU_Resolver_Job * job) {
  GCU_Resolver * resolver = job->resolver;
  gcu_allocator_free(resolver->allocator, job);
  gcu_resolver_release(resolver);
}

static void gcu_resolver_active_link(
  GCU_Resolver * resolver, GCU_Resolver_Job * job) {
  job->prev = NULL;
  job->next = resolver->active;
  if (resolver->active) {
    resolver->active->prev = job;
  }
  resolver->active = job;
}

static void gcu_resolver_active_unlink(
  GCU_Resolver * resolver, GCU_Resolver_Job * job) {
  if (job->prev) {
    job->prev->next = job->next;
  }
  else {
    resolver->active = job->next;
  }
  if (job->next) {
    job->next->prev = job->prev;
  }
  job->next = job->prev = NULL;
}

/** Take @p job off the queue.  The resolver's mutex is held. */
static void gcu_resolver_queue_unlink(
  GCU_Resolver * resolver, GCU_Resolver_Job * job) {
  GCU_Resolver_Job * before = NULL;
  GCU_Resolver_Job * at = resolver->queue_head;
  while (at && at != job) {
    before = at;
    at = at->next;
  }
  if (!at) {
    return;
  }
  if (before) {
    before->next = job->next;
  }
  else {
    resolver->queue_head = job->next;
  }
  if (resolver->queue_tail == job) {
    resolver->queue_tail = before;
  }
  job->next = NULL;
  --resolver->queued;
}

//
// The system's resolver.
//

/** Whether two addresses are the same address (the port aside). */
static bool gcu_resolver_same_address(
  const GCU_Socket_Address * a, const GCU_Socket_Address * b) {
  if (a->family != b->family || a->scope_id != b->scope_id) {
    return false;
  }
  size_t length = a->family == GCU_SOCKET_IPV4 ? 4 : 16;
  return memcmp(a->bytes, b->bytes, length) == 0;
}

/** Whether @p address is among the first @p count of @p list. */
static bool gcu_resolver_listed(const GCU_Socket_Address * list, size_t count,
  const GCU_Socket_Address * address) {
  for (size_t i = 0; i < count; ++i) {
    if (gcu_resolver_same_address(&list[i], address)) {
      return true;
    }
  }
  return false;
}

/**
 * The result for a failed system lookup of @p name.  A numeric address of
 * the other family has no address of this one, whatever code the system
 * chose to say so with: glibc says EAI_ADDRFAMILY, and wine's GetAddrInfoW
 * passes that Linux code through untranslated, where Windows' own code is
 * not one any document promises.  So that answer is not found on every
 * platform.  Only a failure is reclassified; a system that answers such a
 * name (glibc's ::ffff:a.b.c.d asked as IPv4) keeps its answer.
 */
static GCU_Resolver_Result gcu_resolver_failed(
  const char * name, GCU_Socket_Family family, int error) {
  GCU_Socket_Address literal;
  if (gcu_socket_address_parse(&literal, name, 0) == GCU_SOCKET_OK
      && literal.family != family) {
    return GCU_RESOLVER_NOT_FOUND;
  }
  return gcu_resolver_result_from_system(error);
}

#ifdef _WIN32
GCU_Resolver_Result gcu_resolver_result_from_system(int error) {
  switch (error) {
    case 0:
      return GCU_RESOLVER_OK;
    case WSAHOST_NOT_FOUND:
    case WSANO_DATA:
      return GCU_RESOLVER_NOT_FOUND;
    case WSATRY_AGAIN:
      return GCU_RESOLVER_TRY_AGAIN;
    case WSA_NOT_ENOUGH_MEMORY:
      return GCU_RESOLVER_ERR_OOM;
    default:
      return GCU_RESOLVER_ERR_OS;
  }
}

/* TODO(windows): never run on Windows, or under wine.  Compiled against the
 * MinGW-w64 headers by the cross build; its tests have only run on Linux. */
static GCU_Resolver_Result gcu_resolver_system(void * query_data,
  const char * name, GCU_Socket_Family family, GCU_Socket_Type type,
  GCU_Socket_Address * addresses, size_t capacity, size_t * out_count,
  int * out_error, int * out_os_error) {
  (void)query_data;
  (void)out_os_error;
  gcu_socket_startup_();
  // The name is printable ASCII (checked at the start), so widening each
  // byte is the whole conversion.
  WCHAR wide[GCU_RESOLVER_NAME_MAX + 2];
  size_t length = strlen(name);
  for (size_t i = 0; i <= length; ++i) {
    wide[i] = (WCHAR)(unsigned char)name[i];
  }
  ADDRINFOW hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family == GCU_SOCKET_IPV4 ? AF_INET : AF_INET6;
  hints.ai_socktype = type == GCU_SOCKET_STREAM ? SOCK_STREAM : SOCK_DGRAM;
  ADDRINFOW * list = NULL;
  int status = GetAddrInfoW(wide, NULL, &hints, &list);
  if (status != 0) {
    *out_error = status;
    return gcu_resolver_failed(name, family, status);
  }
  size_t count = 0;
  GCU_Resolver_Result result = GCU_RESOLVER_OK;
  for (ADDRINFOW * at = list; at; at = at->ai_next) {
    GCU_Socket_Address address;
    if (!at->ai_addr || !gcu_socket_address_from_native_(
          at->ai_addr, (int)at->ai_addrlen, &address)
        || gcu_resolver_listed(addresses, count, &address)) {
      continue;
    }
    if (count == capacity) {
      result = GCU_RESOLVER_ERR_LIMIT;
      break;
    }
    addresses[count++] = address;
  }
  FreeAddrInfoW(list);
  *out_count = count;
  return result;
}
#else
GCU_Resolver_Result gcu_resolver_result_from_system(int error) {
  switch (error) {
    case 0:
      return GCU_RESOLVER_OK;
    case EAI_NONAME:
#ifdef EAI_NODATA
    case EAI_NODATA:
#endif
#ifdef EAI_ADDRFAMILY
    case EAI_ADDRFAMILY:
#endif
      return GCU_RESOLVER_NOT_FOUND;
    case EAI_AGAIN:
      return GCU_RESOLVER_TRY_AGAIN;
    case EAI_MEMORY:
      return GCU_RESOLVER_ERR_OOM;
    default:
      return GCU_RESOLVER_ERR_OS;
  }
}

static GCU_Resolver_Result gcu_resolver_system(void * query_data,
  const char * name, GCU_Socket_Family family, GCU_Socket_Type type,
  GCU_Socket_Address * addresses, size_t capacity, size_t * out_count,
  int * out_error, int * out_os_error) {
  (void)query_data;
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family == GCU_SOCKET_IPV4 ? AF_INET : AF_INET6;
  hints.ai_socktype = type == GCU_SOCKET_STREAM ? SOCK_STREAM : SOCK_DGRAM;
  struct addrinfo * list = NULL;
  errno = 0;
  int status = getaddrinfo(name, NULL, &hints, &list);
  if (status != 0) {
    // Read before anything else can set errno.
    if (status == EAI_SYSTEM) {
      *out_os_error = errno;
    }
    *out_error = status;
    return gcu_resolver_failed(name, family, status);
  }
  // A name can be listed more than once (glibc answers "localhost" over IPv4
  // with 127.0.0.1 twice when the hosts file names it on two lines); each
  // address is kept once, so the limit counts distinct addresses.
  size_t count = 0;
  GCU_Resolver_Result result = GCU_RESOLVER_OK;
  for (struct addrinfo * at = list; at; at = at->ai_next) {
    GCU_Socket_Address address;
    if (!at->ai_addr || !gcu_socket_address_from_native_(
          at->ai_addr, (int)at->ai_addrlen, &address)
        || gcu_resolver_listed(addresses, count, &address)) {
      continue;
    }
    if (count == capacity) {
      result = GCU_RESOLVER_ERR_LIMIT;
      break;
    }
    addresses[count++] = address;
  }
  freeaddrinfo(list);
  *out_count = count;
  return result;
}
#endif

/**
 * Run the query for @p job, on a resolver thread, and leave its answer in
 * the job.  Touches nothing shared.
 */
static void gcu_resolver_answer(GCU_Resolver_Job * job) {
  GCU_Resolver * resolver = job->resolver;
  GCU_Resolver_Query query =
    resolver->query ? resolver->query : gcu_resolver_system;
  size_t count = 0;
  int error = 0;
  int os_error = 0;
  GCU_Resolver_Result status = query(resolver->query_data, job->name,
    job->family, job->type, job->addresses, resolver->max_addresses, &count,
    &error, &os_error);
  switch (status) {
    case GCU_RESOLVER_OK:
    case GCU_RESOLVER_NOT_FOUND:
    case GCU_RESOLVER_TRY_AGAIN:
    case GCU_RESOLVER_ERR_LIMIT:
    case GCU_RESOLVER_ERR_OOM:
    case GCU_RESOLVER_ERR_OS:
      break;
    default:
      status = GCU_RESOLVER_ERR_OS;
      break;
  }
  if (count > resolver->max_addresses) {
    // A query that claims more than it had room for: refused, not read.
    count = 0;
    status = GCU_RESOLVER_ERR_LIMIT;
  }
  // Only the family asked for, each address once, each with the port asked
  // for, in the order given.
  size_t kept = 0;
  if (status == GCU_RESOLVER_OK) {
    for (size_t i = 0; i < count; ++i) {
      GCU_Socket_Address address = job->addresses[i];
      if (address.family != job->family
          || gcu_resolver_listed(job->addresses, kept, &address)) {
        continue;
      }
      address.size = sizeof(GCU_Socket_Address);
      address.port = job->port;
      job->addresses[kept++] = address;
    }
    if (kept == 0) {
      status = GCU_RESOLVER_NOT_FOUND;
    }
  }
  job->status = status;
  job->count = kept;
  job->error = error;
  job->os_error = os_error;
}

//
// Delivery, on the loop's thread.
//

static void gcu_resolver_deliver(GCU_Loop_Op * op, void * user_data) {
  GCU_Resolver_Job * job = user_data;
  GCU_Resolver * resolver = job->resolver;

  GCU_MUTEX_LOCK(resolver->mutex);
  gcu_resolver_active_unlink(resolver, job);
  GCU_Resolver_Lookup * lookup = job->canceled ? NULL : job->lookup;
  GCU_Resolver_Callback callback = NULL;
  void * callback_data = NULL;
  if (lookup) {
    // Idle from here, so the callback may start it again.
    lookup->priv_job = NULL;
    job->lookup = NULL;
    callback = lookup->callback;
    callback_data = lookup->user_data;
  }
  GCU_MUTEX_UNLOCK(resolver->mutex);

  // A post the loop canceled means the loop was destroyed with the lookup
  // pending, which the caller was to prevent: the answer has nowhere to go.
  if (lookup && op->result.status == GCU_LOOP_OK) {
    GCU_Resolver_Answer answer;
    memset(&answer, 0, sizeof(answer));
    answer.size = sizeof(answer);
    answer.status = job->status;
    answer.error = job->error;
    answer.os_error = job->os_error;
    answer.name = job->name;
    answer.family = job->family;
    answer.type = job->type;
    answer.count = job->status == GCU_RESOLVER_OK ? job->count : 0;
    answer.addresses = answer.count ? job->addresses : NULL;
    callback(lookup, &answer, callback_data);
  }
  gcu_resolver_job_free(job);
}

//
// The threads.
//

#ifdef GCU_RESOLVER_PLANT_WAIT_BOTH_FAMILIES
/** Whether the other family's lookup of the same name is still unanswered. */
static bool gcu_resolver_sibling_unanswered(
  GCU_Resolver * resolver, const GCU_Resolver_Job * job) {
  GCU_Resolver_Job * lists[2] = {resolver->queue_head, resolver->active};
  for (int i = 0; i < 2; ++i) {
    for (GCU_Resolver_Job * at = lists[i]; at; at = at->next) {
      if (at != job && !at->canceled && at->loop == job->loop
          && at->family != job->family && strcmp(at->name, job->name) == 0
          && (at->state == GCU_RESOLVER_JOB_QUEUED
              || at->state == GCU_RESOLVER_JOB_RUNNING)) {
        return true;
      }
    }
  }
  return false;
}
#endif

/**
 * One thread: take queued jobs until there are none, then end.  A thread is
 * never kept idle, so nothing ever has to stop one.
 */
static void gcu_resolver_work(GCU_Resolver * resolver) {
  for (;;) {
    GCU_MUTEX_LOCK(resolver->mutex);
    GCU_Resolver_Job * job = resolver->queue_head;
    if (!job) {
      --resolver->threads;
      GCU_MUTEX_UNLOCK(resolver->mutex);
      gcu_resolver_release(resolver);
      return;
    }
    resolver->queue_head = job->next;
    if (!resolver->queue_head) {
      resolver->queue_tail = NULL;
    }
    --resolver->queued;
    job->state = GCU_RESOLVER_JOB_RUNNING;
    ++resolver->running;
    gcu_resolver_active_link(resolver, job);
    GCU_MUTEX_UNLOCK(resolver->mutex);

    gcu_resolver_answer(job);

    GCU_MUTEX_LOCK(resolver->mutex);
    --resolver->running;
    if (job->canceled) {
      // Canceled while in the system's call: nobody wants the answer.
      gcu_resolver_active_unlink(resolver, job);
      GCU_MUTEX_UNLOCK(resolver->mutex);
      gcu_resolver_job_free(job);
      continue;
    }
    job->state = GCU_RESOLVER_JOB_POSTED;
#ifdef GCU_RESOLVER_PLANT_WAIT_BOTH_FAMILIES
    // The planted defect: an answer waits until the lookup of the other
    // family for the same name on the same loop has its answer too.
    while (gcu_resolver_sibling_unanswered(resolver, job) && !job->canceled) {
      GCU_MUTEX_UNLOCK(resolver->mutex);
      gcu_thread_sleep(1);
      GCU_MUTEX_LOCK(resolver->mutex);
    }
#endif
#ifdef GCU_RESOLVER_PLANT_WRONG_THREAD
    GCU_MUTEX_UNLOCK(resolver->mutex);
    gcu_resolver_deliver(&job->post, job);
#else
    // Under the resolver's mutex, so that a cancel either came first (and
    // was seen above) or comes after the post (and is seen on delivery).
    if (resolver->post(job->loop, &job->post) != GCU_LOOP_OK) {
#ifdef GCU_RESOLVER_PLANT_FREE_REFUSED
      // The planted defect, as the code stood: free the job while the
      // record still points at it.
      gcu_resolver_active_unlink(resolver, job);
      GCU_MUTEX_UNLOCK(resolver->mutex);
      gcu_resolver_job_free(job);
      continue;
#else
      // The loop refused (its wake failed, or it is closing).  The answer
      // cannot be delivered, but the record still names the job, so the job
      // stays, pending, until the record's owner cancels it or destroys the
      // resolver; both run on the loop's thread, which is the only thread
      // that may free what the record points at.
      job->state = GCU_RESOLVER_JOB_DROPPED;
      GCU_MUTEX_UNLOCK(resolver->mutex);
      continue;
#endif
    }
    GCU_MUTEX_UNLOCK(resolver->mutex);
#endif
  }
}

#ifdef _WIN32
static DWORD WINAPI gcu_resolver_thread(LPVOID argument) {
  gcu_resolver_work(argument);
  return 0;
}
#else
static void * gcu_resolver_thread(void * argument) {
  gcu_resolver_work(argument);
  return NULL;
}
#endif

/**
 * Start a detached thread for @p resolver.  Its mutex is held.  These are
 * the platform's threads, not thread.h's: thread.h keeps a record of each
 * thread for joining, and a thread here is never joined, which is the point.
 */
static bool gcu_resolver_thread_start(GCU_Resolver * resolver) {
#ifdef _WIN32
  HANDLE handle = CreateThread(NULL, 0, gcu_resolver_thread, resolver, 0,
    NULL);
  if (!handle) {
    return false;
  }
  CloseHandle(handle);
  return true;
#else
  pthread_attr_t attributes;
  if (pthread_attr_init(&attributes) != 0) {
    return false;
  }
  // A new thread inherits its creator's signal mask.  The resolver's threads
  // run library code only, so every signal is blocked in them: a signal the
  // application handles (SIGINT, SIGTERM, SIGCHLD...) is then delivered to
  // one of its own threads, never to a thread blocked in getaddrinfo that
  // knows nothing about it.  The creator's mask is restored at once.
  sigset_t all;
  sigset_t saved;
  sigfillset(&all);
  if (pthread_sigmask(SIG_SETMASK, &all, &saved) != 0) {
    pthread_attr_destroy(&attributes);
    return false;
  }
  pthread_t thread;
  bool started =
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED) == 0
    && pthread_create(&thread, &attributes, gcu_resolver_thread, resolver)
       == 0;
  pthread_sigmask(SIG_SETMASK, &saved, NULL);
  pthread_attr_destroy(&attributes);
  return started;
#endif
}

//
// The calls.
//

static bool gcu_resolver_name_valid(const char * name, size_t * out_length) {
  size_t length = 0;
  while (name[length]) {
    unsigned char c = (unsigned char)name[length];
    if (c < 0x21 || c > 0x7e) {
      return false;
    }
    if (++length > GCU_RESOLVER_NAME_MAX + 1) {
      return false;
    }
  }
  if (length == 0
      || (length == GCU_RESOLVER_NAME_MAX + 1 && name[length - 1] != '.')) {
    return false;
  }
  *out_length = length;
  return true;
}

void gcu_resolver_lookup_init(GCU_Resolver_Lookup * lookup,
  GCU_Resolver_Callback callback, void * user_data) {
  if (!lookup) {
    return;
  }
  memset(lookup, 0, sizeof(*lookup));
  lookup->size = sizeof(*lookup);
  lookup->callback = callback;
  lookup->user_data = user_data;
}

GCU_Resolver_Result gcu_resolver_lookup_start(
  GCU_Resolver * resolver, GCU_Loop * loop, GCU_Resolver_Lookup * lookup,
  const char * name, uint16_t port, GCU_Socket_Family family,
  GCU_Socket_Type type) {
  size_t length = 0;
  if (!resolver || !loop || !lookup || lookup->size < sizeof(*lookup)
      || !lookup->callback || !name
      || (family != GCU_SOCKET_IPV4 && family != GCU_SOCKET_IPV6)
      || (type != GCU_SOCKET_STREAM && type != GCU_SOCKET_DATAGRAM)
      || !gcu_resolver_name_valid(name, &length)) {
    return GCU_RESOLVER_ERR_INVALID;
  }
  if (!gcu_loop_is_owner_(loop)) {
    return GCU_RESOLVER_ERR_THREAD;
  }
  if (lookup->priv_job) {
    return GCU_RESOLVER_ERR_STATE;
  }

  // The memory first, outside the lock.
  GCU_Resolver_Job * job = gcu_allocator_calloc(resolver->allocator, 1,
    sizeof(*job) + resolver->max_addresses * sizeof(GCU_Socket_Address));
  if (!job) {
    return GCU_RESOLVER_ERR_OOM;
  }
  job->resolver = resolver;
  job->loop = loop;
  job->lookup = lookup;
  job->state = GCU_RESOLVER_JOB_QUEUED;
  job->port = port;
  job->family = family;
  job->type = type;
  memcpy(job->name, name, length + 1);
  gcu_loop_op_init(&job->post, gcu_resolver_deliver, job);

  GCU_MUTEX_LOCK(resolver->mutex);
#ifdef GCU_RESOLVER_PLANT_LOOSE_QUEUE
  // The planted defect, as the code stood: only a full set of running
  // lookups lets the queue limit bite, so a burst that arrives before any
  // thread has taken a lookup is accepted whole.
  if (resolver->running >= resolver->max_running
      && resolver->queued >= resolver->max_queued) {
#else
  // Every lookup waiting is either promised one of the places not yet taken
  // (max_running - running) or counts against max_queued.  Counting only
  // running lookups let a burst through before any thread had taken one.
  if (resolver->queued
      >= resolver->max_queued + (resolver->max_running - resolver->running)) {
#endif
    GCU_MUTEX_UNLOCK(resolver->mutex);
    gcu_allocator_free(resolver->allocator, job);
    return GCU_RESOLVER_ERR_LIMIT;
  }
  ++resolver->references;
  if (resolver->queue_tail) {
    resolver->queue_tail->next = job;
  }
  else {
    resolver->queue_head = job;
  }
  resolver->queue_tail = job;
  ++resolver->queued;

  // A thread for it unless one that is not in a call will take it.  Threads
  // in a call, canceled ones included, hold their places.
  if (resolver->threads < resolver->max_running
      && resolver->threads - resolver->running < resolver->queued) {
    ++resolver->threads;
    ++resolver->references;
    if (!gcu_resolver_thread_start(resolver)) {
      --resolver->threads;
      --resolver->references;
      if (resolver->threads == 0) {
        // Nothing will ever take it.
        gcu_resolver_queue_unlink(resolver, job);
        --resolver->references;
        GCU_MUTEX_UNLOCK(resolver->mutex);
        gcu_allocator_free(resolver->allocator, job);
        return GCU_RESOLVER_ERR_OS;
      }
      // A thread exists and will reach it.
    }
  }
  lookup->priv_job = job;
  GCU_MUTEX_UNLOCK(resolver->mutex);
  return GCU_RESOLVER_OK;
}

GCU_Resolver_Result gcu_resolver_lookup_cancel(GCU_Resolver_Lookup * lookup) {
  if (!lookup || lookup->size < sizeof(*lookup)) {
    return GCU_RESOLVER_ERR_INVALID;
  }
  GCU_Resolver_Job * job = lookup->priv_job;
  if (!job) {
    return GCU_RESOLVER_ERR_STATE;
  }
  // The job is alive while the record names it: only cancel and delivery,
  // both on this thread, forget it, and destroy may not run alongside.
  if (!gcu_loop_is_owner_(job->loop)) {
    return GCU_RESOLVER_ERR_THREAD;
  }
  GCU_Resolver * resolver = job->resolver;
  GCU_MUTEX_LOCK(resolver->mutex);
#ifdef GCU_RESOLVER_PLANT_CANCEL_WAITS
  // The planted defect: wait for the system's call to return.
  while (job->state == GCU_RESOLVER_JOB_RUNNING) {
    GCU_MUTEX_UNLOCK(resolver->mutex);
    gcu_thread_sleep(1);
    GCU_MUTEX_LOCK(resolver->mutex);
  }
#endif
  lookup->priv_job = NULL;
  job->lookup = NULL;
  job->canceled = true;
  if (job->state == GCU_RESOLVER_JOB_QUEUED) {
    // No thread has it: it goes now.
    gcu_resolver_queue_unlink(resolver, job);
    GCU_MUTEX_UNLOCK(resolver->mutex);
    gcu_resolver_job_free(job);
    return GCU_RESOLVER_OK;
  }
  if (job->state == GCU_RESOLVER_JOB_DROPPED) {
    // Its post was refused: nothing else holds it.
    gcu_resolver_active_unlink(resolver, job);
    GCU_MUTEX_UNLOCK(resolver->mutex);
    gcu_resolver_job_free(job);
    return GCU_RESOLVER_OK;
  }
  // RUNNING: its thread frees it when the call returns.  POSTED: the loop
  // delivers the post, which frees it.  Neither is waited for.
  GCU_MUTEX_UNLOCK(resolver->mutex);
  return GCU_RESOLVER_OK;
}

bool gcu_resolver_lookup_is_pending(const GCU_Resolver_Lookup * lookup) {
  return lookup && lookup->size >= sizeof(*lookup) && lookup->priv_job;
}

void gcu_resolver_destroy(GCU_Resolver * resolver) {
  if (!resolver) {
    return;
  }
  GCU_MUTEX_LOCK(resolver->mutex);
  // Queued jobs have no thread: they go now.
  GCU_Resolver_Job * queued = resolver->queue_head;
  resolver->queue_head = resolver->queue_tail = NULL;
  resolver->queued = 0;
  // Running and posted ones are forgotten, and freed by their thread or by
  // the loop, whenever that is.  Dropped ones (their post was refused) are
  // held by nothing else, so they go now, with the queued ones.
  GCU_Resolver_Job * job = resolver->active;
  while (job) {
    GCU_Resolver_Job * next = job->next;
    if (job->lookup) {
      job->lookup->priv_job = NULL;
      job->lookup = NULL;
    }
    job->canceled = true;
    if (job->state == GCU_RESOLVER_JOB_DROPPED) {
      gcu_resolver_active_unlink(resolver, job);
      job->next = queued;
      queued = job;
    }
    job = next;
  }
  for (GCU_Resolver_Job * at = queued; at; at = at->next) {
    if (at->lookup) {
      at->lookup->priv_job = NULL;
      at->lookup = NULL;
    }
  }
  GCU_MUTEX_UNLOCK(resolver->mutex);
  while (queued) {
    GCU_Resolver_Job * next = queued->next;
    gcu_resolver_job_free(queued);
    queued = next;
  }
  // The handle's reference.  The memory goes with the last one.
  gcu_resolver_release(resolver);
}

size_t gcu_resolver_count_running(const GCU_Resolver * resolver) {
  if (!resolver) {
    return 0;
  }
  GCU_Resolver * mutable_resolver = (GCU_Resolver *)resolver;
  GCU_MUTEX_LOCK(mutable_resolver->mutex);
  size_t count = mutable_resolver->running;
  GCU_MUTEX_UNLOCK(mutable_resolver->mutex);
  return count;
}

size_t gcu_resolver_count_queued(const GCU_Resolver * resolver) {
  if (!resolver) {
    return 0;
  }
  GCU_Resolver * mutable_resolver = (GCU_Resolver *)resolver;
  GCU_MUTEX_LOCK(mutable_resolver->mutex);
  size_t count = mutable_resolver->queued;
  GCU_MUTEX_UNLOCK(mutable_resolver->mutex);
  return count;
}
