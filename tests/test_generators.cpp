// test_generators.cpp
//
// Tests for generators.h and the gen CLI (run from this binary's directory).
// Sizes that must be rejected are run by re-invoking this binary as
// `test_generators --chain <n>` or `--grid <rows> <cols>`.
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "generators.h"
#include "graph.h"
#include "graph_io.h"

using vgc::graph;
using vgc::vertex_id;
using adj_list = std::vector<std::vector<vertex_id>>;
using u128 = unsigned __int128;

static int failures = 0;
static std::string self_path;

#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                              \
    }                                                                          \
  } while (0)

static std::string chain_name(size_t n, bool directed) {
  return "chain " + std::to_string(n) + (directed ? " directed" : "");
}

static std::string grid_name(size_t rows, size_t cols, bool directed) {
  return "grid " + std::to_string(rows) + "x" + std::to_string(cols) +
         (directed ? " directed" : "");
}

static std::string str(const std::vector<vertex_id>& l) {
  std::string s = "{";
  for (size_t i = 0; i < l.size(); i++)
    s += (i ? ", " : "") + std::to_string(l[i]);
  return s + "}";
}

static bool fail(const std::string& what, const std::string& msg) {
  fprintf(stderr, "FAIL %s: %s\n", what.c_str(), msg.c_str());
  failures++;
  return false;
}

// graph_error() is empty, and every neighbor list is strictly increasing,
// free of self-loops, and (if directed) only goes to larger ids.
static bool well_formed(const graph& g, bool directed,
                        const std::string& what) {
  std::string err = vgc::graph_error(g);
  if (!err.empty())
    return fail(what, "graph_error: " + err);
  for (size_t v = 0; v < g.n; v++) {
    auto nb = g.neighbors(static_cast<vertex_id>(v));
    for (size_t i = 0; i < nb.size(); i++)
      if (nb[i] == v || (i > 0 && nb[i - 1] >= nb[i]) ||
          (directed && nb[i] < v))
        return fail(what, "bad neighbor list N(" + std::to_string(v) +
                              ") = " + str({nb.begin(), nb.end()}));
  }
  return true;
}

static adj_list to_adj(const graph& g) {
  adj_list a(g.n);
  for (size_t v = 0; v < g.n; v++) {
    auto nb = g.neighbors(static_cast<vertex_id>(v));
    a[v].assign(nb.begin(), nb.end());
  }
  return a;
}

static void expect_adj(const graph& g, bool directed, const adj_list& want,
                       const std::string& what) {
  if (!well_formed(g, directed, what))
    return;
  if (g.n != want.size()) {
    fail(what, "n = " + std::to_string(g.n) + ", expected " +
                   std::to_string(want.size()));
    return;
  }
  adj_list got = to_adj(g);
  for (size_t v = 0; v < g.n; v++)
    if (got[v] != want[v]) {
      fail(what, "N(" + std::to_string(v) + ") = " + str(got[v]) +
                     ", expected " + str(want[v]));
      return;
    }
}

// Sequential reference built from the edge rule alone: (r, c) -> (r, c + 1)
// and (r, c) -> (r + 1, c), plus the reverse edges unless directed.
static adj_list reference_grid(size_t rows, size_t cols, bool directed) {
  adj_list a(rows * cols);
  auto link = [&](size_t u, size_t v) {
    a[u].push_back(static_cast<vertex_id>(v));
    if (!directed)
      a[v].push_back(static_cast<vertex_id>(u));
  };
  for (size_t r = 0; r < rows; r++)
    for (size_t c = 0; c < cols; c++) {
      size_t v = r * cols + c;
      if (c + 1 < cols)
        link(v, v + 1);
      if (r + 1 < rows)
        link(v, v + cols);
    }
  for (auto& l : a)
    std::sort(l.begin(), l.end());
  return a;
}

static size_t grid_m(size_t rows, size_t cols, bool directed) {
  if (rows == 0 || cols == 0)
    return 0;
  return (directed ? 1 : 2) * (rows * (cols - 1) + cols * (rows - 1));
}

