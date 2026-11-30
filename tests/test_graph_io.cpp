// test_graph_io.cpp
//
// Round-trip, byte-level, and fault tests for graph_io.h. Cases where
// read_bin or write_bin must die are run by re-invoking this binary as
// `test_graph_io --read <path>` or `test_graph_io --write <path> [fsize]`.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>
#include <vector>

#include "parlay/primitives.h"
#include "parlay/utilities.h"

#include "graph.h"
#include "graph_io.h"

using vgc::edge_id;
using vgc::graph;
using vgc::vertex_id;

static_assert(!std::is_copy_constructible_v<graph> &&
                  !std::is_copy_assignable_v<graph>,
              "graph must not be implicitly copyable");
static_assert(std::is_nothrow_move_constructible_v<graph> &&
                  std::is_nothrow_move_assignable_v<graph>,
              "graph must be nothrow movable");

static int failures = 0;
static std::string tmp_dir;
static std::string self_path;

#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                              \
    }                                                                          \
  } while (0)

static std::string tmp_path(const std::string &name) {
  return tmp_dir + "/" + name;
}

static bool exists(const std::string &path) {
  return access(path.c_str(), F_OK) == 0;
}

static bool has(const std::string &s, const std::string &sub) {
  bool ok = s.find(sub) != std::string::npos;
  if (!ok)
    fprintf(stderr, "  message \"%s\" lacks \"%s\"\n", s.c_str(), sub.c_str());
  return ok;
}

static graph make_graph(size_t n, const std::vector<edge_id> &offs,
                        const std::vector<vertex_id> &edges) {
  graph g;
  g.n = n;
  g.m = edges.size();
  g.offsets = parlay::sequence<edge_id>(offs.begin(), offs.end());
  g.edges = parlay::sequence<vertex_id>(edges.begin(), edges.end());
  return g;
}

// 0 -> {1, 2, 4}, 1 -> {}, 2 -> {0}, 3 -> {3, 4}, 4 -> {1}
static graph small_graph() {
  return make_graph(5, {0, 3, 3, 4, 6, 7}, {1, 2, 4, 0, 3, 4, 1});
}

static graph random_graph(size_t n, size_t max_deg, uint64_t seed) {
  auto deg = parlay::tabulate(n, [&](size_t v) -> edge_id {
    return parlay::hash64(seed + v) % (max_deg + 1);
  });
  auto [offs, m] = parlay::scan(deg);
  graph g;
  g.n = n;
  g.m = m;
  g.offsets = std::move(offs);
  g.offsets.push_back(m);
  g.edges = parlay::tabulate(m, [&](size_t i) -> vertex_id {
    return static_cast<vertex_id>(
        parlay::hash64(seed ^ (i + 0x9e3779b97f4a7c15)) % n);
  });
  return g;
}

static std::string random_bytes(size_t len) {
  std::string s(len, '\0');
  for (size_t i = 0; i < len; i++)
    s[i] = static_cast<char>(parlay::hash64(i) & 0xff);
  return s;
}

static bool same_graph(const graph &a, const graph &b, const char *what) {
  bool ok =
      a.n == b.n && a.m == b.m && a.offsets == b.offsets && a.edges == b.edges;
  if (!ok)
    fprintf(stderr, "FAIL %s: graphs differ (n %zu vs %zu, m %zu vs %zu)\n",
            what, a.n, b.n, a.m, b.m);
  return ok;
}

// Little-endian file image built byte by byte, independent of the host's
// in-memory representation.
struct image {
  std::string bytes;
  void put(uint64_t x, int width) {
    for (int i = 0; i < width; i++)
      bytes += static_cast<char>((x >> (8 * i)) & 0xff);
  }
};

static uint64_t formula(uint64_t n, uint64_t m) {
  return 24 + 8 * (n + 1) + 4 * m;
}

static std::string make_image(uint64_t n, uint64_t m, uint64_t sizes,
                              const std::vector<uint64_t> &offs,
                              const std::vector<uint32_t> &edges) {
  image im;
  im.put(n, 8);
  im.put(m, 8);
  im.put(sizes, 8);
  for (uint64_t x : offs)
    im.put(x, 8);
  for (uint32_t x : edges)
    im.put(x, 4);
  return im.bytes;
}

