// hash_bag.h
//
// HashBag: a concurrent bag of integer keys, the frontier container of the
// "hash bag" of Wang, Dong, Gu and Sun (SIGMOD 2023, Sec. 3.3), written from
// that description. Workers insert keys concurrently during a round; between
// rounds, extract() packs every key into a sequence and empties the bag for
// the next round. It replaces per-worker buffers that are flattened.
//
// ---- Layout ----------------------------------------------------------------
//
// One array of slots, cut into chunks of doubling size: chunk c has
// first_chunk * 2^c slots (a power of two). The last chunk is the first one
// with at least 2 * capacity slots, so the array has fewer than
// 8 * max(capacity, first_chunk) slots. A slot holds 0 (empty) or ~x for a
// key x, so a key may be anything but NONE (all ones). The array is mapped
// with mmap: the kernel hands out zero (empty) pages on first touch, so a
// fresh bag costs only the pages that inserts reach, not 4 * capacity
// writes.
//
// ---- Insert ----------------------------------------------------------------
//
// cur, the current chunk, starts at 0. insert(x) hashes x (64-bit mixer) and
// probes chunk cur linearly from the slot given by the hash's top bits,
// claiming the first empty slot with a compare-and-swap. It moves to the next
// chunk (cur + 1, by a compare-and-swap on cur, so racing movers advance it
// once) when
//  - the chunk looks half full: an insert into a chunk of k slots is sampled
//    when the hash's low bits are below SAMPLE_SLOTS (probability
//    SAMPLE_SLOTS / k = SIGMA / (k / 2)); the sampled inserts count in the
//    chunk's counter, and the SIGMA-th one advances cur. So cur advances when
//    about k / 2 keys are in the chunk, the paper's load factor 1/2 with
//    sigma = 50;
//  - or an insert found PROBES full slots in a row (rare at that load).
// An insert that read an old cur goes on in that chunk; it finds the chunk
// fuller than planned at worst, and moves on when it runs out of probes.
//
// The last chunk never advances. Its counter counts every key stored in it,
// and the insert that brings it to capacity() = (its slots) / 2 sets `full`,
// which stays set until extract. An insert first reads `full` and returns
// false at once if it is set; in the last chunk it probes at most
// LAST_PROBES slots and returns false if they are all full. So every insert
// costs O(PROBES * chunks + LAST_PROBES) at most, and a refused one O(1) once
// the bag is full: a round that overfills the bag does not pay a scan of the
// last chunk per refused key.
//
// No key is lost: insert returns true only after its key is in a slot that
// the next extract scans (slots are never emptied while inserts run), and
// false otherwise; callers put the keys insert refuses in a spill buffer.
// Refusals below capacity() keys are practically impossible: `full` is set
// only once capacity() keys are in the last chunk alone, and while it is not
// set the last chunk holds fewer than capacity() keys plus one per insert in
// flight, about half its slots, at which a run of LAST_PROBES full slots
// (linear probing, load 1/2) has probability about e^-49. Hence if at most
// capacity() keys are inserted between two extracts, every insert succeeds
// (none has ever failed in the tests); callers that cannot bound the count
// keep a spill buffer anyway. The bag is a multiset: the same key inserted
// twice is stored twice (no insert compares keys).
//
// ---- Extract ---------------------------------------------------------------
//
// Keys are only in chunks 0..cur: inserts never go past cur, and cur only
// grows. extract() scans those slots in parallel blocks: a first pass moves
// the block's kept keys to its front and clears the rest, a prefix sum gives
// each block its place in the output, and a second pass copies the fronts
// out and clears them. Then cur, the counters and `full` go back to 0. It costs
// O(slots of chunks 0..cur) = O(first_chunk + keys): cur advanced past a
// chunk only once about half of it was full, and the chunks double.
//
// extract() and the other members must not run while an insert runs. The
// fork-join between a round's parallel loop and the code after it orders the
// inserts' (relaxed atomic) writes before extract's plain reads.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <type_traits>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "die.h"

