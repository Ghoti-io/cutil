# Resolver

**Status:** Implemented. `include/ghoti.io/cutil/resolver.h`,
`src/resolver.c` and `test/test-resolver.cpp` ship what this describes. The
Windows arm (`GetAddrInfoW`) is compiled and syntax-checked on every build,
but its tests have not yet run on Windows.

## Purpose

A server that connects onward (a proxy, a client that follows redirects, a
mail relay) has host names to turn into addresses, and it runs on an event
loop that must never block. The operating system's resolver is the only one
that honors the machine's configuration (its hosts file, its name servers,
whatever name service the administrator set up), and its one entry point,
`getaddrinfo` (`GetAddrInfoW` on Windows), blocks for as long as a name server
takes to answer or to fail to. This module runs that call where blocking does
no harm and hands the answer back to the loop.

It is not a DNS client. It sends no queries of its own, keeps no cache, and
knows no record type but addresses; a library that needs those would carry its
own client, and could reuse this module's threading shape.

## The shape

A lookup is a record the caller owns, like a loop operation (loop.h): the
caller initializes it, starts it with a name, a port, one address family and a
socket type, and its callback is entered exactly once, on the loop's thread,
from inside `gcu_loop_run()` or `gcu_loop_run_once()`, unless it is canceled
first. The answer carries the addresses (each with the port asked for, in the
system's order of preference), or a status that says why there are none:
`NOT_FOUND`, `TRY_AGAIN`, `ERR_LIMIT`, `ERR_OOM` or `ERR_OS`, with the system's
own error code beside it.

Starting and canceling happen on the loop's thread, which is the one thread
the loop's other operations are started on too; an attempt from another thread
is refused with `ERR_THREAD` rather than raced.

## Decisions

### 1. One family per lookup

A lookup asks for IPv4 or for IPv6, never for both. A dialer racing the two
families (RFC 8305, "Happy Eyeballs") wants the IPv6 answer the moment it is
known and the IPv4 answer separately, and a single combined `getaddrinfo` call
returns nothing until it has both. A caller that wants both starts two
lookups, which also lets it cancel one when the other has already connected.

Two lookups run in two threads, and each answer is posted when its own call
returns: nothing in the resolver relates the two. A test holds the IPv6
query in the system's call while the IPv4 answer is delivered, then the
reverse. `make check-network-defects` builds a resolver that holds an answer
until the other family's lookup of the same name has its answer too, and
requires that test to fail.

The flag `AI_ADDRCONFIG` is not set. It makes the answer depend on which
interfaces happen to be up when the call is made, which is a policy for the
dialer to apply, and a lookup that asked for one family has already said what
it wants.

### 2. Threads of its own, started on demand and never kept

`getaddrinfo` cannot be interrupted. A canceled lookup therefore leaves a
thread in the system's call until the call returns, and nothing can be allowed
to wait for that thread: not the cancel, not the resolver's teardown, not the
loop's. So the threads are the platform's own, created detached (`pthread`
with `PTHREAD_CREATE_DETACHED`, or `CreateThread` with its handle closed at
once), and are never joined.

The offload pool (`pool.h`) was not used, because its teardown joins its
workers by design, which is the wait this module must not have. `thread.h` is
not used either. Its detach now frees a thread's record when the thread ends,
so the leak that first ruled it out is gone, but it would still add work and
no correctness here. A `thread.h` thread is entered in a process-wide table
under a lock, and the library tears that table down at exit while a resolver
thread can still be in `getaddrinfo`. Its threads also start with the
creator's signal mask (§2a), so the mask would have to be set around it all
the same. A raw detached thread needs neither and is three calls.

A thread starts when a lookup is queued and every running thread is busy, up
to the cap. It takes lookups from the queue until the queue is empty and then
ends, so an idle resolver holds no threads, and destroying one has no thread
to stop.

Those claims are measured in threads, not lookups, because a canceled
lookup's thread is still a thread. On Linux a test counts the process's
threads in `/proc/self/task`. It holds ten lookups with three places,
cancels three in their calls, and starts three more. Through all of that
there are exactly three resolver threads, and none once the work is
answered. With the cap check removed from the start, the count rises to
eleven and the test fails.

A thread that cannot start (`pthread_create` refused) refuses the lookup only
when no thread exists to take it. A thread already running will reach the
queue, so the start is accepted. A test lowers `RLIMIT_NPROC` in a forked
child to make thread creation fail, and shows both arms. Root is exempt from
the limit, so the test skips there.

### 1a. Several loops, one resolver

A resolver is not tied to a loop: each lookup records the loop it was
started on, posts its answer there, and checks the caller is that loop's
thread when it is canceled. So one resolver serves a library that runs a
loop per thread, and its cap then bounds the threads in the system's
resolver for all of them together, which is the point of sharing it. A test
runs three loops on three threads against one resolver and checks every
answer arrives on its own loop's thread, and that a cancel from another
loop's thread is refused.

### 1b. Exit and unloading

A canceled lookup's thread may outlive the resolver, in the system's call.
That is safe at process exit: the thread ends with the process, and the
resolver's memory it holds comes from the caller's allocator, which is not
torn down at exit. Unloading the library while a thread is in a call is not
safe, because the thread would return into unmapped code. The header says
how to wait for it: `gcu_resolver_count_running()` reaching 0 after the last
lookup was answered or canceled. The resolver cannot do that wait itself
without breaking §4 and §5.

### 2a. The threads block every signal

A thread starts with its creator's signal mask, so a resolver thread started
from a loop thread would take any signal the loop thread could, and the
kernel delivers a process-directed signal to any thread that does not block
it. A SIGINT or SIGTERM meant for the application could then land on a
thread blocked in `getaddrinfo`, which runs no application code, and a
handler that expects to run on the main thread or interrupt its `epoll_wait`
would run in the wrong place. So the creating thread blocks every signal
around `pthread_create`, the new thread inherits that mask, and the creator's
mask is restored before the start returns. A test records the mask on the
resolver's thread (SIGINT blocked) and on the starting thread after the start
(unchanged). Windows has no signal masks.

The resolver's lock is checked when it is created: `pthread_mutex_init()` may
fail (`EAGAIN`, `ENOMEM`), and the create then returns `ERR_OS` with nothing
allocated. No test reaches that path. Nothing in the library can make a
default mutex fail to initialize, and the family has no seam for it.

### 3. The cap counts what is in the system's call

`max_running` bounds the threads in the system's resolver at once, and a
canceled lookup's thread counts until its call returns. The cap exists to
bound the threads blocked on name servers. A canceled lookup's thread is
still one of those, and a cap that forgot it would let a caller that cancels
and retries against an unreachable name server start threads without limit.
Lookups beyond the cap wait in a queue of at most `max_queued`, and a start
beyond that is refused with `ERR_LIMIT`: work is refused, never dropped
silently.

The limit counts places promised, not places taken. A lookup that has been
started but not yet picked up by a thread is waiting either for one of the
`max_running - running` places still free or in the queue, so a start is
refused once `queued >= max_queued + (max_running - running)`. Comparing
`running` against the cap alone, as the first version did, let a burst of
starts through before any thread had taken one: with `max_running` 1 and
`max_queued` 0, over two hundred were accepted. A test starts twenty back to
back with two places and a queue of three and requires exactly five. That
test depends on timing, because threads that take their lookups first make
the old rule right by accident. So the planted gate uses a second test that
does not: in a forked child, one thread is held in its call with a cap of two,
and `RLIMIT_NPROC` stops any second thread. One place stays free through the
whole burst, and exactly four more are admitted. `make check-network-defects`
restores the old rule and requires that test to fail.

### 4. Cancel is final, and never waits

When `gcu_resolver_lookup_cancel()` returns `OK`, the callback will not be
entered and the record is idle: the caller may free it, free what its
`user_data` points to, or start it again. That is only possible because the
lookup's working memory (the name, the answer) belongs to the resolver, not to
the record. The record and that memory point at each other until the lookup
ends, and cancel breaks both links under the resolver's lock:

- a lookup still queued is freed on the spot, and never reaches the system;
- one in the system's call is freed by its thread when the call returns;
- one whose answer is already posted to the loop is freed when the loop
  delivers the post, which finds it canceled and calls nothing.

The thread posts the answer while holding the resolver's lock, so a cancel
either comes before the post (and the thread sees it and drops the answer) or
after (and the delivery sees it). There is no moment in which both miss it.

### 5. Teardown never waits

`gcu_resolver_destroy()` cancels every pending lookup as above and returns.
The resolver's memory is reference-counted (the caller's handle, each lookup,
each thread) and is freed by whichever of them lets go last, which may be a
thread finishing a system call long after. That is why the allocator must
outlive the threads. The default allocator lasts for the process, so it
always does.