static std::string str128(u128 x) {
  std::string s;
  do {
    s.insert(s.begin(), static_cast<char>('0' + static_cast<int>(x % 10)));
    x /= 10;
  } while (x != 0);
  return s;
}

// rows * (cols - 1) horizontal and cols * (rows - 1) vertical edges, stored
// once if directed and twice if symmetric. rows, cols >= 1.
static u128 ref_edges(u128 rows, u128 cols, bool directed) {
  return u128(directed ? 1 : 2) * (rows * (cols - 1) + cols * (rows - 1));
}

// Offset of vertex v = r * cols + c, counting each edge once per endpoint
// before v (only its smaller endpoint if directed).
static u128 ref_offset(u128 r, u128 c, u128 rows, u128 cols, bool directed) {
  u128 v = r * cols + c;
  // Vertical edges are u - (u + cols) for u < (rows - 1) * cols.
  auto vert = [&](u128 x) { return std::min(x, (rows - 1) * cols); };
  u128 left = r * (cols - 1) + c;
  u128 right = r * (cols - 1) + (c > 0 ? c - 1 : 0);
  u128 up = vert(v);
  u128 down = vert(v >= cols ? v - cols : 0);
  return directed ? left + up : left + right + up + down;
}

static void expect_size(const graph& g, size_t n, size_t m,
                        const std::string& what) {
  if (g.n != n || g.m != m)
    fail(what, "n = " + std::to_string(g.n) + ", m = " + std::to_string(g.m) +
                   ", expected n = " + std::to_string(n) +
                   ", m = " + std::to_string(m));
}

// u in N(v) iff v in N(u), given sorted neighbor lists.
static void expect_symmetric(const graph& g, const std::string& what) {
  for (size_t v = 0; v < g.n; v++)
    for (vertex_id u : g.neighbors(static_cast<vertex_id>(v))) {
      auto nb = g.neighbors(u);
      if (!std::binary_search(nb.begin(), nb.end(), v)) {
        fail(what, "edge " + std::to_string(v) + " -> " + std::to_string(u) +
                       " has no reverse");
        return;
      }
    }
}

// Largest BFS distance from vertex 0; fails if some vertex is unreachable.
static size_t eccentricity0(const graph& g, const std::string& what) {
  std::vector<size_t> dist(g.n, SIZE_MAX);
  std::vector<vertex_id> queue = {0};
  dist[0] = 0;
  for (size_t i = 0; i < queue.size(); i++)
    for (vertex_id u : g.neighbors(queue[i]))
      if (dist[u] == SIZE_MAX) {
        dist[u] = dist[queue[i]] + 1;
        queue.push_back(u);
      }
  if (queue.size() != g.n)
    fail(what, "only " + std::to_string(queue.size()) + " of " +
                   std::to_string(g.n) + " vertices reachable from 0");
  return dist[queue.back()];
}

