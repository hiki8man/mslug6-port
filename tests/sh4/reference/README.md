# SH-4 floating-point reference cases

Use this standalone tool to check a change to the AW math helpers before running a game.
It builds the live helpers and the independent [MIT reference model](../../../third_party/sh4_fpu_approx/UPSTREAM.txt)
in one test executable. The runtime, AOT compiler and game packages have no dependency
on the model. The comparison runs offline without any cartridge or firmware.

## Run

From the repository root, use CMake 3.24+, Python 3.9+ and a C++20 compiler. For example,
with Ninja and LLVM-MinGW on Windows, build both targets in separate directories.

```powershell
cmake -S tests/sh4/reference -B build-ref32 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=i686-w64-mingw32-clang++
cmake -S tests/sh4/reference -B build-ref64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++
cmake --build build-ref32
cmake --build build-ref64
python tests/sh4/reference/compare.py build-ref32/aw_sh4_reference.exe build-ref64/aw_sh4_reference.exe
```

With MSVC, configure each directory from its matching developer command prompt
using `-DCMAKE_CXX_COMPILER=cl` and `-DCMAKE_TRY_COMPILE_CONFIGURATION=Release`.
To check a single architecture, pass one executable to the script or use
`ctest --test-dir build-ref64 --output-on-failure`. For a multi-configuration
generator, select `Release` at build and test time and use the executable in
its configuration subdirectory.

Add `--bench` to the Python command to time short RN batches. The tool alternates
the order of the two implementations, then prints the median of seven samples in
nanoseconds per operation. Each sample repeats 4,096 inputs for at least four
milliseconds. These are host throughput measurements. They include operand loads
and writeback and cannot predict SH-4 instruction cycles or rollback time.

## Interpret the result

[cases.cpp](cases.cpp) fixes the input seeds and order. Each run uses single precision
with denormal flushing enabled, first rounding toward zero (RZ) and then to nearest (RN).

| Operation | Inputs per mode | Output words per mode |
| --- | ---: | ---: |
| FIPR | 4,096 vector pairs | 4,096 |
| FTRV | 4,096 matrix and vector pairs | 16,384 |
| FTRV_2D | The same pairs restricted to 2D affine transforms | 16,384 |
| FSCA | All 65,536 angles in a fixed shuffle | 131,072 |
| FSRRA | 4,096 positive values in [1, 4) | 4,096 |

[compare.py](compare.py) checks 344,064 little-endian 32-bit words per implementation.
A paired run compares both streams word by word across architectures and reports the
first differing operation, mode, word index and bit patterns. Each stream must also
match its own pinned SHA-256 digest. The script never updates those digests.

The AW and REF columns **can differ**. The report separates the sign of zero from
all other differences. For example, the reference models truncated products for
vector instructions, while AW accumulates in double precision. A successful run
means the two implementations each reproduce their own baseline. Review any
intentional baseline change together with the math revision and netplay checks.

The [reference header](https://github.com/Recompost/STILLBLEED/blob/e609091ec4bb66de2bc57f9abb8cde47ce023314/dc-runtime/third_party/sh4_fpu_approx/sh4_fpu_approx.h)
describes Dreamcast validation. This test uses only its value-returning functions.
It does not measure an Atomiswave board, validate exception flags or traps, or
exercise the instruction scheduler, audio output or game state.