**Answer or cancel every lookup started on a loop before destroying the
loop.** This is the same rule as for the loop's own operations, and it is a
rule, not a convenience: after `gcu_loop_destroy()` returns, a lookup still
pending on that loop is undefined. Its thread may still be in the system's
call and will post to the freed loop when it returns, and its record names a
loop that no longer exists, so it may not be canceled or asked about. The one
case the library makes safe is an answer already posted when the loop is
destroyed: the loop cancels the post, and the delivery drops the answer and
frees it without entering the callback. That is tested, and it does not make
destroying a loop with lookups pending supported.

### 5a. A refused post leaves the lookup pending

`gcu_loop_post()` can refuse: the loop's wake can fail (the OS refused to
signal the eventfd or the completion port), or the loop can be closing. The
answer then cannot be delivered. Before the review this was handled by
freeing the lookup's memory on the thread, while the caller's record still
pointed at it, so a later cancel freed it again, and the lookup was neither
answered nor reported as pending. Now the thread marks it dropped and leaves
it where it is: the record still names it, `gcu_resolver_lookup_is_pending()`
says so, the callback never comes, and cancel (or destroying the resolver),
both on the loop's thread, frees it. The thread cannot free it itself,
because only the loop's thread may change what the record points at. A
caller that bounds its wait with a timer, as it would for a slow name
server, recovers the same way it does from one.

