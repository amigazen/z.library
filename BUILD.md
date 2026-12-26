# z.library build

SAS/C + smake project for AmigaOS 3.2 / 4.x. Layout follows `amihttp.library`
and `CLib39x`: `Source/lib_source` builds the product, `SDK/` ships headers and
the SFD.

## Targets (`Source/lib_source`)

| Command | Output | Purpose |
|---------|--------|---------|
| `smake` | `z.library` | Shared library, full zlib + 41 public LVOs |
| `smake static` | `zlib.lib` | Static deflate/inflate core (`Z_SOLO`, AWeb-style) |
| `smake stubs` | `zlibstubs.lib` | `autoinit_z_base.o` + `z_stubs.o` → LVOs |
| `smake install` | `SDK/Libs`, `SDK/lib` | Build all three and copy them to the SDK |
| `smake headers` | `SDK/Include_H` | Copy the developer headers to the SDK |

No target copies anything outside the project. To use `z.library`, copy it from
`SDK/Libs` to `LIBS:` yourself, then run `avail flush`.

The binaries published in `SDK/` are the AC builds (see below).
`smake install` replaces them with SAS/C ones.

Requires NDK 3.2+ on `include:` (`clib/compiler-specific.h` is bundled under
`SDK/Include_H/clib/`).

## Test programs

`SDK/Examples/smakefile` builds the same harness twice: `ZTest` calls the
installed `z.library`, `ZTestStatic` is linked with `Source/lib_source/zlib.lib`
(run `smake static` there first). `smake ZTest` or `smake ZTestStatic` builds one.
`zlib.lib` has no `inflateBack()`, so only `ZTest` tests that.

## Building with AC

`Source/lib_source/makefile.ac` builds the same sources with AC, A68k and ALink
(GNU make). Its output goes in `obj-ac68020/`, apart from the SAS/C files.

| Command | Output |
|---------|--------|
| `make -f makefile.ac` | `obj-ac68020/z.library` |
| `make -f makefile.ac static` | `obj-ac68020/zlib.lib`, for programs built with AC |
| `make -f makefile.ac stubs` | `obj-ac68020/zlibstubs.lib`, for programs built with AC |
| `make -f makefile.ac ztest` | `obj-ac68020/ZTest`, which tests `z.library` |
| `make -f makefile.ac ztest-static` | `obj-ac68020/ZTestStatic`, the same tests on `zlib.lib` |
| `make -f makefile.ac install` | all three to `SDK/Libs` and `SDK/lib`, `zlib.h` and `zconf.h` to `SDK/Include_H/zlib` |

The processor is set by `CPU` in the makefile: 68020, or 68000 for any 680x0.
Add `HOST=1` to cross build on macOS or Linux.

## ABI

Library calls pass their parameters in registers. Everything else uses the
stack, with either compiler: the functions in `zlib.lib` and `zlibstubs.lib`,
and the callbacks `zalloc`, `zfree`, `in_func` and `out_func`. Do not build with
`PARAMETERS=REGISTERS`. A callback given to `z.library` that uses small data
needs `__saveds`.

LVO order and register conventions match `SDK/SFD/z_lib.sfd` (Fredrik Wikstrom
z.library v2, bias 30). Public types live in `libraries/z.h`; do not include
`zlib/zlib.h` from application code unless you link `zlib.lib` or `zlibstubs.lib`.

## zlib source tree

The files are those of the zlib 1.4 release, except for three changes that have to
be made again after an update:

- `zutil.h`: no search for a 64-bit type with SAS/C (`!defined(__SASC)`). It has
  none, and its preprocessor stops at 64-bit numbers.
- `zconf.h`: the `SEEK_` values of vbcc.
- `zconf.h`, `zlib.h`: `ZEXPORT` is `__stdargs` with SAS/C, and the callback types
  have it too, so a program built with register parameters still links and works.

Internal zlib compiles with `DEF=AMIGA`. The shared library routes allocator
calls through `malloc.c` (Exec pooled memory freed on expunge).

**Do not** `#include <libraries/z.h>` and `zlib/zlib.h` in the same `.c` file.
LVO wrappers (`z_lvo.c`) use internal `zlib.h` only; `StartUp.c` uses
`z_funcs.h` → public `libraries/z.h` for the functable declarations.

## Linking choices

- **Shared:** `LIBS:z.library` + `#include <proto/z.h>` — preferred for system
  software and amihttp gzip decode. Leave `z_stream.zalloc`/`zfree` NULL so
  inflate/deflate use the library memory pool (`malloc.c`).
- **Static:** `SDK/lib/zlib.lib` + `#include <zlib/zlib.h>` — link into a single executable
  (AWeb `z.lib` pattern); no `z.library` at runtime.
- **Stubs:** `SDK/lib/zlibstubs.lib` + stock zlib headers — legacy sources that
  call `deflate()`; opens `z.library` on the first stub call and
  closes it through `atexit()`.

## ZTest (`SDK/Examples`)

Standalone smoke harness — build with `smake` in `SDK/Examples` after
`smake static` and `smake headers`, and copy the `z.library` to test to `LIBS:`.
Redirect output to a file on Amiga
(`ZTest >RAM:ZTest.out`) and inspect PASS/FAIL lines before integrating gzip
into amihttp.

## Version

Library identity: version 2, revision 3 (`private/z_build.h`). Reported zlib
release string comes from internal `zlibVersion()` (currently 1.4).
