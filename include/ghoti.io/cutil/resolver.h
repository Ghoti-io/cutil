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

/**
 * @file
 *
 * The system resolver, asynchronously: a host name in, its addresses of one
 * family out, delivered on the thread of the loop that asked, with nothing
 * on that thread ever waiting for it.
 *
 * The design and the reasoning behind each decision are recorded in
 * `documentation/resolver.md`.
 *
 * ## What it asks
 *
 * The operating system's resolver, `getaddrinfo` (POSIX) or `GetAddrInfoW`
 * (Windows), so the hosts file and the machine's configured name servers
 * are the operating system's business.  Neither call has an asynchronous
 * form, so each lookup runs on a thread of the resolver's own and its answer
 * is posted back to the loop (loop.h), where the callback runs.
 *
 * **One lookup asks for one address family.**  A caller that wants both
 * starts two, so that the IPv6 and IPv4 answers arrive separately, as soon as
 * each is known, which is what a dialer racing the two families needs
 * (RFC 8305, section 3).  The addresses of one answer are in the order the
 * system gave them, which is its preference order (RFC 6724 where it
 * implements that).
 *
 * ## Records, cancel, and threads
 *
 * A lookup is a ::GCU_Resolver_Lookup record the caller owns, as a loop
 * operation is: initialize it, start it, and its callback is entered once,
 * on the loop's thread, from inside gcu_loop_run() or gcu_loop_run_once().
 * Starting, canceling and asking whether it is pending are done on that
 * thread too.
 *
 * **Cancel is final and never waits.**  Once gcu_resolver_lookup_cancel()
 * returns ::GCU_RESOLVER_OK the callback will not be entered and the record
 * is idle: it may be freed, or started again.  The system's call cannot be
 * interrupted, so the thread running it is left to finish on its own; its
 * answer, whenever it comes, is dropped.  That thread still counts against
 * the cap on concurrent lookups until it finishes, because it is still a
 * thread blocked in the system's resolver, and that is what the cap is for.
 *
 * On POSIX the resolver's threads block every signal, so a signal the
 * application handles is delivered to one of its own threads, never to one
 * blocked in the system's resolver.  The starting thread's mask is restored
 * before gcu_resolver_lookup_start() returns.
 *
 * **Destroying the resolver never waits either.**  Every lookup still
 * pending is canceled as above, and the threads still in a system call are
 * left to finish and free what is theirs.  The resolver's allocator must
 * therefore outlive those threads; the default allocator always does.
 *
 * **Answer or cancel every lookup before destroying its loop.**  After
 * gcu_loop_destroy() returns, a lookup still pending on that loop is
 * undefined: its thread may post to the freed loop, and its record may not
 * be canceled or asked about.  (An answer already posted when the loop is
 * destroyed is dropped and freed by the destroy, without its callback; that
 * is the one case the library can make safe, and it is not a license.)
 *
 * **An answer the loop refuses is dropped, and its lookup stays pending.**
 * gcu_loop_post() fails only when the loop's wake fails (the OS refused) or
 * the loop is being destroyed.  The callback will not come, but
 * gcu_resolver_lookup_is_pending() still reports the lookup, and
 * canceling it (or destroying the resolver) frees it.  A caller that bounds
 * its wait with a timer, as it would for a slow name server, recovers.
 *
 * ## Limits
 *
 * At most `max_running` lookups are in the system's resolver at once; more
 * wait, at most `max_queued` of them, and a start beyond that is refused with
 * ::GCU_RESOLVER_ERR_LIMIT.  So at most `max_running + max_queued` lookups
 * are accepted and not yet answered, counting from when each is started,
 * however quickly the starts come.  An answer with more than `max_addresses`
 * addresses is ::GCU_RESOLVER_ERR_LIMIT, never a silently shortened list.
 *
 * ## Names
 *
 * A name is ASCII: an internationalized name is passed in its A-label
 * (`xn--`) form, as DNS carries it, so that no platform converts a Unicode
 * name on its own (Windows would convert some and POSIX would not).  At
 * most 253 characters, 254 with a trailing dot.
 *
 * A numeric address is answered without a query, by the system's resolver
 * and by its rules, which this module does not narrow: glibc accepts the
 * legacy IPv4 forms (`127.1`, `0x7f.1`, `2130706433`), and answers
 * `::ffff:1.2.3.4` asked as IPv4 with `1.2.3.4`.  A numeric address of the
 * other family is ::GCU_RESOLVER_NOT_FOUND.  A caller that wants one strict
 * form parses the name with gcu_socket_address_parse() first.
 *
 * ## Loops, exit and unloading
 *
 * One resolver may serve lookups on several loops at once, each on its own
 * thread: a lookup's answer is delivered on the loop it was started on, and
 * it may be canceled only from that loop's thread.
 *
 * A resolver thread may still be in the system's call, holding the
 * resolver's memory, after gcu_resolver_destroy() returns.  Exiting the
 * process then is safe: the thread is ended with it.  Unloading this library
 * (`dlclose`) while one is in a call is not: the thread would return into
 * code that is gone.  Wait until gcu_resolver_count_running() has been 0
 * after the last lookup was answered or canceled before unloading.
 */

