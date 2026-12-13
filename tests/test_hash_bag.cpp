// test_hash_bag.cpp
//
// Tests for hash_bag.h: concurrent inserts of distinct keys followed by
// extract() must give back exactly the keys inserted (none lost, none
// duplicated), for uint32_t and uint64_t keys, sizes from 0 to past the
// first chunk many times over (growth across chunks), with the bag reused
// between rounds; a bag of small capacity must refuse keys only once it is
// full, and extract exactly the ones it took; capacity() inserts never fail;
// once full, a bag refuses inserts at once (not after a scan of its last
// chunk); the first chunk advances at about half full.
// The suite runs once in a child `test_hash_bag --threads <P>` for each P in
// THREAD_COUNTS; the child sets PARLAY_NUM_THREADS to P before its first
// ParlayLib call.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "hash_bag.h"
#include "testing.h"

using vgc::HashBag;
using vgc::testing::Child;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::run_child;
using vgc::testing::self_path;

static const char* const THREAD_COUNTS[] = {"1", "2", "3", "8"};

// Seconds that one child may take for the whole suite.
static const int SUITE_TIMEOUT_SECONDS = 300;

// n distinct keys of type K in random order: random ones, plus the extremes
// 0 and NONE - 1, and some neighbours of each other.
template <typename K>
static std::vector<K> distinct_keys(size_t n, uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::vector<K> keys;
  keys.reserve(n + 2);
  const K top = HashBag<K>::NONE - 1;
  for (K x : {K{0}, top, K{1}, static_cast<K>(top - 1)})
    if (keys.size() < n)
      keys.push_back(x);
  while (keys.size() < n) {
    K x = static_cast<K>(rng());
    if (x == HashBag<K>::NONE)
      continue;
    keys.push_back(x);
    if (keys.size() < n && x < top - 1)
      keys.push_back(static_cast<K>(x + 1));
  }
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  // Duplicates removed may leave fewer than n: top up with fresh ones.
  K next = 2;
  while (keys.size() < n) {
    if (!std::binary_search(keys.begin(), keys.end(), next)) {
      keys.insert(std::lower_bound(keys.begin(), keys.end(), next), next);
    }
    next++;
  }
  std::shuffle(keys.begin(), keys.end(), rng);
  return keys;
}

// Inserts keys concurrently, one task per key, and returns the ones refused
// (sorted).
template <typename K>
static std::vector<K> insert_all(HashBag<K>& bag, const std::vector<K>& keys) {
  // Not a parlay::sequence: on its inline small-size storage, GCC 11 warns
  // (stringop-overflow) about the writes below.
  std::vector<uint8_t> ok(keys.size(), 0);
  parlay::parallel_for(
      0, keys.size(), [&](size_t i) { ok[i] = bag.insert(keys[i]) ? 1 : 0; },
      1);
  std::vector<K> refused;
  for (size_t i = 0; i < keys.size(); i++)
    if (!ok[i])
      refused.push_back(keys[i]);
  std::sort(refused.begin(), refused.end());
  return refused;
}

template <typename K> static std::vector<K> sorted(std::vector<K> v) {
  std::sort(v.begin(), v.end());
  return v;
}

template <typename K>
static std::vector<K> sorted(const parlay::sequence<K>& s) {
  return sorted(std::vector<K>(s.begin(), s.end()));
}