static void test_small() {
  for (bool d : {false, true}) {
    expect_adj(vgc::chain(0, d), d, {}, chain_name(0, d));
    expect_adj(vgc::chain(1, d), d, adj_list(1), chain_name(1, d));
    expect_adj(vgc::grid(1, 1, d), d, adj_list(1), grid_name(1, 1, d));
    expect_adj(vgc::grid(0, 0, d), d, {}, grid_name(0, 0, d));
    expect_adj(vgc::grid(0, 7, d), d, {}, grid_name(0, 7, d));
    expect_adj(vgc::grid(7, 0, d), d, {}, grid_name(7, 0, d));
  }

  expect_adj(vgc::chain(2), false, {{1}, {0}}, "chain 2");
  expect_adj(vgc::chain(2, true), true, {{1}, {}}, "chain 2 directed");
  expect_adj(vgc::chain(5), false, {{1}, {0, 2}, {1, 3}, {2, 4}, {3}},
             "chain 5");
  expect_adj(vgc::chain(5, true), true, {{1}, {2}, {3}, {4}, {}},
             "chain 5 directed");

  // 1 x 4 and 4 x 1 are both the path 0 - 1 - 2 - 3.
  adj_list path4 = {{1}, {0, 2}, {1, 3}, {2}};
  adj_list path4_dir = {{1}, {2}, {3}, {}};
  expect_adj(vgc::grid(1, 4), false, path4, "grid 1x4");
  expect_adj(vgc::grid(1, 4, true), true, path4_dir, "grid 1x4 directed");
  expect_adj(vgc::grid(4, 1), false, path4, "grid 4x1");
  expect_adj(vgc::grid(4, 1, true), true, path4_dir, "grid 4x1 directed");

  // 0 1 2
  // 3 4 5
  expect_adj(vgc::grid(2, 3), false,
             {{1, 3}, {0, 2, 4}, {1, 5}, {0, 4}, {1, 3, 5}, {2, 4}},
             "grid 2x3");
  expect_adj(vgc::grid(2, 3, true), true, {{1, 3}, {2, 4}, {5}, {4}, {5}, {}},
             "grid 2x3 directed");

  // 0 1 2
  // 3 4 5
  // 6 7 8
  expect_adj(vgc::grid(3, 3), false,
             {{1, 3},
              {0, 2, 4},
              {1, 5},
              {0, 4, 6},
              {1, 3, 5, 7},
              {2, 4, 8},
              {3, 7},
              {4, 6, 8},
              {5, 7}},
             "grid 3x3");
  expect_adj(vgc::grid(3, 3, true), true,
             {{1, 3}, {2, 4}, {5}, {4, 6}, {5, 7}, {8}, {7}, {8}, {}},
             "grid 3x3 directed");
}

// Closed-form n and m, and agreement with the reference, for all small shapes.
static void test_formulas() {
  for (bool d : {false, true}) {
    for (size_t n = 0; n <= 40; n++) {
      graph g = vgc::chain(n, d);
      std::string what = chain_name(n, d);
      expect_size(g, n, n == 0 ? 0 : (d ? 1 : 2) * (n - 1), what);
      expect_adj(g, d, reference_grid(1, n, d), what);
    }
    for (size_t rows = 0; rows <= 9; rows++)
      for (size_t cols = 0; cols <= 9; cols++) {
        graph g = vgc::grid(rows, cols, d);
        std::string what = grid_name(rows, cols, d);
        expect_size(g, rows * cols, grid_m(rows, cols, d), what);
        expect_adj(g, d, reference_grid(rows, cols, d), what);
        if (!d)
          expect_symmetric(g, what);
        if (g.n > 0 && g.m != ref_edges(rows, cols, d))
          fail(what, "m differs from the 128-bit reference");
        for (size_t v = 0; v < g.n; v++)
          if (g.offsets[v] != ref_offset(v / cols, v % cols, rows, cols, d)) {
            fail(what, "offsets[" + std::to_string(v) +
                           "] differs from the 128-bit reference");
            break;
          }
      }
  }
}