namespace vgc {

// What the hash bag did in a run of reach_vgc_hashbag or bfs_vgc_hashbag.
struct HashBagStats {
  size_t slots_scanned = 0; // slots of the chunks in use, over all extracts
  size_t spilled = 0;       // keys the bag refused (full), put in spill buffers
};

template <typename K> class HashBag {
  static_assert(std::is_same_v<K, uint32_t> || std::is_same_v<K, uint64_t>,
                "HashBag keys are uint32_t or uint64_t");
  static_assert(std::atomic_ref<K>::is_always_lock_free &&
                alignof(K) >= std::atomic_ref<K>::required_alignment);

public:
  // The one value that cannot be inserted (its slot form would be empty).
  static constexpr K NONE = std::numeric_limits<K>::max();
  // The paper's lambda (size of chunk 0) and sigma (samples that advance cur).
  static constexpr size_t FIRST_CHUNK = size_t(1) << 10;
  static constexpr size_t SIGMA = 50;
  // Sampled inserts of a chunk of k slots: those whose hash, mod k, is below
  // this, so sigma samples are expected when k / 2 slots are full.
  static constexpr size_t SAMPLE_SLOTS = 2 * SIGMA;
  // Smallest first chunk: the sample rate SAMPLE_SLOTS / k must be below 1.
  static constexpr size_t MIN_FIRST_CHUNK = 256;
  // Full slots in a row after which an insert moves to the next chunk (the
  // paper's kappa, for which it gives no value).
  static constexpr size_t PROBES = 32;
  // Most slots an insert probes in the last chunk; see the top of the file.
  static constexpr size_t LAST_PROBES = 256;
  // Slots per block of extract.
  static constexpr size_t BLOCK = 2048;

  // A bag in which `capacity` inserts between extracts succeed (see the top
  // of the file).
  // first_chunk is rounded up to a power of two, at least MIN_FIRST_CHUNK.
  explicit HashBag(size_t capacity, size_t first_chunk = FIRST_CHUNK) {
    lg_first = 0;
    while ((size_t(1) << lg_first) < std::max(first_chunk, MIN_FIRST_CHUNK))
      lg_first++;
    chunks = 1;
    while (chunk_size(chunks - 1) / 2 < capacity && lg_first + chunks <= 48)
      chunks++;
    if (lg_first + chunks > 48)
      die("HashBag: capacity " + std::to_string(capacity) + " is too large");
    bytes = chunk_start(chunks) * sizeof(K);
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
      die("HashBag: cannot map " + std::to_string(bytes) + " bytes");
    slots = static_cast<K*>(p);
    samples = std::make_unique<Counter[]>(chunks);
  }
  ~HashBag() { munmap(slots, bytes); }
  HashBag(const HashBag&) = delete;
  HashBag& operator=(const HashBag&) = delete;
  HashBag(HashBag&&) = delete;
  HashBag& operator=(HashBag&&) = delete;

  // Adds x (not NONE); safe to call concurrently with other inserts. Returns
  // false, without adding x, if the bag already held capacity() keys, and
  // practically never otherwise (see the top of the file).
  bool insert(K x) {
    if (full.load(std::memory_order_relaxed))
      return false;
    const auto stored = static_cast<K>(~x);
    const uint64_t h = mix(x);
    size_t c = cur.load(std::memory_order_relaxed);
    for (;;) {
      const size_t lg = lg_first + c;
      const size_t mask = (size_t(1) << lg) - 1;
      K* chunk = slots + chunk_start(c);
      const bool last = c + 1 == chunks;
      const size_t probes = last ? std::min(LAST_PROBES, mask + 1) : PROBES;
      size_t pos = h >> (64 - lg);
      for (size_t i = 0; i < probes; i++, pos = (pos + 1) & mask) {
        std::atomic_ref<K> slot(chunk[pos]);
        K empty = 0;
        if (slot.load(std::memory_order_relaxed) == 0 &&
            slot.compare_exchange_strong(empty, stored,
                                         std::memory_order_relaxed)) {
          if (last) {
            if (samples[c].n.fetch_add(1, std::memory_order_relaxed) + 1 ==
                capacity())
              full.store(true, std::memory_order_relaxed);
          } else if ((h & mask) < SAMPLE_SLOTS &&
                     samples[c].n.fetch_add(1, std::memory_order_relaxed) + 1 ==
                         SIGMA) {
            advance(c);
          }
          return true;
        }
      }
      if (last)
        return false;
      advance(c);
      c = std::max(c + 1, cur.load(std::memory_order_relaxed));
    }
  }

  // Every key x in the bag with keep(x), as decode(x), in no particular
  // order; empties the bag. If dropped is not null, *dropped is set to the
  // number of keys without keep. keep and decode may run in parallel.
  template <typename Out, typename Keep, typename Decode>
  parlay::sequence<Out> extract(Keep keep, Decode decode,
                                size_t* dropped = nullptr) {
    static_assert(std::is_trivially_copyable_v<Out>);
    const size_t used = slots_in_use();
    const size_t blocks = (used + BLOCK - 1) / BLOCK;
    parlay::sequence<size_t> kept(blocks), filled(blocks);
    parlay::parallel_for(
        0, blocks,
        [&](size_t b) {
          K* s = slots + b * BLOCK;
          const size_t len = std::min(BLOCK, used - b * BLOCK);
          size_t k = 0, f = 0;
          for (size_t i = 0; i < len; i++) {
            K v = s[i];
            if (v == 0)
              continue;
            f++;
            s[i] = 0;
            if (keep(static_cast<K>(~v)))
              s[k++] = v;
          }
          kept[b] = k;
          filled[b] = f;
        },
        1);
    if (dropped != nullptr)
      *dropped = parlay::reduce(filled) - parlay::reduce(kept);
    const size_t total = parlay::scan_inplace(kept);
    auto out = parlay::sequence<Out>::uninitialized(total);
    parlay::parallel_for(
        0, blocks,
        [&](size_t b) {
          K* s = slots + b * BLOCK;
          const size_t end = b + 1 < blocks ? kept[b + 1] : total;
          Out* o = out.data() + kept[b];
          for (size_t i = 0; i < end - kept[b]; i++) {
            o[i] = decode(static_cast<K>(~s[i]));
            s[i] = 0;
          }
        },
        1);
    for (size_t c = 0, last = cur.load(); c <= last; c++)
      samples[c].n.store(0, std::memory_order_relaxed);
    cur.store(0, std::memory_order_relaxed);
    full.store(false, std::memory_order_relaxed);
    return out;
  }

  // Every key, in no particular order; empties the bag.
  parlay::sequence<K> extract() {
    return extract<K>([](K) { return true; }, [](K x) { return x; });
  }

  // Keys after which the bag refuses every insert until the next extract:
  // half the last chunk, at least the capacity asked for.
  size_t capacity() const { return chunk_size(chunks - 1) / 2; }
  // Whether the bag refuses every insert (it holds capacity() keys or more).
  bool is_full() const { return full.load(); }
  size_t num_chunks() const { return chunks; }
  // Chunks that hold keys or may (0..cur), and their slots, which the next
  // extract scans. Not while inserts run.
  size_t chunks_in_use() const { return cur.load() + 1; }
  size_t slots_in_use() const { return chunk_start(cur.load() + 1); }

private:
  struct alignas(64) Counter {
    std::atomic<size_t> n{0};
  };

  size_t chunk_size(size_t c) const { return size_t(1) << (lg_first + c); }
  // Slots before chunk c: first * (2^c - 1).
  size_t chunk_start(size_t c) const {
    return ((size_t(1) << c) - 1) << lg_first;
  }

  // Moves cur from c to c + 1, unless it already moved.
  void advance(size_t c) {
    cur.compare_exchange_strong(c, c + 1, std::memory_order_relaxed);
  }

  // MurmurHash3's 64-bit finalizer: every bit of x affects every bit.
  static uint64_t mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
  }

  // Every insert reads all of these, and rarely writes cur or full: one cache
  // line.
  K* slots = nullptr;
  size_t lg_first = 0;
  size_t chunks = 0;
  std::unique_ptr<Counter[]> samples;
  std::atomic<size_t> cur{0};
  size_t bytes = 0;
  std::atomic<bool> full{false};
};

} // namespace vgc