// Rounds of different sizes on one bag: every key comes back once, the bag
// is empty after extract, and the chunks in use grow with the keys.
template <typename K>
static void test_rounds(const char* type, size_t first_chunk, uint64_t seed) {
  const size_t capacity = 1 << 20;
  HashBag<K> bag(capacity, first_chunk);
  const size_t sizes[] = {0,
                          1,
                          2,
                          100,
                          first_chunk / 2,
                          first_chunk - 1,
                          first_chunk,
                          first_chunk + 1,
                          5000,
                          0,
                          100000,
                          capacity,
                          3,
                          70000,
                          capacity / 2,
                          1};
  size_t round = 0;
  for (size_t n : sizes) {
    std::string at = std::string(type) + " first chunk " +
                     std::to_string(first_chunk) + " round " +
                     std::to_string(round++) + " (" + std::to_string(n) +
                     " keys)";
    std::vector<K> keys = distinct_keys<K>(n, seed + round);
    std::vector<K> refused = insert_all(bag, keys);
    if (!refused.empty()) {
      fail("%s: %zu keys refused below capacity", at.c_str(), refused.size());
      continue;
    }
    const size_t chunks = bag.chunks_in_use(), slots = bag.slots_in_use();
    parlay::sequence<K> got = bag.extract();
    if (sorted(got) != sorted(keys))
      fail("%s: extract gave %zu keys, not the %zu inserted (lost or "
           "duplicated)",
           at.c_str(), got.size(), keys.size());
    // Chunk c advances only when it looks half full, so the chunks in use
    // hold about 4 times the keys at most; 8 times leaves room for the
    // sampling's error.
    if (slots > 8 * n + 2 * first_chunk)
      fail("%s: %zu slots in use for %zu keys", at.c_str(), slots, n);
    if (n > 4 * first_chunk && chunks < 2)
      fail("%s: still in chunk 0 with %zu keys", at.c_str(), n);
    if (bag.chunks_in_use() != 1 || !bag.extract().empty())
      fail("%s: the bag is not empty after extract", at.c_str());
  }
  EXPECT(bag.capacity() >= capacity && bag.capacity() < 2 * capacity);
}

// A bag of small capacity: inserting far more keys than it has slots, it
// refuses keys only after it holds at least capacity() of them, takes at
// most all its slots, and extract returns exactly the keys it took. Then the
// same bag, emptied, takes capacity() keys without refusing any.
template <typename K> static void test_full(const char* type, uint64_t seed) {
  for (size_t capacity : {size_t(1), size_t(256), size_t(300), size_t(5000)}) {
    std::string at =
        std::string(type) + " capacity " + std::to_string(capacity);
    HashBag<K> bag(capacity, 256);
    const size_t cap = bag.capacity();
    size_t slots = 0;
    for (size_t c = 0; c < bag.num_chunks(); c++)
      slots += size_t(256) << c;
    EXPECT(cap >= capacity && cap >= 128);
    for (int rep = 0; rep < 3; rep++) {
      std::vector<K> keys = distinct_keys<K>(3 * slots + 17, seed + rep);
      std::vector<K> refused = insert_all(bag, keys);
      parlay::sequence<K> got = bag.extract();
      std::vector<K> all = sorted(std::vector<K>(got.begin(), got.end()));
      all.insert(all.end(), refused.begin(), refused.end());
      if (sorted(all) != sorted(keys))
        fail("%s: taken and refused keys are not the keys inserted",
             at.c_str());
      if (got.size() < cap || got.size() > slots)
        fail("%s: took %zu keys, expected [%zu, %zu]", at.c_str(), got.size(),
             cap, slots);
      // Exactly capacity() keys: none refused.
      keys = distinct_keys<K>(cap, seed + 100 + rep);
      refused = insert_all(bag, keys);
      if (!refused.empty())
        fail("%s: %zu of capacity() = %zu keys refused", at.c_str(),
             refused.size(), cap);
      if (sorted(bag.extract()) != sorted(keys))
        fail("%s: capacity() keys did not all come back", at.c_str());
    }
  }
}

// extract with keep and decode, and the count of dropped keys; the same key
// inserted several times is kept that many times (a multiset).
static void test_keep_and_duplicates() {
  HashBag<uint64_t> bag(100000, 256);
  std::vector<uint64_t> keys = distinct_keys<uint64_t>(50000, 9);
  insert_all(bag, keys);
  size_t dropped = 0;
  parlay::sequence<uint64_t> odd =
      bag.extract<uint64_t>([](uint64_t x) { return x % 2 == 1; },
                            [](uint64_t x) { return x / 2; }, &dropped);
  std::vector<uint64_t> want;
  for (uint64_t x : keys)
    if (x % 2 == 1)
      want.push_back(x / 2);
  EXPECT(sorted(odd) == sorted(want));
  EXPECT(dropped == keys.size() - want.size());
  EXPECT(bag.extract().empty());

  std::vector<uint64_t> dup(3000);
  for (size_t i = 0; i < dup.size(); i++)
    dup[i] = i % 7;
  EXPECT(insert_all(bag, dup).empty());
  parlay::sequence<uint64_t> got = bag.extract();
  EXPECT(sorted(got) == sorted(dup));
}