static void write_file(const std::string &path, const std::string &bytes) {
  FILE *f = fopen(path.c_str(), "wb");
  if (!f || fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size() ||
      fclose(f) != 0) {
    fprintf(stderr, "cannot write %s\n", path.c_str());
    std::exit(2);
  }
}

static std::string read_file(const std::string &path) {
  std::string out;
  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return out;
  char buf[1 << 16];
  size_t k;
  do { // a short read means EOF or an error; do not read past it
    k = fread(buf, 1, sizeof(buf), f);
    out.append(buf, k);
  } while (k == sizeof(buf));
  fclose(f);
  return out;
}

static void round_trip(const graph &g, const char *name) {
  std::string path = tmp_path(name);
  vgc::write_bin(g, path);
  struct stat st;
  EXPECT(stat(path.c_str(), &st) == 0 &&
         static_cast<uint64_t>(st.st_size) == formula(g.n, g.m));
  EXPECT(!exists(path + ".tmp"));
  graph h = vgc::read_bin(path);
  EXPECT(same_graph(g, h, name));
}

static void test_small() {
  graph g = small_graph();
  EXPECT(vgc::graph_error(g).empty());
  round_trip(g, "small.bin");

  graph h = vgc::read_bin(tmp_path("small.bin"));
  EXPECT(h.degree(0) == 3 && h.degree(1) == 0 && h.degree(3) == 2);
  auto nb = h.neighbors(3);
  EXPECT(nb.size() == 2 && nb[0] == 3 && nb[1] == 4);
  EXPECT(h.neighbors(1).size() == 0);
}

static void test_clone() {
  graph g = small_graph();
  graph c = g.clone();
  EXPECT(same_graph(g, c, "clone"));
  c.edges[0] = 2;
  c.offsets[1] = 2;
  EXPECT(g.edges[0] == 1 && g.offsets[1] == 3);
  graph moved = std::move(c);
  EXPECT(moved.n == 5 && moved.m == 7 && moved.edges[0] == 2);
}

static void test_empty_and_isolated() {
  graph empty = make_graph(0, {0}, {});
  EXPECT(vgc::graph_error(empty).empty());
  round_trip(empty, "empty.bin");
  EXPECT(read_file(tmp_path("empty.bin")).size() == 32);

  EXPECT(vgc::graph_error(graph{}).empty());
  round_trip(graph{}, "default.bin");

  graph no_edges = make_graph(4, {0, 0, 0, 0, 0}, {});
  round_trip(no_edges, "no_edges.bin");

  // Vertices 0, 2, 3 and 6 (first and last included) are isolated.
  graph iso = make_graph(7, {0, 0, 2, 2, 2, 3, 4, 4}, {4, 5, 1, 1});
  round_trip(iso, "isolated.bin");
}

static void test_large() {
  // Large enough that offsets and edges span several 16 MiB I/O chunks.
  graph g = random_graph(size_t(1) << 21, 20, 42);
  EXPECT(g.m > (size_t(1) << 23));
  round_trip(g, "large.bin");
}

static void test_bytes() {
  // n = 3, m = 4: 0 -> {1, 2}, 1 -> {0}, 2 -> {1}
  const unsigned char known[] = {
      3,  0, 0, 0, 0, 0, 0, 0, // n
      4,  0, 0, 0, 0, 0, 0, 0, // m
      72, 0, 0, 0, 0, 0, 0, 0, // sizes = 24 + 8 * 4 + 4 * 4
      0,  0, 0, 0, 0, 0, 0, 0, // offsets
      2,  0, 0, 0, 0, 0, 0, 0, //
      3,  0, 0, 0, 0, 0, 0, 0, //
      4,  0, 0, 0, 0, 0, 0, 0, //
      1,  0, 0, 0, 2, 0, 0, 0, // edges
      0,  0, 0, 0, 1, 0, 0, 0, //
  };
  std::string bytes(reinterpret_cast<const char *>(known), sizeof(known));
  graph expect = make_graph(3, {0, 2, 3, 4}, {1, 2, 0, 1});

  write_file(tmp_path("known.bin"), bytes);
  EXPECT(same_graph(vgc::read_bin(tmp_path("known.bin")), expect, "known"));
  vgc::write_bin(expect, tmp_path("known_out.bin"));
  EXPECT(read_file(tmp_path("known_out.bin")) == bytes);

  // Multi-byte values: offsets past 255 and vertex ids past 65535.
  size_t n = 70000;
  std::vector<uint64_t> offs(n + 1);
  std::vector<uint32_t> edges;
  for (size_t v = 0; v < n; v++) {
    offs[v] = edges.size();
    if (v % 3 == 0)
      edges.push_back(static_cast<uint32_t>(n - 1 - v));
  }
  offs[n] = edges.size();
  std::string big =
      make_image(n, edges.size(), formula(n, edges.size()), offs, edges);
  graph g = make_graph(n, offs, edges);
  write_file(tmp_path("big_image.bin"), big);
  EXPECT(same_graph(vgc::read_bin(tmp_path("big_image.bin")), g, "big"));
  vgc::write_bin(g, tmp_path("big_out.bin"));
  EXPECT(read_file(tmp_path("big_out.bin")) == big);
}