#ifndef GHOTI_IO_GCU_RESOLVER_H
#define GHOTI_IO_GCU_RESOLVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/cutil/loop.h>
#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The longest name a lookup takes, in characters, not counting a trailing
 * dot: a DNS name's 255 octets in presentation form (RFC 1035, 2.3.4).
 */
#define GCU_RESOLVER_NAME_MAX 253

/**
 * The outcome of a resolver call, and the status of an answer.
 */
typedef enum GCU_Resolver_Result {
  GCU_RESOLVER_OK = 0,          ///< Succeeded; an answer with addresses.
  GCU_RESOLVER_ERR_INVALID,     ///< A bad argument: NULL, an uninitialized
                                ///<   record, a name that is not one, an
                                ///<   unknown family or type, a zero limit.
  GCU_RESOLVER_ERR_OOM,         ///< No memory.
  GCU_RESOLVER_ERR_UNSUPPORTED, ///< This build has no loop to answer on.
  GCU_RESOLVER_ERR_THREAD,      ///< Not called on the loop's thread.
  GCU_RESOLVER_ERR_STATE,       ///< Not valid now: the record is pending, or
                                ///<   is idle when a cancel was asked for.
  GCU_RESOLVER_ERR_LIMIT,       ///< A limit in ::GCU_Resolver_Config was
                                ///<   reached.
  GCU_RESOLVER_ERR_OS,          ///< The system refused: a thread could not
                                ///<   be started, or its resolver failed.
  GCU_RESOLVER_NOT_FOUND,       ///< An answer only: the name has no address
                                ///<   of this family, or does not exist.
  GCU_RESOLVER_TRY_AGAIN,       ///< An answer only: the system's resolver
                                ///<   could not get an answer now (a name
                                ///<   server did not reply); a later lookup
                                ///<   may succeed.
  GCU_RESOLVER_RESULT_COUNT,    ///< The number of results; not itself one.
} GCU_Resolver_Result;

/**
 * A resolver.  Opaque.
 */
typedef struct GCU_Resolver GCU_Resolver;

/**
 * A lookup record.  See ::GCU_Resolver_Lookup.
 */
typedef struct GCU_Resolver_Lookup GCU_Resolver_Lookup;

/**
 * What a lookup found.  Valid only during the callback it is passed to: copy
 * what is wanted.
 */
typedef struct GCU_Resolver_Answer {
  size_t size;                  ///< `sizeof(GCU_Resolver_Answer)`.
  GCU_Resolver_Result status;   ///< ::GCU_RESOLVER_OK with at least one
                                ///<   address; ::GCU_RESOLVER_NOT_FOUND;
                                ///<   ::GCU_RESOLVER_TRY_AGAIN;
                                ///<   ::GCU_RESOLVER_ERR_LIMIT (more than
                                ///<   `max_addresses`); ::GCU_RESOLVER_ERR_OOM;
                                ///<   or ::GCU_RESOLVER_ERR_OS.
  int error;                    ///< The system resolver's own code when it
                                ///<   failed (`getaddrinfo`'s `EAI_` value,
                                ///<   or the Winsock error), else 0.
  int os_error;                 ///< With `EAI_SYSTEM`, the `errno` behind
                                ///<   it (or what a query hook reported);
                                ///<   else 0.
  const char * name;            ///< The name asked for.
  GCU_Socket_Family family;     ///< The family asked for.
  GCU_Socket_Type type;         ///< The socket type asked for.
  size_t count;                 ///< How many addresses; 0 unless OK.
  const GCU_Socket_Address * addresses; ///< Each with the port asked for,
                                ///<   in the system's order of preference.
} GCU_Resolver_Answer;