The seam for testing it is `GCU_Resolver_Config.post`, which replaces
`gcu_loop_post()`; a test's version refuses. `make check-network-defects`
restores the old free (`GCU_RESOLVER_PLANT_FREE_REFUSED`) and requires the
test that counts the lookup's memory across a refused post to fail.

### 6. Answers are posted, never delivered from the thread

The answer reaches the caller through `gcu_loop_post()`, so the callback runs
on the loop's thread with the loop's single-thread guarantees, and never from
inside `gcu_resolver_lookup_start()`, even for a numeric name the system
answers at once. A callback that may run inside the call that started it is a
re-entrancy hazard for every caller.

### 7. Names are ASCII; the limits refuse rather than shorten

A name is printable ASCII, at most 253 characters (254 with a trailing dot),
the longest a DNS name can be in text form. An internationalized name is given
in its A-label (`xn--`) form. Windows' `GetAddrInfoW` would convert some
Unicode names itself and POSIX `getaddrinfo` would not, so accepting them would
make the answer depend on the platform. Converting a name to its A-label form
is a job for the caller's Unicode library.

A numeric address is the system resolver's to parse, and this module does
not narrow its rules. On glibc that means the legacy IPv4 forms (`127.1`,
`0x7f.1`, a bare 32-bit number) are accepted, and `::ffff:1.2.3.4` asked as
IPv4 is answered with `1.2.3.4`. Windows and other C libraries differ in
detail, so the answer to a numeric name is not the same on every platform.
A literal of the other family is not found on every platform. glibc's
`getaddrinfo` says so with `EAI_ADDRFAMILY`. Under wine, `GetAddrInfoW`
returns that same Linux code (-9) untranslated, which no Winsock mapping
names, and what Windows itself returns is not documented. So when the system
lookup fails and the name parses (`gcu_socket_address_parse()`) as an
address of the other family, the answer is not found, with the system's code
kept in `error`. Only a failure is reclassified: a system that answers such
a name keeps its answer. A caller that wants one strict
form parses with `gcu_socket_address_parse()` first and needs no lookup at
all.

An answer with more than `max_addresses` addresses is `ERR_LIMIT`, not the
first `max_addresses` of them. A silently shortened list is a different answer
that looks like the right one.

### 8. A query hook, for tables and for tests

`GCU_Resolver_Config.query` replaces the system's resolver with a function of
the caller's, which runs on the resolver's threads. It serves a fixed table of
names (a test fixture, a sandbox with no network), and it is how the tests
control the moment a lookup is "in the system's call", which is the state that
cancel and teardown have to be shown not to wait on.

A hook reports the failure codes behind an answer (`error`, and `os_error`
for what `EAI_SYSTEM` means), as the system arm does. The mapping from the
system's codes to results is published as `gcu_resolver_result_from_system()`
for a hook that calls `getaddrinfo` its own way: `EAI_NONAME`, `EAI_NODATA`
and `EAI_ADDRFAMILY` are not found, `EAI_AGAIN` is try again, `EAI_MEMORY` is
out of memory, everything else (`EAI_SYSTEM`, `EAI_FAIL`) is the system
refusing, with Winsock's equivalents on Windows. Being public is also what
lets the mapping be tested code by code: no name server can be made to
return each code on demand.

### 9. Each address once

The system's resolver can list one address more than once: glibc answers
"localhost" over IPv4 with 127.0.0.1 twice when the hosts file names
localhost on two lines (one for IPv4, one for IPv6), and the duplicates are
separate `addrinfo` entries. A dialer would try the same address twice. The
system arm skips an address already collected, so `max_addresses` counts
distinct addresses, and the answer path drops repeats from a query hook too,
keeping the first and the order. Two addresses are the same when their
family, scope and bytes are; the port is the lookup's.

## Tests

`test/test-resolver.cpp` covers each of the decisions above: delivery on the
loop's thread and never inside the start; per-family filtering and the port;
each failure status; the address limit; cancel of a queued, a running and a
posted lookup; the cap holding while a canceled call is still running;
destroy with lookups running and queued, down to the last byte being freed
after the thread ends; restarting a record and destroying the resolver from a
callback; the thread checks; argument refusals; and the system's resolver for
numeric addresses of each family, which need no name server.

`make check-network-defects` builds the library twice with a planted defect,
and requires the named test to fail each time:

- `GCU_RESOLVER_PLANT_WRONG_THREAD` delivers the answer from the lookup's
  thread. `AnswersArriveOnTheLoopThreadAndNeverInsideStart` catches it.
- `GCU_RESOLVER_PLANT_CANCEL_WAITS` makes cancel wait for the system's call.
  `CancelReturnsWhileTheLookupIsStillInTheSystemCall` catches it.
