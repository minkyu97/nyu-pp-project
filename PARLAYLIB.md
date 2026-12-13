# ParlayLib reference for this project

This file is a user-facing reference for **ParlayLib** as vendored in
`external/parlaylib` at commit `5101769` (2025-09-17). It lists what the public
headers offer, what each function really does at that commit (read from the
code, not only from comments), and the traps we confirmed by running code.
If the submodule has moved past `5101769`, treat the details as possibly stale
(section 22 lists what to re-check).

Read it before writing parallel code in this repository. Check here before you
write a loop or a helper of your own: ParlayLib often already has the primitive,
for example `histogram_by_index`, `pack_index`, `group_by_index`,
`filter_into_uninitialized`, `counting_sort`, `WorkerSpecific`, `write_min` and
`blocked_for`.

## Contents

1. [Conventions and includes](#1-conventions-and-includes)
2. [Sequences, slices and ranges](#2-sequences-slices-and-ranges)
3. [Delayed (lazy) sequences](#3-delayed-lazy-sequences)
4. [Parallel loops and fork-join](#4-parallel-loops-and-fork-join)
5. [Map, tabulate, copy, for_each](#5-map-tabulate-copy-for_each)
6. [Reductions, scans and monoids](#6-reductions-scans-and-monoids)
7. [Filtering and packing](#7-filtering-and-packing)
8. [Searching, counting and predicates](#8-searching-counting-and-predicates)
9. [Sorting and merging](#9-sorting-and-merging)
10. [Grouping, histograms and deduplication](#10-grouping-histograms-and-deduplication)
11. [Restructuring: flatten, zip, append, tokens, split](#11-restructuring-flatten-zip-append-tokens-split)
12. [Random numbers and permutations](#12-random-numbers-and-permutations)
13. [Hash table](#13-hash-table)
14. [Concurrency utilities](#14-concurrency-utilities)
15. [Scheduler control, environment variables and macros](#15-scheduler-control-environment-variables-and-macros)
16. [Allocators and memory](#16-allocators-and-memory)
17. [I/O and parsing](#17-io-and-parsing)
18. [Type traits, relocation and small utilities](#18-type-traits-relocation-and-small-utilities)
19. [Internal helpers (internal, may change)](#19-internal-helpers-internal-may-change)
20. [Useful for this project](#20-useful-for-this-project)
21. [Pitfalls](#21-pitfalls)
22. [Verification notes](#22-verification-notes)

---

## 1. Conventions and includes

ParlayLib is header-only C++17 (C++20 optional; this project builds it as
C++20 with `PARLAY_USE_CXX_20`). It provides a parallel `sequence` container,
parallel algorithms on random-access ranges, lazy ("delayed") sequences, a
work-stealing fork-join scheduler and a pooled allocator. Everything public is
in `namespace parlay` (lazy-view operations are in `parlay::delayed`).

The project links the CMake target `parlay` (see `CMakeLists.txt`), added as
`SYSTEM`, so its headers do not trigger our `-Wall -Wextra -Werror`. Outside
CMake, compile with
`clang++-20 -std=c++20 -O2 -isystem external/parlaylib/include -pthread`.
Use `-isystem`, not `-I`: with `-I`, clang 20 prints `-Wnontrivial-memcall`
warnings from `sequence_base.h`, which break `-Werror` builds. Build flags
matter: test scratch programs with the same flags the project uses (CMake adds
ParlayLib as a `SYSTEM` include, so the warnings do not appear there).

| Header | What it brings in |
|---|---|
| `parlay/primitives.h` | Almost everything: algorithms, plus `sequence.h`, `delayed.h`, `delayed_sequence.h`, `monoid.h`, `parallel.h`, `random.h`, `range.h`, `slice.h`, `utilities.h`, grouping (`internal/group_by.h`). Include this by default. |
| `parlay/sequence.h` | `sequence`, `short_sequence`, `chars`, `to_sequence` |
| `parlay/parallel.h` | `parallel_for`, `par_do`, `blocked_for`, `num_workers`, `worker_id`, `execute_with_scheduler` |
| `parlay/delayed.h` | the `parlay::delayed` namespace (lazy map, filter, scan, zip, flatten...) |
| `parlay/monoid.h` | `plus`, `minimum`, `maximum`, `binary_op`, legacy monoids |
| `parlay/random.h` | `random_generator`, `random`, `random_shuffle`, `random_permutation` |
| `parlay/hash_table.h` | `hashtable`, `hash_numeric` (not included by `primitives.h`) |
| `parlay/io.h` | `chars_from_file`, `chars_to_file`, `file_map`, `to_chars`, `chars_to_int`... (not included by `primitives.h`) |
| `parlay/worker_specific.h` | `WorkerSpecific<T>` (not included by `primitives.h`) |
| `parlay/thread_specific.h` | `ThreadSpecific<T>`, `my_thread_id`, `num_thread_ids` (not included by `primitives.h`) |
| `parlay/alloc.h` | `allocator<T>`, `type_allocator<T>`, `p_malloc`, `p_free` |
| `parlay/utilities.h` | `write_min`, `write_max`, `write_add`, `hash64`, `padded`, `log2_up`, `assign_uninitialized`... |
| `parlay/type_traits.h`, `parlay/relocation.h`, `parlay/range.h`, `parlay/slice.h` | traits, relocation, range concepts, `slice` |
| `parlay/portability.h` | `PARLAY_INLINE`, `PARLAY_PREFETCH`, `PARLAY_PACKED`, ... macros |

There is no `docs/` directory at this commit. The ParlayLib README points to
the online docs at `https://cmuparlay.github.io/parlaylib/`. This file was
written from the headers and does not depend on the online docs.

Notation used in the tables:

- **RA range**: any random-access range: `sequence`, `std::vector`, `slice`,
  C array, `delayed_sequence`, `WorkerSpecific`... Almost every `parlay::`
  algorithm `static_assert`s that its input is an RA range. Delayed sequences
  from `delayed_tabulate` / `delayed_map` / `iota` / `delayed::zip` (when all
  inputs are RA) are RA ranges and work everywhere.
- **Block-iterable (BI)**: the result of `delayed::filter`, `delayed::filter_op`
  / `map_maybe` view, `delayed::scan`, `delayed::flatten`. These are *not* RA.
  Only `parlay::delayed::*` operations accept them.
- **W / S**: work / span. Where the implementation differs from the textbook
  bound, the table says so. "Blocked" means: split into blocks of about 1024
  elements, process each block serially, combine the block results.
- **Out**: whether the function allocates and returns a new `sequence`, or
  works in place.
- Unless a row says otherwise, functions take `R&& r` (any RA range, lvalue or
  rvalue), do not modify their input, and return `parlay::sequence<...>`.
- "verified" means we compiled and ran a check (see section 22). "(not
  verified)" means we only read the code or could not test it.

---

## 2. Sequences, slices and ranges

### 2.1 `parlay::sequence<T, Alloc = parlay::allocator<T>, EnableSSO = is_same<T,char>>`

A `std::vector`-like container. `iterator` is `T*`, so `data()` and pointer
arithmetic work. `sizeof(sequence<T>) == 16` (verified). The maximum size is
2^48 - 1. The type is marked trivially relocatable, so a
`sequence<sequence<T>>` reallocates by `memcpy`.

**Constructors and factories** (all bulk operations run in parallel; verified
on 24 workers for `sequence(n)`, `sequence(n, x)` and the copy constructor):

| Signature | Semantics | Notes |
|---|---|---|
| `sequence()` | empty | Touches the scheduler (`num_workers()`), so the first sequence constructed starts the worker threads, even a global or static one. |
| `explicit sequence(size_t n)` | `n` value-initialized elements (zero for scalars, verified) | `parallel_for`. Use `uninitialized` to skip zeroing. |
| `sequence(size_t n, const T& x)` | `n` copies of `x` | `parallel_for` |
| `sequence(It first, It last)` | copy a range | parallel if `It` is random access, else serial |
| `sequence(std::initializer_list<T>)` | | |
| `static sequence::uninitialized(size_t n)` | size `n`, elements **not constructed** | O(1) work. Each slot must be constructed with `assign_uninitialized` / placement new before it is read, assigned with `=`, or destroyed. The destructor runs on all `n` slots. |
| `static sequence::from_function(size_t n, F f, size_t granularity = 0)` | `f(0..n-1)` constructed in place | Same as `tabulate`. |
| copy / move ctor, `operator=` | copy is parallel, move is O(1) | `operator=` takes its argument by value and swaps |

**Members** (beyond the usual `size`, `empty`, `data`, `begin/end`,
`rbegin/rend`, `front`, `back`, `operator[]` (unchecked), `swap`):

| Member | Semantics | Cost / notes |
|---|---|---|
| `at(i)` | bounds-checked access | throws `std::out_of_range` (verified) |
| `push_back(x)`, `emplace_back(args...)` | append one element | Amortized O(1). Capacity grows to `max(needed, 2.5 * old)`; observed capacities 1, 2, 5, 12, 30, 75, 187, 467 (verified). Not thread-safe. |
| `append(n, x)`, `append(first, last)`, `append(range)` | append in bulk | parallel copy for RA input |
| `append(sequence&& r)` | move-append by relocation | Steals `r`'s buffer if `*this` is empty and has small enough capacity. `r` ends up empty. |
| `insert(p, ...)`, `emplace(p, ...)`, `erase(p)`, `erase(p, q)` | positional edits | O(size - position): pops the tail, edits, re-appends |
| `pop_back()` | | |
| `pop_tail(iterator p)`, `pop_tail(size_t len)` | remove the suffix and return it as a new sequence | relocation (memcpy for trivially relocatable `T`) |
| `resize(n, v = T())` | grow (parallel fill) or shrink (parallel destroy) | Shrinking keeps the capacity (verified). |
| `reserve(n)` | capacity becomes at least `n` (exactly `n` from empty, verified) | |
| `clear()` | destroy all elements **and free the buffer** | Capacity becomes 0 (verified), unlike `std::vector::clear`. |
| `capacity()` | | |
| `assign(...)` | replace contents | |
| `head(len)`, `head(it)`, `tail(len)`, `tail(it)`, `cut(s, e)` | non-owning `slice` views | O(1). They dangle if the sequence reallocates or dies. |
| `subseq(s, e)`, `substr(pos[, count])` | owning copy of a subrange | O(e - s), parallel |
| `to_vector()` | copy into `std::vector<T>` | |
| `==`, `!=` | element-wise | parallel with early exit |
| `operator<` (free function) | lexicographic | parallel if `a.size() > 1000` |
| `clear_relocated(seq)` (friend) | free the buffer *without* running destructors | Only after you have relocated the elements out. |
| `std::hash<parlay::sequence<T>>` | specialization provided | serial |

**Variants**

| Type | Meaning |
|---|---|
| `parlay::short_sequence<T>` | `sequence<T, Alloc, true>`: small-size optimization for trivial `T`. Holds up to `15 / sizeof(T)` elements inline (3 for `int`, verified). |
| `parlay::chars` | `sequence<char, ..., true>`: SSO with 15 inline chars. Capacity 15 when empty; the 16th `push_back` moves to the heap (capacity 37) (verified). Used by tokens and I/O. |

### 2.2 Conversions

| Signature | Semantics | Notes |
|---|---|---|
| `to_sequence(r)` / `to_sequence<T, Alloc = default>(r)` | copy any range into a `sequence` | Parallel for RA ranges. Evaluates a delayed sequence exactly once per element (verified). `static_assert`s on BI ranges: use `delayed::to_sequence` for those (verified). |
| `to_short_sequence(r)` / `to_short_sequence<T>(r)` | same, into a `short_sequence` | |

### 2.3 Slices and ranges (`slice.h`, `range.h`)

| Item | Semantics |
|---|---|
| `slice<It, S>` | Non-owning `[begin, end)` view over random-access iterators. `operator[]`, `size()`, `cut(s, e)`, `begin()`, `end()`. `==` compares the iterators, not the contents. |
| `make_slice(r)`, `make_slice(it, end)` | build a slice |
| `parlay::size(r)` | size of any range: bounded array, `.size()` member, ADL `size()`, or `end - begin` |
| `range_value_type_t<R>`, `range_reference_type_t<R>`, `range_iterator_type_t<R>`, `range_sentinel_type_t<R>`, `range_difference_type_t<R>` | range traits |
| `iterator_value_type_t<It>`, `iterator_reference_type_t<It>`, `iterator_category_t<It>`, `iterator_difference_type_t<It>` | iterator traits |
| `is_random_access_range_v<R>`, `is_contiguous_range_v`, `is_forward_range_v`, `is_input_range_v`, `is_bidirectional_range_v`, `is_output_range_v`, `is_range_v`, `is_common_range_v`, `is_block_iterable_range_v<R>` | C++17 "concept" traits |
| `is_random_access_iterator_v`, `is_contiguous_iterator_v`, `is_forward_iterator_v`, `is_input_iterator_v`, ..., `is_sentinel_for_v` | iterator concept traits |

---

## 3. Delayed (lazy) sequences

A delayed sequence computes element `i` on every access. It allocates nothing
until you materialize it, so `reduce(delayed_map(s, f))` is a fused map-reduce
with no temporary array. Every read calls the function again: two `reduce`s
over the same delayed sequence call it `2n` times (verified).

### 3.1 Random-access delayed sequences (`delayed_sequence.h`, `primitives.h`)

| Signature | Semantics | Notes |
|---|---|---|
| `delayed_tabulate(n, f)`, `delayed_tabulate<T>(n, f)`, `delayed_tabulate<T, V>(n, f)` | lazy `f(0..n-1)`; `T` = reference type, `V` = value type | RA. Stores `f` by value. `f` must be callable as `const`. |
| `delayed_seq<T>(n, f)` | same as `delayed_tabulate<T>` | |
| `delayed_map(r, f)` | lazy `f(r[i])` | If `r` is an lvalue it **stores a reference** (keep `r` alive). If `r` is an rvalue it **moves `r` in** and owns it (verified). |
| `iota<I>(n)` (also `delayed::iota`) | lazy `0, 1, ..., n-1` of type `I` | RA |
| `delayed_sequence<T,V,F>::constant(n, value)` | lazy constant sequence | static member |
| `dseq`, `dmap` | old names of `delayed_tabulate`, `delayed_map` | deprecated in comments |

A `delayed_sequence` has `operator[]`, `at`, `front`, `back`, `size`, `empty`,
and random-access iterators. **Its iterators hold a pointer to the
`delayed_sequence` object**, so `delayed_tabulate(...).begin()` on a temporary
dangles (code reading).

### 3.2 `parlay::delayed` namespace (`delayed.h`, `internal/delayed/*`)

These accept RA ranges and BI ranges. If the input is RA and the operation can
keep random access (`map`, `zip`, `tabulate`, `iota`, `enumerate`,
`zip_with`, `*_view`), the result is an RA `delayed_sequence`. Otherwise the
result is BI, with blocks of 2000 elements.

| Function | Result | Semantics / cost |
|---|---|---|
| `delayed::tabulate(n, f)` | RA | same as `delayed_tabulate` |
| `delayed::iota(n)` | RA | |
| `delayed::map(r, f)` | RA if `r` is RA, else BI | lazy map |
| `delayed::zip(r1, r2, ...)` | RA if all inputs are RA | Elements are `std::tuple` of the inputs' *reference* types. Length is the **minimum** of the inputs (verified). |
| `delayed::zip_with(f, r1, r2, ...)` | RA / BI | `map(zip(...), apply f)` |
| `delayed::enumerate(r)` | RA / BI | tuples `(index, r[i])` |
| `delayed::elements_view<N>(r)`, `keys_view(r)`, `values_view(r)` | RA / BI | lazy projection of the N-th / first / second tuple element |
| `delayed::filter(r, pred)` | BI | **Eager**: the constructor evaluates `pred` once per element and stores an iterator per kept element (block-wise). Reading the result does not call `pred` again (verified). W O(n). |
| `delayed::filter_op(r, f)` / `delayed::map_maybe(r, f)` | BI | `f` returns `std::optional<T>`; keeps the engaged values (eager, stores the values) |
| `delayed::scan(r)` / `scan(r, monoid)` / `scan<T>(r, f, identity)` | `pair<BI view, total>` | Exclusive scan. Computes block sums eagerly (O(n/2000) memory), then recomputes within a block while you read: `r` is read twice and no O(n) array is allocated. |
| `delayed::scan_inclusive(...)` | BI | inclusive variant; returns the view only |
| `delayed::flatten(r)` | BI | Lazy concatenation of a range of ranges. If the inner ranges are temporaries (prvalues), it copies them into an owned sequence first. |
| `delayed::to_sequence(r)` / `to_sequence<T, Alloc>(r)` | `sequence` | Materialize, in parallel over blocks. Works on RA and BI. |
| `delayed::reduce(r)` / `reduce(r, monoid)` / `reduce(r, f, identity)` | value | The 3-argument form takes a plain binary function plus identity (no monoid object needed). The result type is the identity's type. |
| `delayed::for_each(r, f)`, `delayed::apply(r, f)` | void | parallel over elements (RA) or blocks (BI) |

Plain `parlay::` algorithms (`reduce`, `filter`, `sort`, `to_sequence`...)
reject BI ranges at compile time (verified): materialize first with
`delayed::to_sequence`, or use the `delayed::` versions.

---

## 4. Parallel loops and fork-join

All in `parallel.h`, using the built-in work-stealing scheduler unless another
backend macro is set (section 15).

| Signature | Semantics | Notes |
|---|---|---|
| `parallel_for(size_t start, size_t end, F f, long granularity = 0, bool conservative = false)` | run `f(i)` for `i` in `[start, end)` in parallel | `f` takes `size_t`. Splits recursively, at 9/16 of the range rather than the middle. See the granularity rules below. |
| `par_do(L left, R right, bool conservative = false)` | run `left()` and `right()`, possibly in parallel; returns when both are done | The calling thread runs `left`; `right` can be stolen. |
| `parallel_do(left, right, conservative)` | alias of `par_do` | |
| `par_do_if(bool do_parallel, left, right, cons = false)` | `par_do` if true, else run left then right serially | useful for granularity cut-offs |
| `par_do3(left, mid, right)`, `par_do3_if(cond, l, m, r)` | three-way fork | |
| `blocked_for(size_t start, size_t end, size_t block_size, F f, bool conservative = false)` | `f(block_index, block_start, block_end)` for each block | Blocks run in parallel (`parallel_for` with automatic granularity over blocks); each block is your serial loop. Verified: 10 blocks for `(0, 10000, 1024)`. |
| `num_workers()` | number of workers in the current scheduler | 24 on the dev machine by default; `PARLAY_NUM_THREADS` overrides it |
| `worker_id()` | id of the calling worker, in `[0, num_workers())` | |
| `execute_with_scheduler(unsigned p, F f)` | run `f()` inside a fresh private scheduler with `p` workers, then destroy it | Expensive (spawns threads). Verified: `num_workers()` is 3 inside `execute_with_scheduler(3, ...)` and back to 24 after. |

**Granularity rules (`scheduler.h`, `parallel.h`)**

- `end - start == 1`: `f(start)` is called directly.
- `end - start <= granularity`: plain serial loop on the calling thread
  (verified: one worker used for `parallel_for(0, 1000, f, 1000)`).
- `granularity == 0` (the default): **automatic**. The calling thread first
  runs iterations `start, start+1, ...` *serially*, in batches of 1, 2, 4, 8,
  ..., timing each batch, until one batch takes at least 1 microsecond. The
  remaining range is then split down to chunks of
  `max(done, (end - start) / (128 * num_workers))` iterations. With a cheap
  body over 10^6 iterations, the first 528 iterations ran in order on the
  calling worker (verified). Consequences:
  - The first iterations are a timing sample. If they are much cheaper than
    the rest (skewed degrees, a sorted input), the chunks come out too large
    and the load is unbalanced. If they are much more expensive, nothing is
    parallel until they finish.
  - Side effects in the first iterations happen serially, before any other
    iteration.
  - For loops whose iterations do very different amounts of work (one
    iteration per frontier vertex with an inner edge loop), pass an explicit
    granularity, often `1`, or use `blocked_for`.
- `conservative = true`: a thread waiting at a join busy-yields instead of
  stealing other work. Use it only when the forked code takes a lock that is
  also held around the join; otherwise a stolen task can deadlock on that lock.
- **Nesting depth limit**: each worker's deque holds 1000 entries. Nested
  `par_do` deeper than about 1000 on one worker aborts with
  `internal error: scheduler queue overflow` (verified: depth 900 ran, depth
  1100 aborted). `parallel_for` nests only O(log n) deep, so this matters only
  for recursive forking, for example recursion along a long path.

Cost model: a fork costs on the order of a few hundred nanoseconds or less
(not verified; not measured). Keep leaves at about 1 microsecond of work or
more.

---

## 5. Map, tabulate, copy, for_each

| Signature | Semantics | W / S | Notes |
|---|---|---|---|
| `tabulate(n, f, granularity = 0)` / `tabulate<T>(n, f, g)` | `sequence` of `f(0..n-1)` | O(n) / O(log n) plus `f` | `T` is deduced from `f`, or given explicitly (the result of `f` must convert to `T`). `f` must not return void or an array. |
| `map(r, f, granularity = 0)` | `sequence` of `f(r[i])` | O(n) / O(log n) | Eager. For lazy, use `delayed_map`. |
| `copy(in, out)` | `out[i] = in[i]` | O(n) / O(log n) | `out` must already hold initialized elements and be at least as long. Uses assignment, not construction. |
| `for_each(r, f)` | `f(r[i])` for all `i`, in parallel | O(n) / O(log n) | |
| `reverse(r)` | new reversed sequence | | |
| `reverse_inplace(r)` | in place, parallel swaps | | |
| `rotate(r, t)` | new sequence, `result[i] = r[(i + t) % n]` | | Takes `const R&`. `t` must be `<= n`. |

---

## 6. Reductions, scans and monoids

### 6.1 Monoids (`monoid.h`)

A monoid is an object with a member `identity` of type `T` and a `const`
`operator()(T, T) -> T` that must be associative. It need **not** be
commutative: `reduce` and `scan` combine in index order (verified with string
concatenation).

| Type / function | Identity | Notes |
|---|---|---|
| `plus<T>()` | `T(0)` | `plus<T>(id)` sets another identity (true for all the built-ins below) |
| `multiplies<T>` | 1 | |
| `logical_and<T>`, `logical_or<T>` | `true` / `false` | |
| `bit_and<T>`, `bit_or<T>`, `bit_xor<T>` | `~0` / `0` / `0` | |
| `minimum<T>`, `maximum<T>` | `numeric_limits<T>::max()` / `lowest()` | |
| `binary_op(f, identity)` / `make_monoid(f, identity)` | `identity` | Wraps a lambda into a monoid. **`reduce` and `scan` do not accept a bare lambda** (compile error, verified). |
| `monoid<F, T>` | | the class behind `binary_op` |
| `is_monoid_v<M>`, `is_monoid_for_v<M, T>`, `monoid_value_type_t<M>` | | traits |

Legacy monoids (with member type `T`, member `identity`, member `f`) still work
with `reduce` and `scan`: `addm<T>`, `maxm<T>`, `minm<T>`, `xorm<T>`,
`minmaxm<T>` (pair of min and max), `maxm<pair>`, `minm<pair>`. Also
`pair_monoid(m1, m2)` and `array_monoid<M, n>(m)`, which take *legacy* monoids
(verified: `reduce` with `pair_monoid(addm<int>(), maxm<int>())`).
`legacy_monoid_adapter` and `is_legacy_monoid_v` exist for the conversion.
Newer functions (`reduce_by_key`, `reduce_by_index`) accept only new-style
monoids.

### 6.2 Reduce

| Signature | Semantics | W / S | Notes |
|---|---|---|---|
| `reduce(r)` | sum with `plus<range_value_type_t<R>>` | O(n) / implementation O(sqrt n) | **The result type is the element type**: `reduce` over a `bool` sequence returns `bool` (true, not a count), and over `unsigned char` it wraps (1000 ones gave 232). Verified. Map to a wider type first. |
| `reduce(r, monoid)` | fold with a monoid | same | Blocks of `max(1024, 4 * ceil(sqrt n))` reduced serially, then the block sums are reduced recursively. Empty input returns `identity` (verified). Allocates only the block sums. |
| `delayed::reduce(r, f, identity)` | fold with a plain function | same | Also accepts BI ranges. |

Fusion idiom: `parlay::reduce(parlay::delayed_map(s, f), m)` allocates nothing
of size n.

### 6.3 Scan

| Signature | Returns | Notes |
|---|---|---|
| `scan(r)`, `scan(r, monoid)` | `std::pair<sequence<T>, T>`: exclusive prefix sums and the total | `scan(sequence<T>&&, m)` reuses the input buffer when `T` matches the monoid type. The first output element is `identity` (for `maximum<int>` that is `INT_MIN`, verified). |
| `scan_inclusive(r[, monoid])` | `sequence<T>` only | |
| `scan_inplace(r[, monoid])` | total; `r` becomes the exclusive scan | `r` must be a mutable RA range |
| `scan_inclusive_inplace(r[, monoid])` | total; `r` becomes the inclusive scan | |
| `delayed::scan(...)`, `delayed::scan_inclusive(...)` | lazy versions | section 3.2 |

Cost (code reading): blocks of 1024 elements. Phase 1 reduces each block in
parallel. The block sums are then scanned **serially**. Phase 2 rescans each
block in parallel. So the input is read twice, W is O(n) and S is
O(n/1024 + 1024), not O(log n). This is fast in practice for n up to about
10^9. A monoid result type wider than the input type is allowed (for example,
summing `uint32_t` degrees into `uint64_t` offsets with `binary_op`).

### 6.4 Example: argmin with a custom monoid

```cpp
using P = std::pair<int, size_t>;                       // (value, index)
auto idx = parlay::delayed_tabulate(a.size(), [&](size_t i) { return P(a[i], i); });
P best = parlay::reduce(idx, parlay::binary_op(
    [](P x, P y) { return y.first < x.first ? y : x; },  // keeps the first minimum
    P(std::numeric_limits<int>::max(), 0)));
```

(For the position alone, `parlay::min_element(a)` does the same job.)

---

## 7. Filtering and packing

All of these preserve the input order (stable).

| Signature | Semantics | Out | Notes |
|---|---|---|---|
| `filter(r, pred)` | elements with `pred(x)` true | new `sequence<value_type>` | Calls `pred` **exactly once** per element (verified), but allocates a temporary `bool` array of size n plus the output. W O(n), blocked. |
| `filter_into_uninitialized(in, out, pred)` | writes the kept elements to `out[0..m)`, returns `m` | caller's buffer | `out` must have room for `m` elements (not n; verified with `out` sized exactly `m`). Elements are *constructed* in `out` (placement new): `out` must be uninitialized memory, or `T` trivially copyable. Saves only the output allocation: it still allocates a zero-filled `bool` flag array of size n plus block sums on every call (`filter_out`, `internal/sequence_ops.h`). |
| `pack(r, flags)` | `r[i]` where `flags[i]` is true | new sequence | `flags` is any RA range convertible to bool. **Reads each flag twice** (a counting pass, then a writing pass): with a delayed flag sequence the predicate runs 2n times (verified). No n-sized temporary. |
| `pack_into_uninitialized(in, flags, out)` | like `pack`, into `out`; returns the count | caller's buffer | Same rules for `out` as `filter_into_uninitialized`. Over flags you already keep, it allocates only the block sums (no O(n) temporary). Reads each flag twice. |
| `pack_index(flags)` / `pack_index<Idx>(flags)` | indices `i` with `flags[i]` true | `sequence<size_t>` or `sequence<Idx>` | Use `pack_index<VertexId>` to get 4-byte ids (verified). Same double read as `pack`. |
| `map_maybe(r, f)` | `f` returns `std::optional<U>`; keeps the engaged values | `sequence<U>` | Calls `f` once per element (verified). Filter and map in one pass. |
| `remove_if(r, pred)` | elements with `pred` false | new sequence | Implemented with `pack` over delayed flags, so `pred` runs 2n times (verified). |
| `remove(r, value)` | elements not equal to `value` | new sequence | |
| `unique(r[, eq])` | drops each element equal to its predecessor (like `std::unique`; only adjacent duplicates) | new sequence | `pack`-based: `eq` runs twice per element |
| `filter_into`, `pack_into` | deprecated names of the `_uninitialized` versions | | `[[deprecated]]` |

Choosing:

- The predicate is expensive, or reading it twice is wrong: use `filter` or
  `map_maybe`.
- The flags are already stored in an array: use `pack` / `pack_index`.
- You want minimal allocation per round: `pack_into_uninitialized` over a flag
  array you already keep, into a reused buffer (only the block sums are
  allocated). `filter_into_uninitialized` still allocates an n-byte flag array
  per call. Measured at n = 10^6 `uint32_t`, 10% kept, counting `operator new`
  under `PARLAY_USE_STD_ALLOC` (verified): `filter_into_uninitialized` 2
  allocations / 1.0 MB, `filter` 3 / 1.4 MB, `pack` over stored flags
  2 / 0.4 MB, `pack_into_uninitialized` over stored flags 1 / 7.8 KB.
- There is no public partition, three-way split or `nth_element` (they are
  TODOs in `primitives.h`). `internal::split_two` exists (section 19).

---

## 8. Searching, counting and predicates

| Signature | Returns | Notes |
|---|---|---|
| `find_if(r, pred)`, `find(r, value)`, `find_if_not(r, pred)` | iterator (or `end`) | **Early exit**: the first 1000 elements are checked serially, then blocks of doubling size in parallel. Verified: match at index 5 made 6 calls; match at 50000 made 63000 calls; no match made n calls. Returns the first match. |
| `find_first_of(r1, r2[, pred])` | iterator into `r1` | O(\|r1\| * \|r2\|) work |
| `search(r1, r2[, pred])`, `find_end(r1, r2[, pred])` | iterator to the first / last occurrence of subsequence `r2` | Brute force, O(\|r1\| * \|r2\|). `search` checks lengths and is safe. **`find_end` is undefined behavior when the pattern is at least 2 longer than the range**: it computes `n1 - n2 + 1` in `size_t`, which wraps (`primitives.h:705`), and reads out of bounds. `find_end({1,2}, {1,2,3,4})` segfaulted at `-O2`, and ASan reports a heap-buffer-overflow at `primitives.h:708` (verified). A pattern exactly 1 longer happens to work. Check the lengths yourself. |
| `adjacent_find(r[, pred])` | iterator to the first `i` with `pred(r[i], r[i+1])` | **Undefined behavior on an empty range**: `size - 1` wraps in `size_t` and the search reads out of bounds. It segfaulted on an empty `parlay::sequence` and on an empty `std::vector` in our runs; an independent review saw it silently skip the code after the call on an empty `std::vector` at `-O2` (verified). Check `empty()` first. Size 1 is fine. |
| `mismatch(r1, r2[, pred])` | pair of iterators | early exit |
| `equal(r1, r2[, pred])` | bool | different sizes return false (not a precondition); early exit |
| `lexicographical_compare(r1, r2[, less])` | bool | early exit |
| `count(r, value)`, `count_if(r, pred)` | `size_t` | fused, no allocation of size n |
| `all_of`, `any_of`, `none_of(r, pred)` | bool | Implemented with `count_if`: **no short-circuit**, always n calls (verified). Use `find_if` when an early exit matters. |
| `min_element(r[, comp])`, `max_element(r[, comp])` | iterator | Ties: the first one (verified). Empty: returns `begin`. |
| `minmax_element(r[, comp])` | pair of iterators | |
| `is_sorted(r, comp)` | bool | The one-argument forms of `is_sorted` and `is_sorted_until` `static_assert` that **the range type itself** has `operator<` (a bug, `primitives.h:909` and `:925`). So they compile only for `sequence` and `std::vector`, and fail for a `slice` or a delayed sequence (verified). Pass `std::less<>()` explicitly. |
| `is_sorted_until(r[, comp])` | iterator | same one-argument restriction; the one-argument form also takes only an lvalue `R&` |
| `is_partitioned(r, pred)` | bool | |
| `kth_smallest(r, k[, less])` | **iterator** to the k-th smallest (0-based) | expected O(n), sample-based; `k < n` is asserted |
| `kth_smallest_copy(r, k[, less])` | **value** | |

There is no public parallel `lower_bound` or `binary_search`. Use
`std::lower_bound` (serial, O(log n)) on sorted data.

---

## 9. Sorting and merging

| Signature | Stable | Out | Requirements / notes |
|---|---|---|---|
| `sort(r[, comp])` | **no** (verified unstable at n = 1000, 1e5 and 2e6) | new sequence (`[[nodiscard]]`) | Comparison sample sort. W O(n log n). Serial base case below 16384 elements. |
| `stable_sort(r[, comp])` | yes (verified) | new sequence | same algorithm, stable mode |
| `sort_inplace(r[, comp])` | **no** (verified) | in place | `r` mutable RA, elements swappable |
| `stable_sort_inplace(r[, comp])` | yes (verified) | in place | merge sort |
| `integer_sort(r)` | yes | new sequence | element type must be an **unsigned integer** (`static_assert`, verified for `int`) |
| `integer_sort(r, key)` | yes (verified) | new sequence | `key(x)` must return an unsigned integer. First does a max-reduce over the keys to find the bit width. Then a top-down (MSD) radix sort: each recursive level splits on 8 bits, and once the remaining key bits are at most `base_bits` (between 8 and 13, chosen from the input size in bytes against a 1 MB-per-thread cache estimate) the rest is one parallel counting-sort pass (`internal/integer_sort.h`, around lines 200-250). Subproblems smaller than `PARLAY_INTEGER_SORT_BASE_CASE_SIZE` use a serial LSD radix sort; that is 2^17 = 131072 elements in normal builds, and 128 only when the macro `DEBUG` is defined. W O(n * bits / 8). Fastest for vertex ids. |
| `integer_sort_inplace(r[, key])` | yes (verified) | in place (uses an n-sized temporary) | |
| `stable_integer_sort(r, key)`, `stable_integer_sort_inplace(r, key)` | yes | | identical code to `integer_sort` / `integer_sort_inplace` |
| `counting_sort(r, num_buckets[, key])` | yes (verified) | `pair<sequence<T>, sequence<size_t>>`: sorted data and bucket offsets of **length `num_buckets + 1`** (verified: `0 1 3 3 5` for 4 buckets) | Keys are unsigned and must be `< num_buckets` (not checked in release builds). Best for a small number of buckets. W O(n + num_buckets * blocks). |
| `counting_sort_inplace(r, num_buckets[, key])` | yes (verified) | in place; returns the offsets | |
| `counting_sort_by_keys(pairs, num_buckets)` | yes | `pair<sequence<value>, offsets>`: the values sorted by key | **Does not compile on a `sequence<pair<K,V>>`**: it applies `std::tuple_element` to a reference type. It works on a range whose elements are pairs *by value*, such as a `delayed_tabulate` returning pairs (verified both). |
| `merge(r1, r2[, less])` | yes: for equal keys, `r1`'s elements come first (verified) | new sequence | both inputs sorted; same value type |
| `rank(r[, less])` / `rank<SizeT>(r[, less])` | | `sequence` of ranks: `rank[i]` = position of `r[i]` in stable sorted order | via `stable_sort_inplace` of indices (verified `50 10 40 20 30` gives `4 0 3 1 2`) |

Every sort accepts any RA range, including `std::vector` and delayed sequences
(verified), and returns a `sequence` of the value type.

---

## 10. Grouping, histograms and deduplication

Two families. The **sparse** functions (hash-based, keys of any hashable type)
return results in an **arbitrary, hash-dependent order**. The **index**
functions (keys are integers in `[0, num_buckets)`) return dense arrays indexed
by key.

| Signature | Returns | Notes |
|---|---|---|
| `group_by_key(pairs[, hash, equal])` | `sequence<pair<K, sequence<V>>>` | Arbitrary key order. Values within a group came out in input order in our tests (n = 6, n = 2e6 with 1000 keys, n = 2e6 with 3 heavy keys); this follows from the stable bucketing in the code but is not documented. |
| `group_by_key_ordered(pairs[, less])` | same, keys ascending | stable sort (integer sort when `K` is unsigned integral and the pair is at most 16 bytes); values in input order |
| `reduce_by_key(pairs[, monoid = plus<V>, hash, equal])` | `sequence<pair<K, V>>` | Combine the values of equal keys. New-style monoids only (`parlay::maximum<int>()` verified). |
| `histogram_by_key<SumT = size_t>(keys[, hash, equal])` | `sequence<pair<K, SumT>>` | counts per distinct key (verified). `histogram_by_key<unsigned>` gives 4-byte counts. |
| `remove_duplicates(r[, hash, equal])` | `sequence<T>`, one copy of each value | **arbitrary order** (verified, e.g. `11 2 7`) |
| `remove_duplicates_ordered(r[, less])` | sorted, distinct | `stable_sort` plus `unique`; O(n log n) |
| `remove_duplicate_integers(r, max_value)` | sorted distinct integers | values must be `< max_value`. W O(n + max_value): fine when the range is about as large as `max_value`, wasteful for a small frontier over a large id space. |
| `histogram_by_index(r, num_buckets)` | `sequence<C>` of length `num_buckets`, where **`C` is the type of the `num_buckets` argument** | Passing `12u` gives `unsigned` counts and passing a plain `2` gives `int` counts (verified). Keys must be `< num_buckets`. `r` needs a `.size()` member (delayed sequences have one). |
| `reduce_by_index(pairs, num_buckets[, monoid])` | `sequence<V>` of length `num_buckets`; empty buckets hold `identity` | verified (`0 15 0 1`) |
| `group_by_index(pairs, num_buckets)` | `sequence<sequence<V>>` of length `num_buckets` | values in input order (verified on a small case) |

`count_by_key` does **not** exist; use `histogram_by_key`.

Notes:

- The sparse functions have an overload for an **rvalue `sequence`**: it
  relocates the elements out and leaves the argument **empty** (verified:
  `histogram_by_key(std::move(s))` leaves `s.size() == 0`). Lvalue inputs are
  not modified.
- Index functions with few buckets (code reading): `collect_reduce` sends
  `num_buckets <= 4 * num_blocks` (about 16 or more, depending on n) and
  inputs under 8192 elements to `collect_reduce_few`. That path gives each
  block (up to `4 * num_workers` blocks) its own dense array of `num_buckets`
  results and merges them with a `tabulate` over the buckets
  (`internal/collect_reduce.h:48-77`, and the dispatch at line 179). It runs
  serially when n < 8192 or there is only one block. In particular,
  `histogram_by_index` with a large `num_buckets` and a small n runs serially
  and still allocates and touches all `num_buckets` slots: O(n + num_buckets).
- Costs (code reading): below 10000 elements (sparse) or 8192 elements
  (index), they run serially. Above that, a hash-based counting sort into
  cache-sized buckets, with keys that appear often in a sample getting their
  own bucket, followed by per-bucket serial hashing. Expected W O(n) for the
  sparse functions and O(n + num_buckets) for the index functions.
- `hash` defaults to `parlay::hash<K>`. For integer keys that is a
  multiplication by an odd constant (section 18). Pairs and `std::array` are
  supported.

---

## 11. Restructuring: flatten, zip, append, tokens, split

| Signature | Semantics | Notes |
|---|---|---|
| `flatten(r)` | concatenate a range of ranges into one `sequence` | Computes sizes, scans them, copies in parallel (nested `parallel_for` over the inner ranges). Works on `WorkerSpecific<std::vector<T>>` (verified). If the elements of `r` are temporaries (prvalues), it materializes `r` first. |
| `flatten(sequence<sequence<T>>&& r)` | same, by relocation | **Consumes `r`** (verified: left empty). Cheapest form. |
| `zip(r1, r2, ...)` | `sequence<std::tuple<values...>>`, length = the minimum | materialized; `delayed::zip` is the lazy form |
| `append(r1, r2)` | new sequence `r1 ++ r2`, with `r1`'s value type | requires `.size()` members (works with `std::vector` and `iota`) |
| `tokens(r[, is_space])` | `sequence<chars>`: maximal runs of non-space characters | default `is_space` is `std::isspace`. Verified. |
| `map_tokens(r, f[, is_space])` | `f(slice)` for each token; returns the results, or nothing if `f` returns void | no per-token allocation |
| `split_at(r, flags)` | `sequence<sequence<T>>` (`sequence<chars>` for char input) | Pieces end **after** each flagged element, so the delimiter stays at the end of its piece. Result length = number of true flags + 1. `"a,bb,,c"` gave `[a,] [bb,] [,] [c]` (verified). |
| `map_split_at(r, flags, f)` | `f(slice)` per piece | |
| `is_whitespace(c)` | `std::isspace` | |

---

## 12. Random numbers and permutations

| Item | Semantics | Notes |
|---|---|---|
| `random_generator(seed = 0)` | Deterministic engine (hash-based), usable with `<random>` distributions. `gen[i]` returns a new generator derived from the state and `i`: the parallel pattern is `auto r = gen[i]; dis(r);` inside `tabulate`. | Not thread-safe; each thread uses its own copy. `seed(v)` resets it. |
| `random(seed = 0)` | Stateless counter-based source: `ith_rand(i)` / `operator[](i)`, `fork(i)`, `next()`, `rand()`, `max()` | Cheap per-index randomness: `r[i]` |
| `random_shuffle(r, random rnd = random())` | shuffled copy | **Deterministic with the default seed** (verified). W O(n). |
| `random_permutation<I>(n, random rnd = random())` | random permutation of `0..n-1` | same seed caveat (verified: identical across calls; different with `random(7)`) |
| `hash64(x)`, `hash64_2(x)`, `hash32(x)`, `hash32_2(x)`, `hash32_3(x)` | integer mixers (`utilities.h`) | handy for per-index pseudo-random choices without a generator |

The comments in `random.h` say these are good enough for randomized algorithms
but not for anything that needs high-quality randomness.

---

## 13. Hash table

`parlay/hash_table.h` (include it explicitly): `hashtable<HASH>`, a fixed-size,
phase-concurrent table with linear probing (Shun and Blelloch, SPAA 2014).

| Member | Semantics |
|---|---|
| `hashtable(size_t size, HASH h, double load = 1.5)` | Allocates `100 + load * size` slots (`load` is the third argument, default 1.5), filled with `h.empty()`. **No resizing**: going over the capacity can loop forever (per the code comment). |
| `insert(e)` | insert; returns false if an equal key is present and `replaceQ` is false |
| `update(e)` | insert, or combine with `HASH::update` |
| `deleteVal(k)` | delete |
| `find(k)` | the element, or `empty` |
| `findIndex(k)` | slot index, or `size_t(-1)` |
| `entries()` | `sequence<eType>` of the stored elements (filter over the slots) |
| `count()`, `get_index()` | **do not compile at this commit** (they pass the legacy monoid `addm` to an internal function that requires a new-style monoid; verified) |
| `print()` | debugging dump |

Inserts may run concurrently with each other. Finds may run concurrently with
each other. Deletes may run concurrently with each other. The three kinds must
not overlap in time ("phase-concurrent"). The table reads slots without atomics
(a data race that TSan would report; code reading).

`hash_numeric<T>` is the provided `HASH` for integers: `empty()` is `-1` (so
`-1`, or the maximum value for unsigned `T`, cannot be stored), the hash is
`hash64`, and `cas` is done by `reinterpret_cast` to `std::atomic<T>`. Verified:
inserting `i % 250` for 500 values from a `parallel_for` gave 250 entries,
`find(7) == 7` and `find(9999) == -1`.

A custom `HASH` needs: types `eType` and `kType`, `empty()`, `getKey(e)`,
`hash(k)`, `cmp(k1, k2)` (returning -1, 0 or 1), `replaceQ(new, old)`,
`update(old, new)` and `cas(eType*, old, new)`.

---

## 14. Concurrency utilities

### 14.1 Atomic helpers (`utilities.h`)

All take a `std::atomic<T>*`. There is no overload for plain `T*`.

| Signature | Semantics |
|---|---|
| `bool write_min(std::atomic<T>* a, T b, Less less)` | CAS loop: store `b` if `less(b, *a)`. Returns true if this call stored (verified: `true`, then `false` for a larger value). Reads first, so a losing call costs no CAS. |
| `bool write_max(std::atomic<T>* a, T b, Less less)` | same, for the maximum |
| `void write_add(std::atomic<T>* a, EV b)` | CAS-loop add (verified). For integers, `a->fetch_add(b)` is better. |

There is no `fetch_and_add` or `atomic_ref` helper; on plain elements use
C++20's `std::atomic_ref` (section 20.4).

### 14.2 Per-worker and per-thread storage

| Item | Semantics | Notes |
|---|---|---|
| `WorkerSpecific<T>` (`worker_specific.h`) | One `T` per worker of the scheduler that is current at construction. `*ws`, `ws->`, `ws.get()` return the calling worker's slot. Iterable (an RA range of `T`), `for_each(f)`. | Slots are `alignas(64)`, so there is no false sharing (verified 64-byte stride). Constructors: default (value-init), `F()`, or `F(size_t worker_id)`. **Constructed serially**. Neither copyable nor movable. In debug builds it asserts that it is used inside the scheduler that created it. |
| `ThreadSpecific<T>` (`thread_specific.h`) | One `T` per OS thread, growing as new threads arrive. `*ts`, `get()`, `for_each(f)`, iterators. | Thread ids are assigned **lazily** on first use (verified: `num_thread_ids()` was 20 with 24 workers). Elements outlive their threads and are reused by new threads that get the same id. |
| `my_thread_id()`, `num_thread_ids()` | process-wide thread ids | |
| `worker_id()`, `num_workers()` | scheduler worker ids | section 4 |

Pitfall (code reading): a worker that waits at a join *steals and runs other
tasks*, and those tasks may use the same `WorkerSpecific` slot. Do not hold a
slot across a `par_do` or `parallel_for` and expect it to be unchanged
afterwards. Read, modify and finish inside one leaf.

### 14.3 Other helpers

| Item | Semantics |
|---|---|
| `padded<T, Size = 128>` | Over-aligned wrapper that converts to and from `T` (inherits from class types). Use it for arrays of per-thread counters. |
| `parlay::hash<T>` | Hash customization point. For integral `T`: `x * 0xbf58476d1ce4e5b9`. Specializations for `std::pair` and `std::array`; everything else falls back to `std::hash`. |
| `hash_combine(seed, v)` | Boost-style combiner |

---

## 15. Scheduler control, environment variables and macros

**Environment variable** (the only one; `getenv` appears once in the library):

| Variable | Effect | Verified behavior |
|---|---|---|
| `PARLAY_NUM_THREADS` | Number of workers. Read once, when a thread first needs a scheduler; default `std::thread::hardware_concurrency()`. | `=4` gives `num_workers() == 4`. `=200` gives 200 (oversubscription is accepted). Parsed with `std::stoi`, which reads a leading prefix: `=3x` **silently gives 3 workers**. `=abc` and an empty value terminate with `std::invalid_argument`. `=-1` terminates with `std::length_error` (vector `max_size`). `=0` **crashes** (SIGFPE). All verified. |

For benchmarks in this project, vary only `PARLAY_NUM_THREADS` (no `taskset` or
`numactl`).

**Compile-time macros** (define them before including any parlay header, or
project-wide):

| Macro | Effect |
|---|---|
| `PARLAY_ELASTIC_PARALLELISM` (default `true`) | Idle workers go to sleep after failing to steal for `PARLAY_ELASTIC_STEAL_TIMEOUT` microseconds and are woken when new work appears. With `false`, idle workers spin. Verified: during a 1 s sleep after one parallel call, 0.03 s of user CPU with the default and 5.45 s with `false`. **This is a macro, not an environment variable.** A sleeping worker adds wake-up latency to the next parallel phase (not measured). |
| `PARLAY_ELASTIC_STEAL_TIMEOUT` (default `10000`) | microseconds before an idle worker sleeps |
| `PARLAY_USE_STD_ALLOC` | `sequence` (and `internal::uninitialized_sequence`) default to `std::allocator<T>` instead of the pool. Our sanitizer builds set it, so that ASan sees overruns (section 16). Does not affect `type_allocator`, `p_malloc` or `parlay::allocator` used explicitly. |
| `PARLAY_SEQUENTIAL` | No parallelism: `parallel_for` is a loop, `par_do` runs left then right, `num_workers()` is 1 (verified). |
| `PARLAY_OPENMP`, `PARLAY_TBB`, `PARLAY_CILKPLUS`, `PARLAY_OPENCILK` | Other scheduler backends (not verified). `execute_with_scheduler` is unavailable with them (`static_assert`). |
| `PARLAY_NO_EXCEPTIONS` | `sequence::at` and the like print the message and `std::terminate()` instead of throwing |
| `PARLAY_USE_FALLBACK_FILE_MAP` | `file_map` reads the whole file into a `std::string` instead of `mmap` |
| `PARLAY_ALLOC_ALLOW_LEAK` | silences the debug-build message about blocks never returned to a `type_allocator` |
| `PARLAY_DEBUG_UNINITIALIZED` | debug instrumentation for uninitialized-memory misuse in sequences (internal testing aid; not verified) |

**Scheduler lifetime**: the scheduler is a `thread_local static`, created on
first use by any thread that has no scheduler of its own. Consequences:

- Constructing the first `parlay::sequence`, even an empty one, starts all the
  worker threads.
- **Calling ParlayLib from a `std::thread` you created starts a second,
  independent scheduler** with `PARLAY_NUM_THREADS` workers, and that thread
  becomes its worker 0. Verified: inside a `std::thread`, `num_workers() == 24`
  and `worker_id() == 0`. Avoid mixing `std::thread` with ParlayLib.

---

## 16. Allocators and memory

| Item | Semantics | Notes |
|---|---|---|
| `parlay::allocator<T>` | Standard-conforming, stateless allocator backed by the pool. Default for `sequence`. Usable with STL containers: `std::vector<T, parlay::allocator<T>>`. | |
| `type_allocator<T>` | Static per-type allocator for single objects: `alloc()`, `free(p)`, `create(args...)`, `destroy(p)`, plus statistics (`num_used_blocks()`...). | Fixed-size blocks with per-thread free lists. Much faster than `new` for many small nodes (verified basic use). |
| `p_malloc(size, align = alignof(max_align_t))`, `p_free(p)` | malloc-like with a header | verified basic use |
| `internal::memory_usage()` | `pair(used bytes, reserved-but-unused bytes)` | internal |
| `internal::memory_clear()` | Releases cached large blocks to the OS | Afterwards `memory_usage()` reported garbage (an unsigned underflow from an accounting bug); do not trust the statistics after a clear. |

**Pool behavior** (`internal/pool_allocator.h`, `internal/block_allocator.h`):

- Request sizes are rounded **up to a power of two**, at least 16 bytes.
  Requests below 256 KiB come from per-thread block lists. Larger requests come
  from shared power-of-two pools up to `physical memory / 64` (about 750 MB on
  the 47 GiB dev machine). Bigger requests go straight to `operator new`, with
  128-byte alignment.
- **Freed memory is kept and reused, not returned to the OS.** Verified: after
  freeing a 381 MB sequence, `memory_usage()` showed 0 used and 381 MB
  reserved, and the next same-size allocation reused it. Effects: RSS does not
  drop, and the first run of a benchmark pays page faults that later runs do
  not. Do a warm-up run before timing.
- **The rounding hides off-by-one errors from ASan**: writing `p[100]` and
  `p[110]` into a `sequence<int>(100)` produced no report with the pool, and a
  heap-buffer-overflow report with `-DPARLAY_USE_STD_ALLOC` (verified). Always
  test under the project's sanitizer build, which sets that macro.
- The capacity a `sequence` reports is exact (what was requested); only the
  underlying block is rounded.

---

## 17. I/O and parsing

`parlay/io.h` (include it explicitly). Plus `file_map` from
`internal/file_map.h`.

| Signature | Semantics | Notes |
|---|---|---|
| `chars_from_file(name, null_terminate = false, start = 0, end = 0)` | read bytes `[start, end)` (whole file if `end == 0`) into `chars` | One serial `read`. A missing file triggers `assert` (abort in debug). With `-DNDEBUG` it returns an **empty** `chars` silently (verified both). |
| `chars_to_file(chars, name)`, `chars_to_stream(chars, os)`, `operator<<(ostream&, const chars&)` | write | serial |
| `file_map(name)` | Read-only `mmap` of a file: an RA range of `char` with `begin`, `end`, `size`, `operator[]`, `empty`, `close`; movable, not copyable. | Errors only via `assert`. An **empty file** fails the `mmap` assert in debug; with `NDEBUG` you get `size() == 0` but `empty() == false` (verified). |
| `chars_to_int`, `chars_to_long`, `chars_to_long_long`, `chars_to_uint`, `chars_to_ulong`, `chars_to_ulong_long` | parse integers from `chars` | no error reporting |
| `chars_to_float`, `chars_to_double`, `chars_to_long_double` | parse floats (fast path; falls back to `std::stod`...) | verified `"2.5e3"` gives 2500 |
| `to_chars(x)` | `chars` for `char`, `bool`, integers, `double`, `float`, `std::string`, `const char*`, `pair`, `array`, `slice`, `sequence<T>` | `to_chars(sequence<int>{1,2,3})` gives `[1, 2, 3]`; a `double` prints like `2.50000000000e+00` (verified) |

The project's graph reader (`src/graph_io.h`) has its own format code. Use
these helpers only for text formats.

---

## 18. Type traits, relocation and small utilities

| Item | Semantics |
|---|---|
| `assign_uninitialized(T& slot, value)`, `move_uninitialized(T& slot, T& src)` | placement-new into uninitialized storage (the correct way to fill `sequence::uninitialized`) |
| `relocate_at(src, dst)`, `relocate(src)` | destructive move (memcpy for trivially relocatable types) |
| `uninitialized_relocate(first, last, out)`, `uninitialized_relocate_n(first, n, out)` (`relocation.h`) | bulk relocation; a parallel loop for random-access iterators, with multi-element `memcpy` chunks when contiguous and trivially relocatable (code reading) |
| `is_trivially_relocatable_v<T>`, `PARLAY_ASSUME_TRIVIALLY_RELOCATABLE(T)`, `PARLAY_ASSUME_TRIVIALLY_RELOCATABLE_IF(cond, T)` | Relocatability trait and opt-in macros. The macros expand to a specialization `struct is_trivially_relocatable<T> : ...`, so use them inside `namespace parlay`, preceded by `template<>` (or `template<typename U>` for a template). The `_IF` form sets the trait to `cond`. |
| `assign_dispatch(dest, val, tag)` with `move_assign_tag`, `copy_assign_tag`, `uninitialized_move_tag`, `uninitialized_copy_tag`, `uninitialized_relocate_tag` | tag-dispatched assignment used by the sorts |
| `type_identity_t`, `remove_cvref_t`, `maybe_const_t`, `maybe_decay_t`, `is_optional_v`, `is_pair_v`, `is_less_than_comparable_v`, `is_equality_comparable_v`, `is_binary_operator_for_v`, `is_trivial_allocator_v` | type traits |
| `log2_up(x)` | ceiling of log2; asserts `x > 0` |
| `granularity(n)` | `max(100, ceil(sqrt(n)))`, an old granularity helper |
| `unique_array<T>`, `make_unique_array<T>(n, f)` | owning array of non-default-constructible `T`, constructed **serially** |
| `uninitialized<T>`, `empty` | union wrapper for manual lifetime |
| `copyable_function_wrapper<F>` | makes lambdas copy-assignable |
| `flags`, `no_flag`, `fl_sequential`, `fl_conservative`, `fl_inplace`, `fl_debug`, `fl_time` | flag constants taken by some internal functions |
| `PARLAY_PREFETCH(addr, rw, locality)`, `PARLAY_INLINE`, `PARLAY_NOINLINE`, `PARLAY_COLD`, `PARLAY_PACKED`, `PARLAY_NO_UNIQUE_ADDR`, `PARLAY_LIKELY`/`UNLIKELY` (C++20 only) | portability macros |
| `throw_exception_or_terminate<E>(args...)` | throws, or terminates under `PARLAY_NO_EXCEPTIONS` |

---

## 19. Internal helpers (internal, may change)

Not part of the public API, but present at this commit and sometimes useful.
Prefer the public functions.

| Item | Semantics |
|---|---|
| `internal::sliced_for(n, block_size, f)` | `f(block, start, end)`, like `blocked_for` but with granularity 1 over the blocks |
| `internal::uninitialized_sequence<T>` | Raw buffer of n slots that never runs element destructors. Good for temporaries you relocate in and out of. |
| `internal::timer` | `timer t("name"); ... t.next("phase"); t.total();` (uses `system_clock`, prints to stdout). Use `src/benchmark.h` for real measurements. |
| `internal::split_two(in, flags)` | stable two-way partition: `pair(sequence, number of false elements)` |
| `internal::filter_map(in, pred, g)` | filter by `pred`, output `g(x)` |
| `internal::integer_sort(slice, key, bits)` | integer sort with a known bit width (skips the max pass) |
| `internal::integer_sort_with_counts(slice, key, num_buckets)` | sorted sequence plus per-bucket counts |
| `internal::count_sort(...)`, `internal::group_by_small_int(...)` | lower-level counting sort / grouping |
| `internal::find_if_index(n, pred, granularity = 1000)`, `internal::count_if_index(n, pred)` | index-based find and count |
| `internal::reduce(slice, monoid, flags)`, `internal::scan_inplace(slice, monoid, flags)` | accept `fl_sequential` to force a serial run |
| `internal::binary_search(seq, less)` | serial binary search for the first position where `less` is false |
| `internal::concurrency::hazptr_stack`, `acquire_retire` | lock-free building blocks used by the allocator |
| `parlay::block_delayed` namespace (`internal/block_delayed.h`) | Older block-based lazy API: `filter`, `filter_map`, `scan`, `reduce`, `map`, `zip`... `group_by.h` still uses `block_delayed::filter`. Not a namespace of `internal`, but undocumented; prefer `parlay::delayed`. |
| `parlay::stream_delayed` namespace (`internal/stream_delayed.h`) | Older forward-iterator (serial stream) lazy API used by `block_delayed`: `map`, `zip`, `scan`, `filter_map`, `filter_op`, `apply`. Prefer `parlay::delayed`. |
| `parlay::atomic_wait(a, old)`, `atomic_wait_explicit`, `atomic_notify_one(a)`, `atomic_notify_all(a)` (`internal/atomic_wait.h`) | C++17 shim for C++20 `std::atomic_wait` / `notify` on `std::atomic<T>*` (futex-based on Linux; forwards to `std::` under C++20, which is what this project builds). The scheduler uses it to put idle workers to sleep. Included through `scheduler.h` only when `PARLAY_ELASTIC_PARALLELISM` is true. |

---

## 20. Useful for this project

Frontier BFS, reachability and vertical granularity control (VGC). The
recommendations below come from the semantics above. Check performance claims
with the project benchmarks before relying on them.

### 20.1 Building the next frontier from per-vertex outputs

Recommended pattern ("offsets + uninitialized buffer + filter"), using the
project's types (`src/graph.h`). Verified on a small graph, compiled with
`-Wall -Wextra -Werror`:

```cpp
// g: const vgc::Graph&; frontier: parlay::sequence<VertexId>;
// parent: parlay::sequence<std::atomic<VertexId>>, NO_PARENT except the source.
using vgc::EdgeId, vgc::VertexId;
constexpr VertexId NO_PARENT = std::numeric_limits<VertexId>::max();

auto deg = parlay::delayed_map(frontier, [&](VertexId u) { return g.degree(u); });
auto [offs, total] = parlay::scan(deg);  // C++20 lets the lambda capture offs
auto out = parlay::sequence<VertexId>::uninitialized(total);
parlay::parallel_for(0, frontier.size(), [&](size_t i) {
  VertexId u = frontier[i];
  EdgeId k = offs[i];
  for (EdgeId e = g.offsets[u]; e < g.offsets[u + 1]; e++, k++) {
    VertexId v = g.edges[e];
    VertexId expect = NO_PARENT;
    bool won = parent[v].load(std::memory_order_relaxed) == NO_PARENT &&
               parent[v].compare_exchange_strong(expect, u);
    out[k] = won ? v : NO_PARENT;  // VertexId is trivial: a plain store is fine
  }
}, 1);  // granularity 1 only for skewed-degree graphs; see the note below
frontier = parlay::filter(out, [](VertexId v) { return v != NO_PARENT; });
```

- The granularity `1` above forks once per frontier vertex. That pays off
  when degrees are skewed (social or web graphs). On road graphs such as
  `africa_sym`, where degrees are small and nearly uniform and frontiers hold
  thousands of vertices, the forks can cost more than the loop body. There,
  use a small constant, the default granularity or `blocked_for` (section
  20.6), and measure.
- `scan` over a `delayed_map` gives per-vertex output offsets with one
  allocation. `EdgeId` is 64-bit, so the offsets cannot overflow.
- (not measured) `scan` reads its input twice, once in the per-block reduce
  pass and once in the per-block scan pass (`internal/sequence_ops.h:250-256`).
  With a `delayed_map` input, each frontier vertex therefore does about four
  random `offsets` lookups instead of two. Materializing the degrees with
  `map` and then `scan_inplace` trades one O(|frontier|) allocation for half
  the lookups. Benchmark both.
- The CAS gives each newly reached vertex exactly one writer, so the new
  frontier has **no duplicates and needs no dedup pass**.
- Removing `NO_PARENT`: `filter` reads `out` once.
  `filter_into_uninitialized` into a buffer reused across rounds saves the
  output allocation but still allocates an n-byte flag array per call
  (section 7).
- For very high-degree vertices, the inner loop can itself be a
  `parallel_for` (nested parallelism is fine). Otherwise one vertex
  serializes the whole round.
- Alternatives: `map_maybe` / `delayed::filter_op` over an edge view, when the
  candidate set is simple. `tabulate` of per-vertex `sequence`s followed by
  `flatten(std::move(...))` is simpler but allocates once per vertex.
- Dense rounds (direction optimization): keep a dense `sequence<uint8_t>` or
  `sequence<std::atomic<uint8_t>>` of flags, and turn it into a sparse frontier
  with `pack_index<V>(flags)` (verified). Going from sparse to dense is a
  `parallel_for` that sets flags.

### 20.2 Per-round offsets, counts and histograms

- Offsets: `scan` / `scan_inplace`, which returns the total.
- Frontier sizes per level, after the fact:
  `histogram_by_index(filter(dist, reached), size_t(max_dist) + 1)` (verified).
  Pass `size_t` as `num_buckets` to get `size_t` counts, and remove the
  unreached sentinel first, because keys must be `< num_buckets`.
- Number of rounds or eccentricity: `reduce(dist_reached, maximum<V>())`.
- Number of reached vertices: `count_if(dist, pred)`, or
  `reduce(delayed_map(flags, [](const auto& b) -> size_t { return b; }))`. Take
  the element by `const auto&`: with `auto b` the lambda copies the element,
  which does not compile for `sequence<std::atomic<uint8_t>>` (verified).
  **Never**
  `reduce` a `bool` or `uint8_t` sequence directly (section 6.2).

### 20.3 Deduplication when you do not claim with a CAS

| Situation | Tool |
|---|---|
| frontier ids, any size, order irrelevant | `remove_duplicates(frontier)` (hash-based, expected O(k)) |
| need sorted output, or k close to n | `integer_sort` then `unique`; or `remove_duplicate_integers(frontier, n)` (O(k + n), so only when k is close to n) |
| also need multiplicities | `histogram_by_key(frontier)` |

Usually the cheapest option is to avoid duplicates altogether (CAS claim, or a
`visited` byte array with `std::atomic_ref<uint8_t>::exchange`).

### 20.4 Atomics on `dist` / `visited` arrays

1. `parlay::sequence<std::atomic<T>>(n)` works: it is value-initialized (zero)
   in parallel (verified). It cannot be copied (compile error, verified). It
   can be built with an initial value directly:
   `parlay::tabulate<std::atomic<int>>(n, [](size_t i) { return int(...); })`,
   `parlay::tabulate(n, [](size_t i) { return std::atomic<int>(...); })`
   (guaranteed copy elision) and `sequence<std::atomic<int>>::from_function`
   all compile under `-Wall -Wextra -Werror` and work (verified). A
   `parallel_for` of `store(x, std::memory_order_relaxed)` resets it between
   runs. `write_min(&a[i], d, std::less<>())` works on it (verified).
2. A plain `sequence<T>` plus C++20's `std::atomic_ref<T>(s[i])` keeps the
   array copyable and trivially initialized; this is what the project uses
   (`bfs_frontier`, `reach_load` / `reach_claim` in `bfs_common.h`).
   `static_assert` that `std::atomic_ref<T>::is_always_lock_free` and that
   `alignof(T) >= std::atomic_ref<T>::required_alignment` (true for the
   integer types). Constructing an `atomic_ref` costs nothing: with GCC its
   loads and CAS compile to the same instructions as the GCC/Clang builtins
   (`__atomic_load_n`, `__atomic_compare_exchange_n`) the project used under
   C++17. ParlayLib's own `hash_numeric::cas` instead uses
   `reinterpret_cast<std::atomic<T>*>`, which is technically undefined
   behavior. Once one thread may update an element atomically, every
   concurrent access to that element must be atomic as well: read with
   `std::atomic_ref<T>(dist[v]).load(std::memory_order_relaxed)`, not plain
   `dist[v]`. A plain read racing with an atomic CAS is a data race; TSan
   reported it (with the builtins), and nothing once the read was atomic
   (verified). Plain accesses are fine only in phases where no other thread
   writes and no `atomic_ref` to the element is in use, such as
   initialization before the parallel loop. `std::atomic_ref<const T>` is
   C++26, so a read through a `const T*` needs a `const_cast`.
3. Load and compare before attempting the CAS, so that losing threads do not
   take the cache line exclusively. `write_min` does this, but both its load
   and its CAS are `seq_cst` (`utilities.h:248-254`). Write your own loop with
   a `memory_order_relaxed` load if you need a weaker ordering.

### 20.5 Per-worker buffers (VGC local queues, local frontiers)

- `WorkerSpecific<std::vector<V>>`: each leaf task appends to
  `buf->push_back(v)`. At the end of the round, `parlay::flatten(buf)` gathers
  everything (verified) and `buf.for_each([](auto& b) { b.clear(); })` resets
  it. The slots are 64-byte aligned. Remember the steal-while-waiting caveat
  (section 14.2): finish using the slot within one leaf.
- For a VGC task that runs several BFS levels locally, a task-local
  `std::vector` or a fixed-size array on the stack is simplest. ParlayLib adds
  nothing there except `std::vector<T, parlay::allocator<T>>` if allocation
  shows up in profiles.
- Do not create `std::thread`s yourself (section 15).

### 20.6 Choosing grain sizes

- `parallel_for(0, n, f)` with the default granularity is fine for uniform,
  cheap bodies (initializing arrays, mapping).
- For per-vertex loops with skewed work, pass a granularity (1, or a small
  constant) or use `blocked_for(0, n, B, f)`, which hands you the block bounds
  to loop over serially (good for VGC-style "process a chunk of the frontier
  serially").
- To run small frontiers serially and skip the fork overhead entirely:
  `parallel_for(0, n, f, cutoff)` runs serially when `n <= cutoff`, or use
  `par_do_if(n > cutoff, ...)`.
- The automatic granularity runs the first iterations serially as a timing
  sample (section 4). In a loop whose first iterations are atypical, give an
  explicit granularity.
- `sequence(n)`, `sequence(n, x)`, copies and `resize` are hidden
  `parallel_for`s. They are cheap for trivially copyable `T` (fixed
  granularity of about 8 KiB per leaf), but they still fork when n is large.

### 20.7 What ParlayLib does NOT provide (write it yourself)

- A concurrent bag, hash bag or concurrent frontier set. There is no
  lock-free queue or stack in the public API, and no resizable concurrent hash
  set: `hashtable` has a fixed size, is phase-concurrent, and `count()` does
  not compile.
- An `atomic_ref`. Use C++20's `std::atomic_ref` (section 20.4).
- A graph type, CSR builder or BFS. `examples/` has graph code, but it is
  example code, not library API, and must not be copied (coursework rule).
- A bitset or atomic bitset type.
- Public parallel `partition`, `nth_element`, `lower_bound` or merge-path
  helpers (see `kth_smallest`, `internal::split_two`).
- Timers suitable for benchmarking (use `src/benchmark.h`), thread pinning,
  NUMA control.
- Short-circuiting `all_of` / `any_of` (use `find_if`).

---

## 21. Pitfalls

Each item was verified by running code unless marked "(code reading)".

1. **Hidden parallelism in constructors.** `sequence(n)`, `sequence(n, x)`,
   copy construction, `resize`, `append` and `to_sequence` run `parallel_for`
   (seen on all 24 workers). The first `sequence` ever constructed starts the
   scheduler threads.
2. **Automatic granularity runs the first iterations serially as a timing
   sample** (hundreds of iterations for a cheap body) before splitting. Skewed
   per-iteration work then gets badly sized chunks. Pass a granularity.
3. **Delayed sequences recompute on every read.** Reducing a
   `delayed_tabulate` twice calls the function 2n times. Materialize
   (`to_sequence`) anything you read more than once, or anything expensive.
4. **`pack`, `pack_index`, `remove_if` and `unique` read the flags twice.**
   With delayed flags the predicate runs 2n times. `filter` and `map_maybe`
   call the predicate once.
5. **`delayed::filter` is eager** (the predicate runs in the constructor), and
   its result, like that of `delayed::scan` and `delayed::flatten`, is
   block-iterable: `parlay::reduce`, `parlay::to_sequence`, `parlay::sort` and
   friends reject it at compile time. Use `parlay::delayed::*`.
6. **`delayed_map(lvalue, f)` stores a reference**: keep the source alive.
   `delayed_map(std::move(s), f)` owns `s`. `delayed_sequence` iterators point
   to the delayed sequence object itself (code reading).
7. **`reduce` returns the element type**: summing `bool`s gives `bool`, and
   summing `uint8_t`s wraps. `reduce(r)` over `int` can overflow; map to
   `size_t` or `uint64_t` first.
8. **`reduce` and `scan` need a monoid object.** A bare lambda does not
   compile; wrap it in `binary_op(f, identity)`. `scan` returns a pair (an
   exclusive scan and the total); `scan_inclusive` returns only the sequence;
   `scan_inplace` returns the total and is exclusive.
9. **Structured bindings captured by lambdas need C++20**:
   `auto [offs, total] = parlay::scan(x);` followed by `[&] { offs[i]; }` warns
   under `-std=c++17` with clang and breaks `-Werror` builds. The project
   builds as C++20, where it compiles without warnings (verified with GCC 11.5,
   GCC 13.3 and clang 20 under `-Wall -Wextra -Werror`).
10. **Uninitialized sequences of non-trivial types.** Elements of
    `sequence<T>::uninitialized(n)` are raw memory. `s[i] = x` on a
    `std::string` slot caused a double free. Use
    `assign_uninitialized(s[i], x)`. All n slots must be constructed before the
    sequence is destroyed. For trivially copyable `T`, plain stores are fine.
11. **The pool allocator rounds sizes up to powers of two and keeps freed
    memory**: ASan misses small overruns unless `PARLAY_USE_STD_ALLOC` is
    defined (the project's sanitizer build does this), RSS never shrinks, and
    first runs pay page faults that later runs do not.
12. **Sort stability**: `sort` and `sort_inplace` are unstable, even for small
    inputs. `stable_sort`, `stable_sort_inplace`, `integer_sort*`,
    `counting_sort*` and `merge` are stable.
13. **`integer_sort` and `counting_sort` need unsigned keys** (compile error
    otherwise; cast in the key function). `counting_sort` keys must be
    `< num_buckets`, which release builds do not check.
14. **`histogram_by_index`'s count type is the type of its `num_buckets`
    argument**: `histogram_by_index(keys, 2)` counts in `int`.
15. **The sparse grouping functions** (`group_by_key`, `reduce_by_key`,
    `histogram_by_key`, `remove_duplicates`) return keys in hash order and
    **consume an rvalue sequence** argument, leaving it empty.
16. **`all_of`, `any_of` and `none_of` never short-circuit**: they always do n
    predicate calls. `find_if`, `equal` and `mismatch` do exit early.
17. **Broken or surprising APIs at this commit**: `adjacent_find` on an empty
    range is undefined behavior (it wraps `size - 1`). `find_end` with a
    pattern at least 2 longer than the range reads out of bounds. `hashtable::count()` and `hashtable::get_index()` do not
    compile. `counting_sort_by_keys` does not compile on a
    `sequence<pair<K,V>>`. The one-argument `is_sorted` and `is_sorted_until` compile only when the
    range type itself has `operator<` (`sequence`, `std::vector`), not for
    slices or delayed sequences.
    `kth_smallest` returns an iterator (`kth_smallest_copy` returns the value).
18. **`split_at` keeps each delimiter at the end of its piece**, and always
    returns (number of true flags + 1) pieces.
19. **Scheduler queue depth**: more than about 1000 nested `par_do` levels on
    one worker abort the program. Do not fork once per step of a long
    recursion (for example along a chain graph).
20. **`std::thread` plus ParlayLib means two schedulers**, each with
    `PARLAY_NUM_THREADS` workers.
21. **`PARLAY_NUM_THREADS`** is parsed with `std::stoi`: `3x` silently means
    3; `abc`, an empty value and `-1` terminate; `0` crashes (SIGFPE). It is
    read once per scheduler. `PARLAY_ELASTIC_PARALLELISM` is a compile-time
    macro, not an environment variable.
22. **`WorkerSpecific` slots can be touched by tasks stolen while you wait at a
    join** (code reading). It must be used inside the scheduler that created
    it, and its constructor runs serially.
23. **I/O errors are `assert`s only.** Under `NDEBUG`, a missing file gives an
    empty `chars`, and a `file_map` of an empty file reports `size() == 0` but
    `empty() == false`.
24. **`random_shuffle` and `random_permutation` are deterministic** unless you
    pass `parlay::random(seed)`.
25. **`flatten(std::move(nested))` consumes `nested`**, and so does
    `append(sequence&&)`. `clear()` frees the buffer (capacity 0), unlike
    `std::vector`.
26. **Slices (`cut`, `head`, `tail`) are non-owning** and dangle after the
    sequence reallocates (`push_back`, `append`, `resize`) or dies (code
    reading).
27. **`scan`'s span is linear**: O(n/1024 + 1024), from the serial scan of the
    block sums (section 6.3). And
    `reduce`'s is O(sqrt n), not O(log n) (code reading). This matters only for
    span analysis, not for practical speed.
28. **Include as a system header** (`-isystem`, or CMake `SYSTEM`); otherwise
    clang 20 prints `-Wnontrivial-memcall` warnings from the parlay headers.

---

## 22. Verification notes

Scratch programs lived in `/tmp/parlay-ref/` (outside the repository), so
they are not available to re-run. **Every claim in this file holds for commit
`5101769` only. After bumping `external/parlaylib`, re-check the claims that
the project relies on before trusting them**, at least: the element type
`reduce` returns (section 6), the `find_end` and `adjacent_find` bugs
(section 8), the allocation counts of the filter and pack variants (section
7), the stability table (section 9), `PARLAY_NUM_THREADS` parsing (section
15), and the section 20.1 example.

Compiler: `clang++-20 -std=c++17 -O2 -isystem external/parlaylib/include
-pthread` on a 24-thread machine. Results quoted in this file come from these
runs (made before the project moved to C++20; except for the C++20 notes in
sections 14.1, 20.4 and pitfall 9, the claims were not re-run under
`-std=c++20`):

- Reductions and filters: `reduce(bool seq)` returned `bool` 1;
  `reduce(1000 x uchar 1)` = 232; `filter` made 100000 predicate calls for n =
  100000; `pack` (delayed flags), `remove_if` and `pack_index` made 200000;
  `map_maybe` made 100000; `all_of` with the first element failing made 100000;
  `find_if` made 6 / 63000 / 100000 calls (match at 5 / at 50000 / none);
  `delayed::filter` made 100000 calls at construction and none afterwards;
  reducing a delayed sequence twice made 2000 calls for n = 1000; a
  non-commutative string-concatenation reduce kept the order; empty inputs gave
  identities and empty outputs.
- Sorting: stability checks on 8-byte and 16-byte pairs with 16 distinct keys
  at n = 1000, 1e5 and 2e6. `sort` and `sort_inplace` were unstable; all the
  others listed as stable were stable. Counting-sort offsets have length
  `num_buckets + 1`. `merge` puts `r1`'s elements first on ties.
- Grouping: outputs listed in section 10; value order inside groups at
  n = 2e6; rvalue consumption.
- Sequences and scheduler: the outputs quoted in sections 2, 4 and 15
  (constructor parallelism, growth policy, SSO capacities, the timing-sample
  length of 528, the std::thread scheduler, `execute_with_scheduler`, depth
  900 ok and 1100 abort, the `PARLAY_NUM_THREADS` cases, elastic vs spinning
  CPU time).
- Memory: pool reuse (381 MB reserved after free), ASan behavior with and
  without `PARLAY_USE_STD_ALLOC`, `memory_clear` statistics underflow.
- Compile-time checks: the `static_assert`s and compile errors quoted above
  (`integer_sort` on `int`, BI ranges passed to `parlay::to_sequence` /
  `reduce`, `is_sorted(slice)`, a bare lambda in `scan`, `hashtable::count`,
  `hashtable::get_index`, `counting_sort_by_keys` on a sequence, copying
  `sequence<std::atomic<int>>`).
- I/O, tokens, random numbers, hash table, `blocked_for`, `par_do3`,
  `filter_into_uninitialized` / `pack_into_uninitialized` with an exactly-sized
  output, `PARLAY_SEQUENTIAL`, and the section 20.1 frontier example on a
  5-vertex graph.

- Review round (second pass, fixes re-verified): `tabulate` / `from_function`
  building `sequence<std::atomic<int>>`; allocation counts of the filter and
  pack variants; `find_end` out-of-bounds read (segfault, ASan report);
  `search` safe on the same input; the one-argument `is_sorted_until` and
  `is_sorted` rejecting slices and delayed sequences; `PARLAY_NUM_THREADS`
  values `3x`, empty and `-1`; `delayed_map` with `auto b` over atomics not
  compiling; the section 20.1 example compiled against `src/graph.h`.

Not verified: the other scheduler backends (OpenMP, TBB, Cilk); fork cost
numbers; the wake-up latency of elastic parallelism; `PARLAY_DEBUG_UNINITIALIZED`;
Windows paths.

Docs vs code: there is no `docs/` directory at this commit, so nothing to
compare. The code comments that disagree with the code: the comment on
`chars_to_file` says "returns 0 if successful" but the function returns void;
`hashtable::count()` and `get_index()` are documented members that do not
compile; the one-argument `is_sorted` constrains the range type instead of its
elements.