// All tasks insert into the first chunk at once while it is tiny, so that
// many of them race on the same slots and on advancing the chunk.
static void test_contention() {
  HashBag<uint32_t> bag(1 << 16, 256);
  for (int rep = 0; rep < 20; rep++) {
    std::vector<uint32_t> keys = distinct_keys<uint32_t>(1 << 16, 77 + rep);
    std::vector<uint32_t> refused = insert_all(bag, keys);
    EXPECT(refused.empty());
    EXPECT(sorted(bag.extract()) == sorted(keys));
  }
}

// A bag of capacity 2^18 overfilled with 3 * capacity() keys: every key comes
// back, from the bag or refused (the caller's spill buffer); the bag took at
// least capacity() keys, refused a good share, and is full; a full bag
// refuses fresh keys although its last chunk has free slots (the sticky full
// flag), and refused inserts are cheap: 2^20 of them, one at a time, take
// well under a second (a scan of the last chunk per refused insert took
// about 100 us each at this capacity, minutes in all).
static void test_overfill() {
  using Clock = std::chrono::steady_clock;
  HashBag<uint32_t> bag(1 << 18);
  const size_t cap = bag.capacity();
  EXPECT(cap == size_t(1) << 18);
  std::vector<uint32_t> keys = distinct_keys<uint32_t>(3 * cap + (1 << 20), 5);
  const auto split = keys.begin() + static_cast<std::ptrdiff_t>(3 * cap);
  std::vector<uint32_t> first(keys.begin(), split);
  std::vector<uint32_t> fresh(split, keys.end());
  const auto t0 = Clock::now();
  std::vector<uint32_t> refused = insert_all(bag, first);
  const double fill = std::chrono::duration<double>(Clock::now() - t0).count();
  EXPECT(bag.is_full());
  const auto t1 = Clock::now();
  size_t taken = 0;
  for (uint32_t x : fresh)
    taken += bag.insert(x) ? 1 : 0;
  const double more = std::chrono::duration<double>(Clock::now() - t1).count();
  if (taken != 0)
    fail("a full bag took %zu of %zu fresh keys", taken, fresh.size());
  parlay::sequence<uint32_t> got = bag.extract();
  std::vector<uint32_t> all(got.begin(), got.end());
  all.insert(all.end(), refused.begin(), refused.end());
  if (sorted(all) != sorted(first))
    fail("overfill: taken and refused keys are not the keys inserted");
  if (got.size() < cap || refused.size() < cap / 2)
    fail("overfill: took %zu and refused %zu of %zu keys, capacity %zu",
         got.size(), refused.size(), first.size(), cap);
  printf("overfill: took %zu, refused %zu in %.3f s; %zu refused inserts in "
         "%.3f s\n",
         got.size(), refused.size(), fill, fresh.size(), more);
  if (fill > 1.0 || more > 1.0)
    fail("overfill: inserts into a full bag are slow (%.3f s for 3 * "
         "capacity, %.3f s for %zu refused)",
         fill, more, fresh.size());
  EXPECT(!bag.is_full() && bag.extract().empty());
  // Emptied, it takes capacity() keys again.
  EXPECT(
      insert_all(bag, std::vector<uint32_t>(fresh.begin(), fresh.begin() + cap))
          .empty());
}

// hash_bag.h's mixer (MurmurHash3's 64-bit finalizer), to pick keys that
// collide. If the bag's hash changes, test_probe_cap fails (no refusals)
// rather than passing without testing anything.
static uint64_t bag_hash(uint64_t x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return x;
}