/**
 * Called, on the loop's thread, with a lookup's answer.
 *
 * The record is idle when this is entered: it may be started again from
 * here, or freed.  The resolver may be destroyed from here.  The answer and
 * everything it points to are valid until this returns.
 *
 * @param lookup The record.
 * @param answer What was found.
 * @param user_data The pointer given to gcu_resolver_lookup_init().
 */
typedef void (*GCU_Resolver_Callback)(GCU_Resolver_Lookup * lookup,
  const GCU_Resolver_Answer * answer, void * user_data);

/**
 * A function that answers a lookup in place of the system's resolver: for a
 * fixed table of names, or for a test that has to control when an answer
 * comes.  It runs on the resolver's threads, several at once, and must be
 * safe to call that way.
 *
 * @param query_data The pointer in ::GCU_Resolver_Config.
 * @param name The name, checked as gcu_resolver_lookup_start() checks it.
 * @param family The family asked for.  Addresses of another family are
 *   left out of the answer.
 * @param type The socket type asked for.
 * @param addresses Room for the answer's addresses.  Their ports are set
 *   afterwards to the one asked for.
 * @param capacity How many fit: `max_addresses`.
 * @param out_count Receives how many were written.
 * @param out_error Receives a code for the answer's `error`, or 0.
 * @param out_os_error Receives a code for the answer's `os_error`, or 0.
 * @return ::GCU_RESOLVER_OK, ::GCU_RESOLVER_NOT_FOUND,
 *   ::GCU_RESOLVER_TRY_AGAIN, ::GCU_RESOLVER_ERR_LIMIT when more than
 *   @p capacity would have been written, ::GCU_RESOLVER_ERR_OOM or
 *   ::GCU_RESOLVER_ERR_OS.  Anything else is answered as
 *   ::GCU_RESOLVER_ERR_OS.
 */
typedef GCU_Resolver_Result (*GCU_Resolver_Query)(void * query_data,
  const char * name, GCU_Socket_Family family, GCU_Socket_Type type,
  GCU_Socket_Address * addresses, size_t capacity, size_t * out_count,
  int * out_error, int * out_os_error);

/**
 * Delivers an answer to a loop in place of gcu_loop_post(): a test seam, for
 * making a post fail.  It is called on a resolver thread while the
 * resolver's lock is held, so it must not call the resolver.  It must behave
 * as gcu_loop_post() does: on success the record is the loop's until its
 * callback runs; on any other result the record is untouched and its
 * callback is never entered.
 *
 * @param loop The loop the lookup was started on.
 * @param op The record to post.
 * @return ::GCU_LOOP_OK when posted; anything else refuses it.
 */
typedef GCU_Loop_Result (*GCU_Resolver_Post)(GCU_Loop * loop, GCU_Loop_Op * op);

/**
 * How a resolver is built.  Initialize with gcu_resolver_config_default()
 * and change what differs.
 */
typedef struct GCU_Resolver_Config {
  /// Allocator for the resolver and its lookups, or `NULL` for the default.
  /// It must outlive every thread the resolver started: a lookup canceled,
  /// or pending when the resolver is destroyed, frees its memory when the
  /// system's call returns, which may be long after.  The default allocator
  /// lasts for the process and always qualifies.
  const GCU_Allocator * allocator;
  /// Lookups in the system's resolver at once, canceled ones still running
  /// included.  At least 1.  Default 8.
  size_t max_running;
  /// Lookups waiting for one of those places.  0 refuses a lookup whenever
  /// every place is taken.  Default 256.
  size_t max_queued;
  /// Addresses in one answer.  At least 1.  Default 64.
  size_t max_addresses;
  /// Answers lookups instead of the system's resolver, or `NULL` for the
  /// system's.  Default `NULL`.
  GCU_Resolver_Query query;
  /// Passed to `query`.
  void * query_data;
  /// Posts answers to their loops instead of gcu_loop_post(), or `NULL` for
  /// it.  Default `NULL`.
  GCU_Resolver_Post post;
} GCU_Resolver_Config;