// An odd chunk size puts chunk boundaries everywhere; random bytes make a
// dropped or misplaced byte visible.
static void test_parallel_io_chunks() {
  const uint64_t len = 1000003, off = 5, chunk = 4093;
  std::string src = random_bytes(len);
  std::string path = tmp_path("chunks.bin");
  int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  EXPECT(fd >= 0);
  EXPECT(vgc::detail::parallel_io(pwrite, fd, src.data(), len, off, chunk) ==
         0);
  std::string dst(len, '\0');
  EXPECT(vgc::detail::parallel_io(pread, fd, dst.data(), len, off, chunk) == 0);
  close(fd);
  std::string file = read_file(path);
  EXPECT(file.size() == off + len && file.compare(off, len, src) == 0);
  EXPECT(dst == src);
}

// Fake io functions drive parallel_io's retry and error paths. They read
// from src at the given offset and ignore fd.
static void test_parallel_io_faults() {
  const uint64_t len = 100003, chunk = 1000;
  const uint64_t chunks = (len + chunk - 1) / chunk, cap = 10 * chunks;
  std::string src = random_bytes(len);
  auto copy = [&](char *p, size_t k, off_t off) {
    memcpy(p, src.data() + off, k);
    return static_cast<ssize_t>(k);
  };
  auto run = [&](auto io, std::string &dst) {
    dst.assign(len, '\0');
    return vgc::detail::parallel_io(io, -1, dst.data(), len, 0, chunk);
  };
  std::string dst;

  auto short_io = [&](int, char *p, size_t k, off_t off) {
    return copy(p, std::min<size_t>(k, 1 + static_cast<size_t>(off) % 7), off);
  };
  EXPECT(run(short_io, dst) == 0 && dst == src);

  auto eintr_io = [&](int, char *p, size_t k, off_t off) -> ssize_t {
    thread_local unsigned t = 0;
    if (t++ % 2 == 0) {
      errno = EINTR;
      return -1;
    }
    return copy(p, k, off);
  };
  EXPECT(run(eintr_io, dst) == 0 && dst == src);

  // After cap calls the fakes succeed, so a retry bug fails instead of hanging.
  std::atomic<uint64_t> calls{0};
  auto eof_io = [&](int, char *p, size_t k, off_t off) -> ssize_t {
    return ++calls > cap ? copy(p, k, off) : 0;
  };
  EXPECT(run(eof_io, dst) == EIO && calls <= chunks);

  for (int code : {EIO, ENOSPC}) {
    calls = 0;
    auto fail_io = [&](int, char *p, size_t k, off_t off) -> ssize_t {
      if (++calls > cap)
        return copy(p, k, off);
      errno = code;
      return -1;
    };
    EXPECT(run(fail_io, dst) == code && calls <= chunks);
  }
}