// Keys whose hashes all start in the first 200 slots of the last chunk fill
// a run of slots there; an insert that finds LAST_PROBES full slots in a row
// is refused although the bag holds far fewer than capacity() keys (the
// probe cap), and every refused key must be reported, not lost.
static void test_probe_cap() {
  // first chunk 256: chunks of 256, 512, 1024, 2048 slots, capacity 1024.
  HashBag<uint32_t> bag(1024, 256);
  EXPECT(bag.num_chunks() == 4 && bag.capacity() == 1024);
  std::vector<uint32_t> keys;
  for (uint32_t x = 1; keys.size() < 700; x++)
    if ((bag_hash(x) >> (64 - 11)) < 200)
      keys.push_back(x);
  std::vector<uint32_t> refused;
  for (uint32_t x : keys)
    if (!bag.insert(x))
      refused.push_back(x);
  const bool full = bag.is_full();
  parlay::sequence<uint32_t> got = bag.extract();
  if (refused.empty() || full)
    fail("probe cap: %zu of %zu clustered keys refused, full %d; expected "
         "refusals before the bag is full",
         refused.size(), keys.size(), int(full));
  std::vector<uint32_t> all(got.begin(), got.end());
  all.insert(all.end(), refused.begin(), refused.end());
  if (sorted(all) != sorted(keys))
    fail("probe cap: taken and refused keys are not the keys inserted");
}

// The sampling moves cur on when chunk 0 is about half full (the paper's load
// factor 1/2), not only when probes run into 32 full slots, which happens near
// 3/4 full. Inserts one at a time until cur moves, over 16 key sequences; the
// mean fraction of chunk 0 filled was 0.51 (single sequences 0.40 to 0.61),
// and 0.73 with the sampling disabled. Deterministic: no parallel inserts.
static void test_load_factor() {
  const size_t first = 1024;
  double sum = 0;
  for (uint64_t s = 0; s < 16; s++) {
    HashBag<uint32_t> bag(1 << 20, first);
    std::mt19937_64 rng(s);
    size_t m = 0;
    while (bag.chunks_in_use() == 1 && m <= first) {
      bag.insert(static_cast<uint32_t>(rng() % HashBag<uint32_t>::NONE));
      m++;
    }
    sum += double(m) / double(first);
  }
  const double mean = sum / 16;
  if (mean < 0.40 || mean > 0.62)
    fail("chunk 0 advanced at mean load %.3f, expected about 0.5", mean);
}

static int run_suite(const char* threads) {
  // Before the first ParlayLib call, which starts the scheduler.
  setenv("PARLAY_NUM_THREADS", threads, 1);
  size_t workers = parlay::num_workers();
  printf("== PARLAY_NUM_THREADS=%s: %zu workers\n", threads, workers);
  EXPECT(std::to_string(workers) == threads);
  const uint64_t seed = 1000 * workers;
  for (size_t first : {size_t(256), size_t(1024)}) {
    test_rounds<uint32_t>("uint32", first, seed);
    test_rounds<uint64_t>("uint64", first, seed + 1);
  }
  test_full<uint32_t>("uint32", seed + 2);
  test_full<uint64_t>("uint64", seed + 3);
  test_keep_and_duplicates();
  test_contention();
  test_load_factor();
  test_overfill();
  test_probe_cap();
  // Smaller first chunks are rounded up.
  HashBag<uint32_t> small(10, 1);
  EXPECT(small.capacity() == HashBag<uint32_t>::MIN_FIRST_CHUNK / 2 &&
         small.num_chunks() == 1);
  return finish();
}

int main(int argc, char** argv) {
  if (argc == 3 && strcmp(argv[1], "--threads") == 0)
    return run_suite(argv[2]);
  for (const char* threads : THREAD_COUNTS) {
    Child c = run_child(self_path(), {"--threads", threads}, "",
                        SUITE_TIMEOUT_SECONDS);
    fputs(c.out.c_str(), stdout);
    fflush(stdout);
    fputs(c.err.c_str(), stderr);
    if (c.status != 0)
      fail("suite with PARLAY_NUM_THREADS=%s: exit status %d", threads,
           c.status);
  }
  return finish();
}