// grid_fits, grid_edges and grid_offset at sizes too large to allocate,
// against the 128-bit reference.
static void test_arithmetic() {
  const size_t max_n = UINT32_MAX;
  struct shape {
    size_t rows, cols;
  };
  const shape shapes[] = {{65535, 65537},  {65537, 65535},
                          {65536, 65536},  {1, max_n},
                          {max_n, 1},      {1, max_n + 1},
                          {max_n + 1, 1},  {2, 2147483647},
                          {2147483647, 2}, {2, 2147483648},
                          {40000, 40000},  {0, SIZE_MAX},
                          {SIZE_MAX, 0},   {max_n + 1, max_n + 1},
                          {SIZE_MAX, 2},   {SIZE_MAX, SIZE_MAX}};
  for (const shape& s : shapes) {
    size_t rows = s.rows, cols = s.cols;
    bool fits = u128(rows) * cols <= max_n;
    if (vgc::detail::grid_fits(rows, cols) != fits)
      fail(grid_name(rows, cols, false),
           std::string("grid_fits should be ") + (fits ? "true" : "false"));
    if (!fits || rows == 0 || cols == 0)
      continue;
    for (bool d : {false, true}) {
      std::string what = grid_name(rows, cols, d);
      u128 m = ref_edges(rows, cols, d);
      uint64_t got = vgc::detail::grid_edges(rows, cols, d);
      if (got != m)
        fail(what,
             "grid_edges = " + std::to_string(got) + ", expected " + str128(m));
      u128 last_deg = d ? 0 : u128(rows > 1) + u128(cols > 1);
      EXPECT(ref_offset(rows - 1, cols - 1, rows, cols, d) + last_deg == m);

      // First and last vertex, both sides of row boundaries, and middles.
      // Out-of-range samples (unsigned wrap-around) are skipped.
      size_t rs[] = {0, 1, rows / 2 - 1, rows / 2, rows - 2, rows - 1};
      size_t cs[] = {0, 1, cols / 2, cols - 2, cols - 1};
      for (size_t r : rs)
        for (size_t c : cs) {
          if (r >= rows || c >= cols)
            continue;
          u128 want = ref_offset(r, c, rows, cols, d);
          got = vgc::detail::grid_offset(r, c, rows, cols, d);
          if (got != want)
            fail(what, "grid_offset(" + std::to_string(r) + ", " +
                           std::to_string(c) + ") = " + std::to_string(got) +
                           ", expected " + str128(want));
        }
    }
  }
}

static void test_mid() {
  struct shape {
    size_t rows, cols;
  };
  for (shape s : {shape{37, 53}, shape{128, 128}, shape{1, 1000},
                  shape{1000, 1}, shape{2, 500}, shape{500, 2}}) {
    graph sym = vgc::grid(s.rows, s.cols);
    graph dir = vgc::grid(s.rows, s.cols, true);
    std::string ws = grid_name(s.rows, s.cols, false);
    std::string wd = grid_name(s.rows, s.cols, true);
    expect_adj(sym, false, reference_grid(s.rows, s.cols, false), ws);
    expect_adj(dir, true, reference_grid(s.rows, s.cols, true), wd);
    expect_symmetric(sym, ws);

    // The directed grid is the symmetric one restricted to u -> v with u < v.
    adj_list up = to_adj(sym);
    for (size_t v = 0; v < up.size(); v++)
      up[v].erase(std::remove_if(up[v].begin(), up[v].end(),
                                 [&](vertex_id u) { return u < v; }),
                  up[v].end());
    expect_adj(dir, true, up, wd + " vs filtered symmetric");

    size_t diam = s.rows + s.cols - 2;
    EXPECT(eccentricity0(sym, ws) == diam);
    EXPECT(eccentricity0(dir, wd) == diam);
  }
  EXPECT(eccentricity0(vgc::chain(1000), "chain 1000") == 999);
  EXPECT(eccentricity0(vgc::chain(1000, true), "chain 1000 directed") == 999);
}

static void test_large() {
  const size_t rows = 2000, cols = 3000, n = rows * cols;
  for (bool d : {false, true}) {
    graph g = vgc::grid(rows, cols, d);
    std::string what = grid_name(rows, cols, d);
    expect_size(g, n, grid_m(rows, cols, d), what);
    well_formed(g, d, what);
    if (!d)
      expect_symmetric(g, what);

    std::vector<size_t> hist(5);
    for (size_t v = 0; v < g.n; v++)
      hist[std::min<size_t>(4, g.degree(static_cast<vertex_id>(v)))]++;
    size_t border = 2 * (rows - 2) + 2 * (cols - 2);
    std::vector<size_t> want =
        d ? std::vector<size_t>{1, rows + cols - 2, (rows - 1) * (cols - 1), 0,
                                0}
          : std::vector<size_t>{0, 0, 4, border, n - 4 - border};
    for (size_t k = 0; k < 5; k++)
      if (hist[k] != want[k])
        fail(what, std::to_string(hist[k]) + " vertices of degree " +
                       std::to_string(k) + ", expected " +
                       std::to_string(want[k]));
  }

  // Every neighbor list of a long chain, checked against i - 1 and i + 1.
  const size_t len = 5000000;
  for (bool d : {false, true}) {
    graph g = vgc::chain(len, d);
    std::string what = chain_name(len, d);
    expect_size(g, len, (d ? 1 : 2) * (len - 1), what);
    for (size_t v = 0; v < len; v++) {
      std::vector<vertex_id> want;
      if (!d && v > 0)
        want.push_back(static_cast<vertex_id>(v - 1));
      if (v + 1 < len)
        want.push_back(static_cast<vertex_id>(v + 1));
      auto nb = g.neighbors(static_cast<vertex_id>(v));
      if (!std::equal(nb.begin(), nb.end(), want.begin(), want.end())) {
        fail(what, "wrong N(" + std::to_string(v) + ")");
        break;
      }
    }
  }
}