static void test_graph_error() {
  std::vector<edge_id> offs = {0, 2, 3, 3, 5};
  std::vector<vertex_id> edges = {1, 2, 3, 0, 1};
  EXPECT(vgc::graph_error(make_graph(4, offs, edges)).empty());

  auto err = [&](size_t n, const std::vector<edge_id> &o,
                 const std::vector<vertex_id> &e) {
    return vgc::graph_error(make_graph(n, o, e));
  };
  EXPECT(has(err(4, {0, 2, 3, 5}, edges), "offsets has length 4"));
  EXPECT(has(err(4, {1, 2, 3, 3, 5}, edges), "offsets[0] = 1"));
  EXPECT(has(err(4, {0, 2, 3, 3, 4}, edges), "offsets[4] = 4, expected m"));
  EXPECT(has(err(4, {0, 3, 2, 3, 5}, edges), "decrease at index 2"));
  EXPECT(has(err(4, offs, {1, 2, 3, 4, 1}), "edges[3] = 4 (out-edge of "
                                            "vertex 3)"));
  graph g = make_graph(4, offs, edges);
  g.m = 6;
  EXPECT(has(vgc::graph_error(g), "edges has length 5"));

  // With several bad entries, the first one is reported.
  EXPECT(has(err(4, offs, {1, 9, 3, 7, 1}), "edges[1] = 9"));
  EXPECT(
      has(err(5, {0, 3, 2, 4, 1, 5}, {0, 1, 2, 3, 4}), "decrease at index 2"));

  // Same on a large graph, where the parallel search spans many blocks.
  graph r = random_graph(size_t(1) << 20, 8, 7);
  size_t e1 = r.m / 3, e2 = r.m / 2, e3 = r.m - 10;
  r.edges[e3] = static_cast<vertex_id>(r.n);
  r.edges[e2] = static_cast<vertex_id>(r.n + 1);
  r.edges[e1] = static_cast<vertex_id>(r.n + 2);
  EXPECT(has(vgc::graph_error(r),
             "edges[" + std::to_string(e1) + "] = " + std::to_string(r.n + 2)));
  size_t v1 = r.n / 4, v2 = 3 * r.n / 4;
  r.offsets[v2] = r.offsets[v2 + 1] + 1;
  r.offsets[v1] = r.offsets[v1 + 1] + 1;
  EXPECT(has(vgc::graph_error(r),
             "decrease at index " + std::to_string(v1 + 1) + ":"));
}

static std::string quote(const std::string &s) { return "'" + s + "'"; }

// Runs `self args` (with a timeout) and expects exit status 1 with an
// "ERROR: " message containing want.
static void expect_fail(const char *name, const std::string &args,
                        const std::string &want) {
  std::string cmd = "timeout 20 " + quote(self_path) + " " + args + " 2>&1";
  FILE *p = popen(cmd.c_str(), "r");
  if (!p) {
    fprintf(stderr, "FAIL %s: popen failed\n", name);
    failures++;
    return;
  }
  std::string out;
  char buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof(buf), p)) > 0)
    out.append(buf, k);
  int st = pclose(p);
  int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  bool ok = code == 1 && out.rfind("ERROR: ", 0) == 0 && has(out, want);
  if (!out.empty() && out.back() == '\n')
    out.pop_back();
  printf("  %-18s exit %d: %s\n", name, code, out.c_str());
  if (!ok) {
    fprintf(stderr, "FAIL %s: expected exit 1 and a message with \"%s\"\n",
            name, want.c_str());
    failures++;
  }
}

static void expect_reject(const char *name, const std::string &path,
                          const std::string &want) {
  expect_fail(name, "--read " + quote(path), want);
}

