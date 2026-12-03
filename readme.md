# mylang

A dynamically-typed, interpreted scripting language built from scratch
in C++, with two execution engines for the same language: a
tree-walking interpreter and a bytecode VM.

## System workflow

```mermaid
flowchart TD
    A[".mylang source file"] --> B["Lexer<br/>(src/lexer/)"]
    B --> C["Tokens"]

    C --> D["Parser<br/>(src/parser/)"]
    D --> E["AST<br/>(src/ast/)"]
    E --> F["Tree-walking Interpreter<br/>(src/interpreter/)"]
    F --> G["Program output"]
    F -.uses.-> H["Standard Library<br/>(src/stdlib/)"]
    F -.imports.-> I["Module Loader<br/>(src/interpreter/module_loader.cpp)"]
    I -.loads another.-> A

    C --> J["Compiler<br/>(src/vm/compiler.cpp)"]
    J --> K["Bytecode Chunk<br/>(src/vm/chunk.cpp)"]
    K --> L["VM execution loop<br/>(src/vm/vm.cpp)"]
    L --> G
    L -.uses.-> N["VM Standard Library<br/>(src/vm/vm_*lib.cpp)"]
    L -.imports.-> O["Modules<br/>(src/vm/vm_module.h)"]
    L -.frees cycles.-> P["Cycle collector<br/>(src/vm/gc.cpp)"]

    style F fill:#2d5,color:#000
    style L fill:#58c,color:#fff
```

Two independent execution paths share the same `Lexer`/`Token` front
end, then diverge:

- **Tree-walking interpreter** (default) — the reference for the
  language's behavior: functions/closures, classes/inheritance, arrays,
  maps, imports, and the whole standard library.
  `./mylang script.mylang`
- **Bytecode VM** (`--vm` flag) — compiles to a flat instruction stream
  and runs it on a stack-based loop instead of walking the AST. It
  supports the whole language the interpreter does (closures, classes
  with inheritance, arrays, maps, imports, the standard library), and
  adds a cycle collector so reference cycles (a closure that captures
  itself, an array that contains itself) are freed. The few places where
  it differs from the interpreter are listed in `docs/vm_notes.md`.
  `./mylang --vm script.mylang`

See `docs/vm_notes.md` for why there are two engines and how the VM
works.

## Build

**With g++ directly** (Linux/macOS, or Git Bash on Windows; this compiles
every `.cpp` under `src/`, so it never goes out of date when a file is added):
```bash
g++ -std=c++17 -O2 -Isrc $(find src -name '*.cpp') -o mylang
```

**With CMake** (the way to build on Windows with MSVC):
```bash
cmake -B build
cmake --build build
```
The source files are listed explicitly in `CMakeLists.txt`: when you add a
`.cpp` file, add it there too and re-run `cmake -B build`.

## Test

```bash
python tests/run_tests.py
```

Runs every program in `tests/cases/` on both engines and compares stdout, stderr
and the exit code with the `.expected` file next to it (it finds `mylang.exe` in
the repo root or `build/Release`; pass `--exe PATH` for another build, for
example a sanitizer build). `python tests/run_tests.py --update` rewrites the
expected files from the current output: read `git diff tests/` before committing
it, so a bug is not saved as the expected result. See the top of
`tests/run_tests.py` for the `.expected` format.

To run the suite under the sanitizers (g++/clang, Linux or Git Bash), build a
second executable and point the runner at it:
```bash
g++ -std=c++17 -O1 -g -fsanitize=address,undefined -Isrc $(find src -name '*.cpp') -o mylang_asan
ASAN_OPTIONS=detect_leaks=0 python tests/run_tests.py --exe ./mylang_asan
```
Add `-DMYLANG_GC_STRESS` to the compile line to make the VM collect garbage
before every instruction. Leak checking is off here because the tree-walker
frees reference cycles (a closure stored in the scope it captures) only
through the VM's cycle collector; run `--engine vm` with
`ASAN_OPTIONS=detect_leaks=1` to leak-check the VM.

## Run

**Tree-walking interpreter (default):**
```bash
./mylang path/to/script.mylang
```

**Bytecode VM:**
```bash
./mylang --vm path/to/script.mylang
./mylang --vm          # VM REPL
```

## Benchmarks

`bench/` holds a small benchmark suite (`bench_*.mylang`: calls, loops, arrays,
maps, method calls, closures, allocation, strings) and a runner. Build in
Release mode first (`cmake --build build --config Release`), then:

```
powershell -ExecutionPolicy Bypass -File bench\run_bench.ps1
```

It times each script on the VM (best and median of several runs) and once on
the tree-walking interpreter, and checks that every run printed the same
output, so a faster result is never a wrong one. `-Save` appends the table,
with the date, git commit and machine, to `bench/results.md`, so you can compare
before and after a change; `-SkipTree` benchmarks the VM only. The header of
`bench\run_bench.ps1` lists all the options.

## Docs

See `docs/language_spec.md` for the language grammar/semantics (including
the list of features that are not implemented yet), and `docs/vm_notes.md`
for the bytecode VM's design, its differences from the interpreter, and its
limits.