/**
 * A lookup: one name, one family, one answer.
 *
 * Initialize it with gcu_resolver_lookup_init() and start it with
 * gcu_resolver_lookup_start().  From then until its callback is entered or
 * it is canceled it is the resolver's: do not move, free or reinitialize
 * it.  The layout is published so that a caller may embed one in a structure
 * of its own; **every member after `user_data` is private.**
 */
struct GCU_Resolver_Lookup {
  size_t size;                     ///< `sizeof(GCU_Resolver_Lookup)`.
  GCU_Resolver_Callback callback;  ///< Entered with the answer.
  void * user_data;                ///< Passed to the callback.

  /// @cond HIDDEN_SYMBOLS
  void * priv_job;                 ///< Private.  The lookup in flight.
  /// @endcond
};

/**
 * Fill @p config with the defaults: the default allocator, 8 running, 256
 * queued, 64 addresses, the system's resolver.
 *
 * @param config The configuration.  `NULL` is ignored.
 */
GCU_API void gcu_resolver_config_default(GCU_Resolver_Config * config);

/**
 * Create a resolver.  No thread is started until a lookup needs one, and
 * none is kept once there is no work.
 *
 * @param out_resolver Receives the resolver; written only on success.
 *   Destroy it with gcu_resolver_destroy().
 * @param config The configuration, or `NULL` for the defaults.
 * @return ::GCU_RESOLVER_OK; ::GCU_RESOLVER_ERR_INVALID for NULL or a zero
 *   `max_running` or `max_addresses`; ::GCU_RESOLVER_ERR_OOM;
 *   ::GCU_RESOLVER_ERR_OS when the resolver's lock cannot be initialized; or
 *   ::GCU_RESOLVER_ERR_UNSUPPORTED where the build has no loop
 *   (::GCU_LOOP_SUPPORTED is 0), since there is nothing to answer on.
 */
GCU_API GCU_Resolver_Result gcu_resolver_create(
  GCU_Resolver ** out_resolver, const GCU_Resolver_Config * config);

/**
 * Destroy a resolver, without waiting for anything.
 *
 * Every lookup still pending is canceled: its callback will not be
 * entered, and its record is idle once this returns.  Lookups still in the
 * system's resolver finish on their own threads, after this has returned,
 * and their answers are dropped.  It may be called from a lookup's callback.
 * No other thread may use the resolver or its records while this runs, or
 * at all afterwards.
 *
 * @param resolver The resolver, or `NULL`, which is ignored.
 */
GCU_API void gcu_resolver_destroy(GCU_Resolver * resolver);

/**
 * Prepare a lookup record.  Call it once before the first start; after
 * that an idle record may simply be started again.
 *
 * @param lookup The record.  Must not be pending.
 * @param callback Entered with the answer.  Required by the start.
 * @param user_data Passed to the callback.
 */
GCU_API void gcu_resolver_lookup_init(GCU_Resolver_Lookup * lookup,
  GCU_Resolver_Callback callback, void * user_data);

/**
 * Start looking up the addresses of one family for a name.
 *
 * The answer comes through the record's callback, on @p loop's thread, from
 * inside gcu_loop_run() or gcu_loop_run_once(); never from inside this
 * call, even for a numeric name.  Every lookup started on a loop must have
 * been answered or canceled before the loop is destroyed (see the file
 * comment).
 *
 * @param resolver The resolver.
 * @param loop The loop to answer on.  Called on its thread.
 * @param lookup An initialized, idle record with a callback.
 * @param name The host name or numeric address; copied.  See the file
 *   comment for what a name may be.
 * @param port The port each address in the answer carries.
 * @param family ::GCU_SOCKET_IPV4 or ::GCU_SOCKET_IPV6.
 * @param type The socket type the addresses are for, passed to the system's
 *   resolver as the hint.  Each address appears once in the answer, however
 *   many times the system listed it (glibc lists 127.0.0.1 twice for
 *   "localhost" when the hosts file names it on two lines).
 * @return ::GCU_RESOLVER_OK when started (the callback will come, unless
 *   the lookup is canceled); ::GCU_RESOLVER_ERR_INVALID for NULL, an
 *   uninitialized record, one with no callback, an empty or too long name,
 *   a name with a byte outside printable ASCII, an unknown family or type;
 *   ::GCU_RESOLVER_ERR_THREAD off the loop's thread;
 *   ::GCU_RESOLVER_ERR_STATE for a record already pending;
 *   ::GCU_RESOLVER_ERR_LIMIT when `max_running` lookups are running and
 *   `max_queued` are waiting; ::GCU_RESOLVER_ERR_OOM; or
 *   ::GCU_RESOLVER_ERR_OS when no thread was running and none could be
 *   started.  On any failure the record is idle and no callback will come.
 */