static void test_reject() {
  std::vector<uint64_t> offs = {0, 2, 3, 3, 5};
  std::vector<uint32_t> edges = {1, 2, 3, 0, 1};
  uint64_t size = formula(4, 5);
  std::string good = make_image(4, 5, size, offs, edges);
  EXPECT(good.size() == size);

  struct bad_case {
    const char *name;
    std::string bytes;
    std::string want;
  };
  const uint64_t big_n = uint64_t(1) << 32, big_m = uint64_t(1) << 62;
  std::vector<bad_case> cases = {
      {"truncated", good.substr(0, good.size() - 3), "(truncated)"},
      {"short-header", good.substr(0, 16), "too small for the header"},
      {"trailing", good + std::string(4, '\0'), "(trailing data)"},
      {"wrong-sizes", make_image(4, 5, size + 4, offs, edges),
       "header sizes = " + std::to_string(size + 4)},
      {"non-monotone", make_image(4, 5, size, {0, 3, 2, 3, 5}, edges),
       "offsets decrease at index 2"},
      {"offset0", make_image(4, 5, size, {1, 2, 3, 3, 5}, edges),
       "offsets[0] = 1"},
      {"offset-n-not-m", make_image(4, 5, size, {0, 2, 3, 3, 4}, edges),
       "offsets[n] = offsets[4] = 4, expected m = 5"},
      {"edge-target>=n", make_image(4, 5, size, offs, {1, 2, 4, 0, 1}),
       "edges[2] = 4"},
      {"n-too-large", make_image(big_n, 0, formula(big_n, 0), {}, {}),
       "exceeds the 32-bit vertex id range"},
      {"m-overflow", make_image(4, big_m, formula(4, big_m), offs, edges),
       "is too large"},
  };
  for (auto &c : cases) {
    std::string path = tmp_path(std::string("bad_") + c.name + ".bin");
    write_file(path, c.bytes);
    expect_reject(c.name, path, c.want);
  }
  expect_reject("missing-file", tmp_path("does_not_exist.bin"), "cannot open");
  expect_reject("directory", tmp_dir, "not a regular file");
  std::string fifo = tmp_path("fifo");
  EXPECT(mkfifo(fifo.c_str(), 0644) == 0);
  expect_reject("fifo", fifo, "not a regular file");

  // check = false skips the O(n + m) pass but keeps the size checks.
  graph g = vgc::read_bin(tmp_path("bad_non-monotone.bin"), false);
  EXPECT(g.n == 4 && g.m == 5 && g.offsets[1] == 3);
}

static void test_write_failure() {
  // A write that fails partway (file size limit) must leave the existing
  // target untouched and remove its temporary file.
  std::string path = tmp_path("keep.bin");
  vgc::write_bin(make_graph(1, {0, 0}, {}), path);
  std::string before = read_file(path);
  expect_fail("write-efbig", "--write " + quote(path) + " 64",
              "write failed: File too large");
  EXPECT(read_file(path) == before);
  EXPECT(!exists(path + ".tmp"));

  // rename() onto a directory fails after all data is written.
  std::string dir = tmp_path("dir_target");
  EXPECT(mkdir(dir.c_str(), 0755) == 0);
  expect_fail("write-onto-dir", "--write " + quote(dir),
              "write failed: Is a directory");
  EXPECT(!exists(dir + ".tmp"));
}

static void remove_tmp_dir() {
  std::string cmd = "rm -rf " + quote(tmp_dir);
  if (system(cmd.c_str()) != 0)
    fprintf(stderr, "warning: could not remove %s\n", tmp_dir.c_str());
}

int main(int argc, char **argv) {
  if (argc == 3 && strcmp(argv[1], "--read") == 0) {
    graph g = vgc::read_bin(argv[2]);
    printf("accepted: n = %zu, m = %zu\n", g.n, g.m);
    return 0;
  }
  if ((argc == 3 || argc == 4) && strcmp(argv[1], "--write") == 0) {
    if (argc == 4) {
      signal(SIGXFSZ, SIG_IGN);
      rlim_t lim = strtoull(argv[3], nullptr, 10);
      struct rlimit rl = {lim, lim};
      setrlimit(RLIMIT_FSIZE, &rl);
    }
    vgc::write_bin(small_graph(), argv[2]);
    printf("written\n");
    return 0;
  }

  char exe[4096];
  ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  char dir[] = "/tmp/test_graph_io.XXXXXX";
  if (len <= 0 || !mkdtemp(dir)) {
    fprintf(stderr, "setup failed: %s\n", strerror(errno));
    return 2;
  }
  tmp_dir = dir;
  atexit(remove_tmp_dir);
  exe[len] = '\0';
  self_path = exe;

  test_small();
  test_clone();
  test_empty_and_isolated();
  test_bytes();
  test_parallel_io_chunks();
  test_parallel_io_faults();
  test_graph_error();
  test_large();
  printf("expected failures:\n");
  test_reject();
  test_write_failure();

  if (failures > 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("all graph_io tests passed\n");
  return 0;
}
