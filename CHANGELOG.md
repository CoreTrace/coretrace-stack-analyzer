# Changelog

Notable changes are grouped by release. See [all releases](https://github.com/CoreTrace/coretrace-stack-analyzer/releases) for older versions.

## Unreleased

- `ConstParameterNotModified` leaves a `va_list` parameter as it is. It suggested `const char *` on
  arm64 macOS, where a `va_list` is a pointer, and `const __va_list_tag *` on x86_64 Linux, where
  it is an array that a parameter turns into a pointer: neither type is a `va_list`, and `va_copy`
  refuses a pointer to const. A typedef of another pointer type keeps the suggestion, and so does a
  type of the program that is only named `va_list`, such as a C++ alias in a namespace.
- The uninitialized-variable analysis counts a call to `snprintf` or `vsnprintf` as a write of
  its destination (#293). A buffer that only such a call filled was reported as "never
  initialized", in the function that makes the call and in the callers of a function that passes
  its parameter to it, in the same file or in another one analyzed with it. With a size that is
  a constant from 1 to `INT_MAX`, the first byte of the destination counts as initialized, and
  reading it is no longer reported. So do the bytes that every call with a literal format
  writes: its plain characters, the least that each integer prints, a `%c`, a literal given to a
  `%s`, and the terminator, within the size. A format with a conversion that may make the call
  fail counts for its first byte only, as a failed call may write nothing else: a wide character
  or string, a width or a precision taken from an argument, a string that is not a literal, a
  floating-point number. Where the result of the call was compared and found to be zero or more,
  the call succeeded: these conversions count too for the least they print, and so do as many
  characters as the result is known to be, in the buffer that the call wrote. In optimized IR,
  the buffer of a loop body used again in the next round, before the check or after it, is
  another one, whose reads stay reported. The other bytes do not count, as the formatted text
  decides how many are written: reading the last one, or sending the whole buffer to `write`, is
  still reported. A call with a size of zero writes nothing, and the report stays: the size is a
  constant of zero, or a value that is zero wherever the call runs, whether it is held in a
  local, in a register, in a field or in a global that nothing sets, read once or twice, or
  computed. A function that gives such a call its own size, as it is or lowered, keeps that in
  its summary: the buffer of a caller that gives it zero is reported too, in the same file or in
  another one analyzed with it.
- The uninitialized-variable analysis forgets what a local held when its lifetime starts again or
  ends (`llvm.lifetime.start`, `llvm.lifetime.end`), as LLVM defines them. Optimized IR marks them
  where a local of a loop body is used again in the next round, as one piece of code: reading the
  new buffer before anything writes it is reported, and so is a read once the lifetime has ended.
  Both were read as one lifetime.
- `ConstParameterNotModified` leaves the parameters of a function used as a callback as they
  are (#217). Such a function is called through a pointer to function, whose type sets the types
  of its parameters: the `const` that was suggested for them did not compile. This covers a
  function whose address is passed to a call, stored, returned or placed in an initializer, a
  lambda converted to a pointer to function, and, in a multi-file run, a function that another
  file uses as a callback. A file analyzed alone still gets the suggestion for a function that
  only another file uses as a callback.
- The uninitialized-variable analysis counts `va_start` and `va_copy` as a write of the `va_list`
  they are given (#298). A `va_list` that `va_arg`, `vsnprintf` or `va_end` read after its
  `va_start` was reported as "never initialized" or as read before its initialization, on arm64
  macOS, on x86_64 Linux, on aarch64 Linux and on 32-bit PowerPC Linux. The write covers the
  `va_list` alone, as clang declares it and LLVM lowers these intrinsics for the target and for the
  calling convention of the function: one pointer on Darwin, on Windows and UEFI and for a function
  of the Win64 convention (`ms_abi`), 24 bytes for System V on x86_64 (16 on x32), 32 bytes for
  AAPCS on AArch64 and on SystemZ outside z/OS, 12 bytes on Hexagon with musl and on Xtensa, and
  one pointer on every other target. On z/OS, clang 20 declares the 32 bytes of SystemZ, but LLVM's
  `va_start` and `va_copy` write one pointer at their start: reading the other fields after them is
  still reported, also where clang 20's `va_arg` reads them. On 32-bit PowerPC outside AIX, the
  write covers the two counts and the two pointers of the 12 bytes, but not the two reserved bytes
  between them, which `va_start` leaves as they are and `va_copy` copies as they are: reading them
  is still reported after `va_start`, and after a `va_copy` from a `va_list` where they hold
  nothing. A field that follows a `va_list` in a structure stays uninitialized, and reading it is
  still reported, in optimized IR without debug information too: every `va_list` holds a pointer at
  least, so the write never reaches the fields around it. `va_arg` and the source of `va_copy`
  count as reads of their `va_list`: one that runs before `va_start` is reported. A function that
  copies a `va_list` into the one of its caller keeps that in its summary, in the same file or in
  another one analyzed with it, also through a pointer that the caller gives inside a structure,
  when every path to its return makes the copy, in one block or on each branch of a test: after a
  copy that a path skips, made by the function or by one it calls, the read of the caller's
  `va_list` is still reported. A copy through a pointer that a structure holds goes to the
  `va_list` that this pointer designates when the copy is made: when the function stores another
  pointer there first, the read of the `va_list` that the caller gave is still reported, and the
  other one counts as written.
- A function that writes through the pointer that a structure of its caller holds writes where that
  pointer points when the function is called (#298). After the caller's last store there, a call
  given the structure that may store another pointer there, because its summary writes these bytes
  or because no summary describes it, leaves the variable stored there before without a known value:
  reading it is reported, where that variable counted as written. A call whose summary writes other
  bytes of the structure, or a `memset` of a known length over other bytes, leaves the pointer as it
  was. A function that leaves the value of one of its parameters in a field of what another one
  points to, on every path to its return, keeps that in its summary, in the same file or in another
  one analyzed with it: after a call to it, the variable that its caller gave is the one written
  through that field, where it was reported as never initialized or as read before its
  initialization.
- A store through the pointer that a structure of the caller holds counts, for the caller, as a
  write of the variable it points to, as a call that writes through that pointer already did.
  Reading the variable after the call was reported as read before its initialization, unless the
  call was inlined.
- The uninitialized-variable analysis reports a read of a variable once for each location that the
  debug information gives it. A read that the compiler turns into several loads at one location
  was reported once for each load, with the same text: three times for a `va_arg` that reads a
  `va_list` without a value on x86_64 Linux, which loads the offset of the next register, then the
  register save area or the area of the arguments on the stack. Reads at the same line and column
  of two headers, or of two calls inlined at different places, are still reported apart.
- `scripts/ci/run_code_analysis.py` gives `--jobs=1` to each analyzer when it runs one on every
  processor. Each of them used to choose its own number of threads, as if it had every processor
  to itself. A `--jobs` or a `--config` passed through `--analyzer-arg` keeps the caller's
  choice. Fewer analyzers than processors still choose for themselves: the script runs at most
  one per processor, and fewer when the inputs split into fewer groups. On this repository's
  self-analysis, with 4 analyzers on 4 processors, `--jobs=1` changed the time of the run by
  less than 2 % and lowered its memory peak by 4 to 7 %.
- `ResourceLifetime.DoubleRelease` is decided release by release by the ownership engine where
  it can. A release of a pointer that holds only NULL or a resource still owned no longer gets a
  report: a release on each branch of an `if`/`else` or `switch`, in a `catch` that returns,
  after `p = NULL`, or of a null pointer in a function that allocates nothing. A potential
  double release is now also reported through an alias, including one passed to a release
  wrapper (`q = p; free(p); free(q);` only got the "inter-procedural resource analysis
  incomplete" warning), and when every allocation a pointer may hold was released before. The
  double releases already reported stay, such as a second call to a release wrapper in the same
  or another file, or `release_both(p, p)` when the callee always releases both parameters.
  Where the engine cannot decide (a pointer from unknown code, a resource unknown code may hold,
  a release inside a loop, two releases in one call that may not run together, or may release
  different allocations), the previous counters decide as before, including the
  "released without a matching acquire" check. The message is unchanged; `--verbose` prints the
  engine's verdict on each release (`[DR-VERDICT]`). Still not handled: conditions correlated
  across branches (#105), a release repeated by a loop (#275), a reset to NULL joined with a path
  where the resource is live (#276), a variable given an unrelated pointer (#277), and a callee
  that resets `*pp` to NULL (#278).
- An index-bounds pilot bounds `buf[i]` on a stack array, indexed directly rather than through
  a pointer, with ScalarEvolution. It works on a copy of the function whose local variables live
  in registers; the analyzed IR is unchanged. An index the copy proves in bounds no longer gets a
  report, such as `buf[i + 1]` in `for (i = 0; i < 10; i += 2)`. An index that leaves the array
  on every run of the function that returns is a Warning under the new rules
  `StackBufferOverflow.EveryRun` and `NegativeStackIndex.EveryRun`, and its message no longer
  says "potential". A range that only may leave the array is still a "potential" Warning, now
  also found when a parameter guarded before the loop sets its count. An access in a loop that
  runs no iteration gets the "this access appears unreachable" note. Where the copy does not
  bound the index, the existing result stays.
- Stack buffer overflow checks no longer take the store of an element's address, such as
  `char* end = &buf[10]` or the end of a range-based `for`, for a write to that element.
  Forming a pointer one past the end is valid C and C++. A read or write through a pointer
  variable holding the address is checked where it happens instead: `char* p = &buf[10];
  *p = 42;` is reported on `*p = 42`, with the variable in the alias path. The variable is
  followed when the store of the address is its last write on every path to the access; one
  assigned on a single branch is not.
- A call that receives the address of a stack array is checked against what the callee reads or
  writes through it, in the same file or in another file analyzed with it (#266):
  `char* p = &buf[8]; f(p);`, where `f` writes `*p` or passes `p` to a function that does, is
  reported on the call, with the bytes written and the place of the write. Only the accesses
  the callee makes on every run, at a constant offset from the address it receives, count. An
  access behind a condition, at a variable offset, or through a function pointer is not
  followed, and gives no report.
- VLA sizes, local stack sizes and the "this access appears unreachable" note on buffer
  overflows read a local variable from the store that last wrote it, as MemorySSA finds it, and
  apply casts to it. They used to take the last constant stored anywhere in the function. A
  store after the read, a store on one branch only, or a store of another width changed the
  result then, and `(unsigned char)300` read as 300. The note now also requires every edge into
  the access to be dead. It no longer appears on accesses that run, such as an access after a
  loop.
- Building requires LLVM 20. CMake rejects an older LLVM when it configures the build, where
  LLVM 19 passed that check and then failed to compile. On macOS, `scripts/build.sh` looks for
  Homebrew `llvm@20` before `llvm`, a later version, and no longer for `llvm@19` or `llvm@18`.
- The GitHub Action accepts `llvm-version: 20` only. On a runner for which apt.llvm.org
  publishes no LLVM 20 packages, such as `ubuntu-26.04`, it stops with an error before
  installing LLVM (#255).
- StackBufferOverflow and MultipleStoresToStackBuffer resolve each pointer variable to its
  stack array once per function, by strongly connected components: pointer variables
  assigned from one another no longer make the analysis walk every path between them,
  which never finished on zlib's `crc32.c` and cppcheck's `simplecpp.cpp` (#215). Pointers
  assigned from one another in a cycle that reaches two different arrays now resolve to no
  array, as any pointer with several possible arrays does, where each used to be reported
  against its own array.
- With the compile IR cache, a `.ll` input read from the cache lists each value's uses in the
  order the run that parsed its text had (#279). The entry's bitcode holds that order; it was
  written without it, and the two runs could list the callers of a function, or the users of
  a global variable, another way. No diagnostic was seen to change. The cache schema changes
  to `compile-ir-cache-v5`: entries written by an earlier build are no longer looked up, so
  the first run after the update compiles or parses each input once more and writes its
  entry again. The earlier entries stay in the cache directory, unused.
- Added an authors file and linked the repository documents from the README.
- SARIF rules carry a title (`shortDescription`) and a description (`fullDescription`) instead
  of their id, and `describeRule` (`RuleCatalog.hpp`) gives them to programs linking the analyzer.
- In a multi-file run, the inputs load at once and their sources compile in parallel: on at
  most two workers when `--jobs` is left to the machine (the default, or `--jobs=auto`), and on
  `min(N, 4)` with `--jobs=N`, as each compilation in progress holds its own memory. The other
  phases use `--jobs` as before. Each compilation runs in its compile command's directory through
  coretrace-compiler's `-working-directory`, instead of moving the whole process there under a
  lock that let one source compile at a time. Compilations that pass `-mllvm`, `-mdebug-pass`,
  `-mlimit-float-precision`, `-ftime-report` or `-fno-integrated-cc1` still run one at a time.
  Under glibc, the memory the compilations freed is given back to the system once the inputs are
  loaded. coretrace-compiler is updated to v0.13.0, which gives each compilation a working
  directory of its own.
- `--dump-ir` into a directory gives a file of its own to each of the inputs whose names are
  one file there: `a/unit.c` and `b/unit.c` are each written to `unit.c.<suffix>.ll`, the
  suffix coming from their path, whatever their order. They shared `unit.c.ll`, which the last
  one loaded took. The other inputs keep `<file name>.ll`. Arguments that name one file, such
  as `a/unit.c` and `./a/unit.c`, have one file, which the last of them, sorted, writes, once.
  `--timing` logs each file written.

## v0.22.0

- SMT queries support unknown ranges with wrapping semantics.
- SARIF rules include their CWE tags and security severity.
- Recursion diagnostics have named rules, and result paths preserve the input spelling.

[Full v0.22.0 notes](https://github.com/CoreTrace/coretrace-stack-analyzer/releases/tag/v0.22.0).