GCU_API GCU_Resolver_Result gcu_resolver_lookup_start(
  GCU_Resolver * resolver, GCU_Loop * loop, GCU_Resolver_Lookup * lookup,
  const char * name, uint16_t port, GCU_Socket_Family family,
  GCU_Socket_Type type);

/**
 * Cancel a pending lookup, at once.
 *
 * On ::GCU_RESOLVER_OK the callback will not be entered and the record is
 * idle.  This never waits for the system's resolver: a lookup already in
 * it is left to finish on its thread, and its answer is dropped (see the
 * file comment for why it still counts against `max_running` until then).
 *
 * @param lookup The record.
 * @return ::GCU_RESOLVER_OK; ::GCU_RESOLVER_ERR_INVALID for NULL or an
 *   uninitialized record; ::GCU_RESOLVER_ERR_STATE for an idle record
 *   (never started, answered, or already canceled); or
 *   ::GCU_RESOLVER_ERR_THREAD off the thread of the loop it was started on.
 */
GCU_API GCU_Resolver_Result gcu_resolver_lookup_cancel(
  GCU_Resolver_Lookup * lookup);

/**
 * Whether a record is pending: started, and neither answered nor
 * canceled.  Asked on the loop's thread.
 *
 * @param lookup The record.
 * @return `true` while pending; `false` for an idle record or NULL.
 */
GCU_API bool gcu_resolver_lookup_is_pending(
  const GCU_Resolver_Lookup * lookup);

/**
 * How many lookups are in the system's resolver now, canceled ones whose
 * call has not returned included.  At most `max_running`.  From any thread;
 * the answer may be out of date by the time it is read.
 *
 * @param resolver The resolver.
 * @return The count, or 0 for NULL.
 */
GCU_API size_t gcu_resolver_count_running(const GCU_Resolver * resolver);

/**
 * How many lookups are waiting for a place.  From any thread, as above.
 *
 * @param resolver The resolver.
 * @return The count, or 0 for NULL.
 */
GCU_API size_t gcu_resolver_count_queued(const GCU_Resolver * resolver);

/**
 * A short name for a result, for messages.
 *
 * @param result Any value; one out of range gets a placeholder.
 * @return A string with static storage.
 */
GCU_API const char * gcu_resolver_result_string(GCU_Resolver_Result result);

/**
 * The result for a failure code from the system's resolver: what the
 * resolver itself answers with, published for a ::GCU_Resolver_Query that
 * calls the system's resolver in its own way.
 *
 * On POSIX, @p error is `getaddrinfo`'s return: `EAI_NONAME`, `EAI_NODATA`
 * and `EAI_ADDRFAMILY` (where defined) are ::GCU_RESOLVER_NOT_FOUND,
 * `EAI_AGAIN` is ::GCU_RESOLVER_TRY_AGAIN, `EAI_MEMORY` is
 * ::GCU_RESOLVER_ERR_OOM.  On Windows it is `GetAddrInfoW`'s:
 * `WSAHOST_NOT_FOUND` and `WSANO_DATA` are not found, `WSATRY_AGAIN` is try
 * again, `WSA_NOT_ENOUGH_MEMORY` is out of memory.  0 is ::GCU_RESOLVER_OK
 * and anything else (`EAI_SYSTEM`, `EAI_FAIL`...) is ::GCU_RESOLVER_ERR_OS.
 *
 * @param error The code.
 * @return The result.
 */
GCU_API GCU_Resolver_Result gcu_resolver_result_from_system(int error);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCU_RESOLVER_H