static void test_round_trip() {
  char dir[] = "/tmp/test_generators.XXXXXX";
  if (!mkdtemp(dir)) {
    fail("round trip", std::string("mkdtemp: ") + strerror(errno));
    return;
  }
  std::string path = std::string(dir) + "/grid.bin";
  graph g = vgc::grid(300, 200);
  vgc::write_bin(g, path);
  graph h = vgc::read_bin(path);
  EXPECT(h.n == g.n && h.m == g.m);
  EXPECT(h.offsets == g.offsets && h.edges == g.edges);
  EXPECT(unlink(path.c_str()) == 0 && rmdir(dir) == 0);
}

// Runs `cmd args` through the shell and expects exit status 1 with an
// "ERROR: " message containing want.
static void expect_fail(const std::string& cmd, const std::string& args,
                        const std::string& want) {
  FILE* p = popen((cmd + " " + args + " 2>&1").c_str(), "r");
  if (!p) {
    fail(args, "popen failed");
    return;
  }
  std::string out;
  char buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof(buf), p)) > 0)
    out.append(buf, k);
  int st = pclose(p);
  int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  std::string line = out.substr(0, out.find('\n'));
  printf("  %-30s exit %d: %s\n", args.c_str(), code, line.c_str());
  if (code != 1 || out.rfind("ERROR: ", 0) != 0 ||
      out.find(want) == std::string::npos)
    fail(args, "expected exit 1 and a message with \"" + want + "\"");
}

static void test_reject() {
  std::string self = "timeout 20 '" + self_path + "'";
  expect_fail(self, "--chain 4294967296", "chain: n = 4294967296 exceeds");
  expect_fail(self, "--chain 18446744073709551615", "exceeds");
  expect_fail(self, "--grid 65536 65536",
              "grid: 65536 x 65536 vertices exceed");
  expect_fail(self, "--grid 1 4294967296", "exceed");
  expect_fail(self, "--grid 4294967296 1", "exceed");
  // rows * cols wraps around to 0 in 64 bits.
  expect_fail(self, "--grid 4294967296 4294967296", "exceed");
  expect_fail(self, "--grid 18446744073709551615 18446744073709551615",
              "exceed");
}

static size_t count_entries(const std::string& path) {
  DIR* dir = opendir(path.c_str());
  if (!dir)
    return SIZE_MAX;
  size_t k = 0;
  while (dirent* e = readdir(dir))
    if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
      k++;
  closedir(dir);
  return k;
}

// Runs `cmd args -o file` in dir and expects it to write want.
static void expect_gen(const std::string& cmd, const std::string& dir,
                       const std::string& args, const std::string& file,
                       const graph& want) {
  int st = system((cmd + " " + args + " -o " + file + " > /dev/null").c_str());
  std::string path = dir + "/" + file;
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || access(path.c_str(), F_OK)) {
    fail("gen " + args, "did not write " + file);
    return;
  }
  graph g = vgc::read_bin(path);
  if (g.n != want.n || g.offsets != want.offsets || g.edges != want.edges)
    fail("gen " + args, "wrote a different graph than the generator");
}

