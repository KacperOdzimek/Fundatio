# Fundatio

**Fundatio** is a minimalistic set of C11 single-header libraries for application development: one graphics API, one threading API, one filesystem API and the algorithms and mathematics between them. Each library is a thin abstraction over the platform with explicit error handling, so that state stays consistent when an operation fails.

## Design Points

1. Every library is one header in `include/fundatio`; the implementation is compiled where its build macro is defined.
2. Fallible functions return a `fnd_<lib>_status` (`ok` is `0`); results go through out-params, which are cleared before anything else so a failure leaves them `NULL` / `0`.
3. Create functions take the created object as their first argument and pair with a `fnd_<lib>_free_*` that accepts `NULL`.
4. Object handles are trusted, parameters are checked in every build.
5. No hidden allocations on hot paths; libraries are modular, build only the ones you need.
6. C only: every header requires a C11 compiler and rejects older C standards and C++.

## Contents

| Header | Domain | Prefix | Purpose |
| ------ | ------ | ------ | ------- |
| `mathematics/linear_algebra.h` | Mathematics | `fnd_lia` | Vectors, column-major matrices, transforms, GPU affine packing |
| `mathematics/camera.h` | Mathematics | `fnd_cam` | Vulkan clip-space projections, view matrices, free and orbit cameras |
| `algorithm/partitioner.h` | Algorithm | `fnd_par` | TLSF memory suballocator |
| `algorithm/segmenter.h` | Algorithm | `fnd_seg` | Segmenting uploads over bandwidth-constrained connections |
| `platform/graphics.h` | Platform | `fnd_gfx` | Graphics RHI: devices, memory, bindless resources, commands, timelines, windows |
| `platform/threads.h` | Platform | `fnd_thr` | Threads, mutexes, condition variables, read-write locks, semaphores, barriers |
| `platform/filesystem.h` | Platform | `fnd_vfs` | Virtual filesystem with mounts, directory watching and file mapping |

## Building

Define a library's build macro in exactly one `.c` file before including it; include the header without the macro everywhere else.

```c
// fundatio.c, the one translation unit that builds the threads implementation
#define FUNDATIO_THREADS_IMPL
#include "fundatio/platform/threads.h"
```

To build every library at once, use `fundatio/fundatio.h`:

```c
// fundatio.c
#define FUNDATIO_IMPL
#define FUNDATIO_GRAPHICS_VULKAN   // graphics backend, required
#include "fundatio/fundatio.h"
```

| Header | Build macro | Link (Linux) | Notes |
| ------ | ----------- | ------------ | ----- |
| `linear_algebra.h` | none, header only | `-lm` | |
| `camera.h` | none, header only | `-lm` | Needs `linear_algebra.h` |
| `partitioner.h` | `FUNDATIO_PARTITIONER_IMPL` | | |
| `segmenter.h` | `FUNDATIO_SEGMENTER_IMPL` | | |
| `threads.h` | `FUNDATIO_THREADS_IMPL` | `-pthread` | Windows 8 or newer |
| `filesystem.h` | `FUNDATIO_FILESYSTEM_IMPL` | | Windows Vista or newer |
| `graphics.h` | `FUNDATIO_GRAPHICS_IMPL` and `FUNDATIO_GRAPHICS_VULKAN` | `-lglfw -ldl` | Needs the `threads.h` and `partitioner.h` implementations; Vulkan 1.3 headers and GLFW 3.3+ |

1. The compiler target is 64-bit; `graphics.h` rejects 32-bit builds at compile time.
2. On Linux, `threads.h` and `filesystem.h` need POSIX 2008. They define `_DEFAULT_SOURCE` themselves when their header is the first include of the implementation file; otherwise define it on the command line.
3. `FUNDATIO_GRAPHICS_VALIDATE` enables the Vulkan validation layers (Vulkan SDK required).
4. Vulkan is loaded at runtime through volk (`depedency/volk`), so no `-lvulkan` is needed.

## Repository Structure

- **include** — the libraries
- **depedency** — third-party sources used by implementations (volk)
- **tests** — one test program per library, `tests/<name>_test.c`

## Tests

Each test states its build command in its header comment. The CPU libraries run under AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
for t in partitioner segmenter threads filesystem mathematics; do gcc -std=c11 -Wall -Wextra -Wpedantic -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/${t}_test.c -o ${t}_test -pthread -lm && ./${t}_test || break; done
```

The graphics test runs on every supported GPU with validation layers enabled and passes when it prints `OK` with no `Validation Error` in the output. Its shaders are compiled with `glslc` first:

```bash
for s in tri.vert tri.frag depth.frag fill.comp; do glslc --target-env=vulkan1.3 tests/graphics/$s -o tests/graphics/$s.spv; done
```

```bash
gcc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g -fsanitize=address,undefined -Iinclude tests/graphics_test.c -o graphics_test -lglfw -ldl -pthread && ./graphics_test tests/graphics window
```

> LeakSanitizer may report leaks inside GTK, fontconfig, dbus or unloaded Vulkan drivers when a window is created; none of them originate in Fundatio.

## Platform Support

| Header | Linux | Windows |
| ------ | :---: | :-----: |
| `graphics.h` (Vulkan) | Yes | Untested |
| `threads.h` | Yes | Untested |
| `filesystem.h` | Yes | Untested |
| `partitioner.h`, `segmenter.h`, `linear_algebra.h`, `camera.h` | Yes | Portable C |

> *Untested* means the Windows backend is written but has not been compiled or run since the December 2026 rework. Build and run the tests with MSVC or MinGW before shipping on Windows.
