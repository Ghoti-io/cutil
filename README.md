# Ghoti.io CUtil

The things C leaves you to write yourself: growable arrays, hash tables, thread
pools, safe file handling, sockets, running other programs, and more. CUtil
gives you one small, consistent API for all of it on Linux and Windows, and
needs nothing but the C standard library and the operating system.

It is written in C17, works from C++, and is the foundation of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

**Contents:** [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on CUtil](#working-on-cutil)

## A first look

This program, `show.c`, prints a file:

```c
#include <ghoti.io/cutil/file.h>
#include <stdio.h>

int main(void) {
  void * data = NULL;
  size_t length = 0;

  // Read the whole file, but refuse anything over 1 MiB.
  GCU_File_Result result =
      gcu_file_read("notes.txt", 1024 * 1024, NULL, &data, &length);
  if (result != GCU_FILE_OK) {
    fprintf(stderr, "notes.txt: %s\n", gcu_file_result_string(result));
    return 1;
  }

  fwrite(data, 1, length, stdout);
  gcu_file_free(NULL, data);
  return 0;
}
```

## Get it

CUtil comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o show show.c $(pkg-config --cflags --libs ghoti.io-cutil-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs. If CUtil is the only library you want, see
[Using CUtil on its own](#using-cutil-on-its-own).

## What's in the box

Each header stands alone, so include only the ones you need. They all live
under `<ghoti.io/cutil/...>`.

### Data

| I want to... | Header |
| --- | --- |
| Keep a growable list of structs | [`array.h`](include/ghoti.io/cutil/array.h) |
| Keep a growable list of numbers or pointers | [`vector.h`](include/ghoti.io/cutil/vector.h) |
| Look values up by key | [`hash.h`](include/ghoti.io/cutil/hash.h), with [`string.h`](include/ghoti.io/cutil/string.h) to hash the key |
| Add or multiply sizes without silent overflow | [`safemath.h`](include/ghoti.io/cutil/safemath.h) |
| Encode or decode base64 or hex | [`base64.h`](include/ghoti.io/cutil/base64.h), [`hex.h`](include/ghoti.io/cutil/hex.h) |
| Convert between UTF-8 and UTF-16 | [`utf.h`](include/ghoti.io/cutil/utf.h) |
| Get repeatable random numbers from a seed (not for security) | [`random.h`](include/ghoti.io/cutil/random.h) |

### Files and the system

| I want to... | Header |
| --- | --- |
| Read a whole file, or replace one safely | [`file.h`](include/ghoti.io/cutil/file.h) |
| Create, list or remove directories | [`dir.h`](include/ghoti.io/cutil/dir.h) |
| Join, split and clean up paths | [`path.h`](include/ghoti.io/cutil/path.h) |
| Map a file into memory | [`mmap.h`](include/ghoti.io/cutil/mmap.h) |
| Lock a file against other programs | [`filelock.h`](include/ghoti.io/cutil/filelock.h) |
| Run a program and collect its output | [`subprocess.h`](include/ghoti.io/cutil/subprocess.h) |
| Read or set environment variables | [`env.h`](include/ghoti.io/cutil/env.h) |
| Load a plugin or shared library | [`library.h`](include/ghoti.io/cutil/library.h) |
| Find out why a system call failed | [`error.h`](include/ghoti.io/cutil/error.h) |

### Threads

| I want to... | Header |
| --- | --- |
| Spread work over several threads | [`pool.h`](include/ghoti.io/cutil/pool.h) |
| Get results back in the order I submitted them | [`sequencer.h`](include/ghoti.io/cutil/sequencer.h) |
| Start and join a thread myself | [`thread.h`](include/ghoti.io/cutil/thread.h) |
| Protect shared data | [`mutex.h`](include/ghoti.io/cutil/mutex.h), [`rwlock.h`](include/ghoti.io/cutil/rwlock.h), [`atomic.h`](include/ghoti.io/cutil/atomic.h) |
| Make threads wait for each other | [`cond.h`](include/ghoti.io/cutil/cond.h), [`semaphore.h`](include/ghoti.io/cutil/semaphore.h), [`barrier.h`](include/ghoti.io/cutil/barrier.h) |
| Run setup code exactly once | [`once.h`](include/ghoti.io/cutil/once.h) |
| Give each thread its own data | [`tls.h`](include/ghoti.io/cutil/tls.h) |

### Networking and event loops

| I want to... | Header |
| --- | --- |
| Use TCP or UDP | [`socket.h`](include/ghoti.io/cutil/socket.h) |
| Handle many connections and timers on one thread | [`loop.h`](include/ghoti.io/cutil/loop.h) |
| Look up a host name without blocking | [`resolver.h`](include/ghoti.io/cutil/resolver.h) |
| Pause a function and resume it later | [`fiber.h`](include/ghoti.io/cutil/fiber.h) |
| Measure elapsed time or set a deadline | [`clock.h`](include/ghoti.io/cutil/clock.h) |

### Memory

| I want to... | Header |
| --- | --- |
| Supply my own allocator | [`allocator.h`](include/ghoti.io/cutil/allocator.h) |
| Log allocations while hunting a leak | [`memory.h`](include/ghoti.io/cutil/memory.h) |

## More examples

### Keep a growable list of structs

```c
#include <ghoti.io/cutil/array.h>
#include <stdio.h>

typedef struct {
  int x;
  int y;
} Point;

int main(void) {
  GCU_Array * points = gcu_array_create(sizeof(Point), 0, NULL);
  if (!points) {
    return 1;
  }

  for (int i = 0; i < 3; i++) {
    Point p = {i, i * i};
    if (!gcu_array_append(points, &p)) {  // Copies p into the array.
      gcu_array_destroy(points);
      return 1;
    }
  }

  for (size_t i = 0; i < gcu_array_count(points); i++) {
    const Point * p = gcu_array_at(points, i);
    printf("(%d, %d)\n", p->x, p->y);
  }

  gcu_array_destroy(points);
  return 0;
}
```

### Spread work over every processor

```c
#include <ghoti.io/cutil/pool.h>
#include <stdio.h>

static int square(void * ctx) {
  int * n = ctx;
  *n = *n * *n;
  return 0;  // Anything else reports a failure.
}

int main(void) {
  int numbers[] = {1, 2, 3, 4, 5};
  size_t count = sizeof(numbers) / sizeof(numbers[0]);

  GCU_Pool_Config config = {.thread_count = GCU_POOL_THREADS_AUTO};
  GCU_Pool * pool = gcu_pool_create(&config);
  if (!pool) {
    return 1;
  }

  bool ok = true;
  for (size_t i = 0; i < count; i++) {
    ok = gcu_pool_enqueue(pool, square, &numbers[i]) && ok;
  }
  ok = gcu_pool_wait(pool) == 0 && ok;  // Wait until every task is done.
  gcu_pool_destroy(pool);

  for (size_t i = 0; ok && i < count; i++) {
    printf("%d\n", numbers[i]);
  }
  return ok ? 0 : 1;
}
```

### Run another program

There is no shell involved, so a file name with spaces or quotes in it is just
a file name.

```c
#include <ghoti.io/cutil/subprocess.h>
#include <stdio.h>

int main(void) {
  const char * argv[] = {"git", "--version", NULL};
  GCU_Subprocess_Options options = {.argv = argv};
  GCU_Subprocess_Result result;

  if (gcu_subprocess_run(&options, &result) != 0) {
    fprintf(stderr, "could not start git\n");
    return 1;
  }
  if (result.outcome == GCU_SUBPROCESS_EXITED && result.exit_code == 0
      && result.out) {
    printf("%s", result.out);
  }

  gcu_subprocess_result_free(&result);
  return 0;
}
```

## Good to know

- **Check what you get back.** Functions report failure through their return
  value: `false`, `NULL` or a result code, depending on the function.
- **`NULL` means the default allocator.** Wherever a function takes a
  `GCU_Allocator`, you can pass `NULL`. If you pass your own, pass the same one
  when you free.
- **Containers don't lock themselves.** If threads share one, you do the
  locking. `vector.h` and `hash.h` include a mutex for you to use.
- **Hash tables store the hash, not the key.** Two different keys with the same
  hash share one entry, so check the key yourself when that matters.
- **Containers don't free what your elements point to.** That is your job, and
  each container has a cleanup hook to help.

## Learn more

These guides go deeper than the header comments:

- **Memory:** [allocators and leak tracing](documentation/memory.md)
- **Files:** [reading and replacing files](documentation/file.md), [paths and the environment](documentation/path.md)
- **Threads:** [thread pool](documentation/thread-pool.md), [sequencer](documentation/sequencer.md), [fibers](documentation/fiber.md)
- **Networking:** [event loop, sockets and clock](documentation/loop.md), [name lookup](documentation/resolver.md)
- **Data:** [base64](documentation/base64.md), [hex](documentation/hex.md), [UTF-8 and UTF-16](documentation/utf.md), [random numbers](documentation/random.md)

For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

CUtil has not had its first release, so its API can still change.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Built with MinGW, and tested less often than Linux |
| macOS | Incomplete: the event loop and fibers report that they are unsupported |

## Using CUtil on its own

CUtil depends on no other library, so you can install it without the suite. You
need GCC, GNU Make and `pkg-config`.

```bash
git clone https://github.com/Ghoti-io/cutil.git
cd cutil
make
sudo make install
```

## Working on CUtil

The tests also need [GoogleTest](https://github.com/google/googletest).

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make test-tsan` | Runs the threading tests with a data-race checker |
| `make check-oracle` | Compares the random number generators with other implementations (needs containers; run `make oracle-build` first) |
| `make help` | Lists everything else |

**Installing two versions side by side.** `make BRANCH=-dev` builds a separate
copy whose package is `ghoti.io-cutil-dev`. Its files and symbols have their own
names, so both copies can even be loaded into one program.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER), and [COPYING](COPYING) for
the GPL text it builds on.

Contributions are not being accepted at this time.
[CONTRIBUTING.md](CONTRIBUTING.md) says what helps instead.