// Bad command lines must fail without writing anything; good ones must write
// the generator's graph.
static void test_gen_cli() {
  std::string gen = self_path.substr(0, self_path.rfind('/') + 1) + "gen";
  char tmp[] = "/tmp/test_generators.XXXXXX";
  if (access(gen.c_str(), X_OK) != 0 || !mkdtemp(tmp)) {
    fail("gen", "cannot run " + gen + " (build all targets)");
    return;
  }
  std::string dir = tmp;
  std::string cmd = "cd '" + dir + "' && timeout 20 '" + gen + "'";
  // The exact spelling of an option of gen is never a value.
  expect_fail(cmd, "--type chain -n 3 -o --directed", "missing value for -o");
  expect_fail(cmd, "--type chain -n 3 -o -n", "missing value for -o");
  expect_fail(cmd, "--type chain -n -o a.bin", "missing value for -n");
  expect_fail(cmd, "--type chain -n 3 -o --rows", "missing value for -o");
  expect_fail(cmd, "--type grid --rows 2 --cols -o a.bin",
              "missing value for --cols");
  // Any other spelling of a key is an unknown option.
  expect_fail(cmd, "--type chain -n 3 -rows 2 -o a.bin",
              "unknown option '-rows'\n");
  expect_fail(cmd, "-type chain -n 3 -o a.bin", "unknown option '-type'\n");
  // Valid options that do not go with --type.
  expect_fail(cmd, "--type chain -n 3 --rows 2 -o a.bin",
              "--rows is not valid with --type chain\nusage: gen");
  expect_fail(cmd, "--type chain -n 3 --cols 2 -o a.bin",
              "--cols is not valid with --type chain\n");
  expect_fail(cmd, "--type grid --rows 2 --cols 2 -n 3 -o a.bin",
              "-n is not valid with --type grid\n");
  expect_fail(cmd, "--type grid --rows 2 -o a.bin", "missing --cols\n");
  expect_fail(cmd, "-n 3 -o a.bin", "missing --type\n");
  expect_fail(cmd, "--type ring -o a.bin", "unknown --type 'ring'\n");
  expect_fail(cmd, "--type chain -n 3",
              "missing -o\nusage: gen --type chain -n <n> [--directed]");
  EXPECT(count_entries(dir) == 0);

  expect_gen(cmd, dir, "--type grid --rows 3 --cols 4 --directed", "g.bin",
             vgc::grid(3, 4, true));
  expect_gen(cmd, dir, "--type chain -n 5 --directed", "c.bin",
             vgc::chain(5, true));
  expect_gen(cmd, dir, "--type chain -n 5", "s.bin", vgc::chain(5));
  // Not exactly an option of gen, so -rows is the output file name.
  expect_gen(cmd, dir, "--type chain -n 3", "-rows", vgc::chain(3));
  EXPECT(count_entries(dir) == 4);
  if (system(("rm -rf '" + dir + "'").c_str()) != 0)
    fprintf(stderr, "warning: could not remove %s\n", dir.c_str());
}

int main(int argc, char** argv) {
  if (argc == 3 && strcmp(argv[1], "--chain") == 0) {
    graph g = vgc::chain(strtoull(argv[2], nullptr, 10));
    printf("accepted: n = %zu, m = %zu\n", g.n, g.m);
    return 0;
  }
  if (argc == 4 && strcmp(argv[1], "--grid") == 0) {
    graph g = vgc::grid(strtoull(argv[2], nullptr, 10),
                        strtoull(argv[3], nullptr, 10));
    printf("accepted: n = %zu, m = %zu\n", g.n, g.m);
    return 0;
  }

  char exe[4096];
  ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (len <= 0) {
    fprintf(stderr, "setup failed: %s\n", strerror(errno));
    return 2;
  }
  exe[len] = '\0';
  self_path = exe;

  test_small();
  test_formulas();
  test_arithmetic();
  test_mid();
  test_large();
  test_round_trip();
  printf("expected failures:\n");
  test_reject();
  printf("expected gen failures:\n");
  test_gen_cli();

  if (failures > 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("all generator tests passed\n");
  return 0;
}
