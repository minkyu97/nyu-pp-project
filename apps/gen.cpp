// gen.cpp
//
// Writes a generated graph in .bin format:
//   gen -type chain -n <n> [--directed] -o <out.bin>
//   gen -type grid -rows <rows> -cols <cols> [--directed] -o <out.bin>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "benchmark.h"
#include "die.h"
#include "generators.h"
#include "graph.h"
#include "graph_io.h"

static const char *usage =
    "usage: gen -type chain -n <n> [--directed] -o <out.bin>\n"
    "       gen -type grid -rows <rows> -cols <cols> [--directed] -o <out.bin>";

[[noreturn]] static void fail(const std::string &msg) {
  vgc::die(msg + "\n" + usage);
}

// Dies unless every argument is --directed or "-key value" with key in keys,
// where value is not itself an option of gen.
static void check_args(const std::vector<std::string> &keys) {
  const std::vector<std::string> all = {"type", "n", "rows", "cols", "o"};
  auto is_key = [](const std::string &s, const std::vector<std::string> &ks) {
    return s.size() >= 2 && s[0] == '-' &&
           std::find(ks.begin(), ks.end(), s.substr(1)) != ks.end();
  };
  const auto &a = benchmark::args_storage();
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] == "--directed")
      continue;
    if (!is_key(a[i], keys))
      fail("unknown option '" + a[i] + "'");
    if (i + 1 == a.size() || a[i + 1] == "--directed" ||
        is_key(a[i + 1], all))
      fail("missing value for " + a[i]);
    i++;
  }
}

static size_t need_size(const std::string &key) {
  if (!benchmark::find_value(key))
    fail("missing -" + key);
  return benchmark::parse<size_t>(key, 0);
}

int main(int argc, char **argv) {
  benchmark::init(argc, argv);
  std::string type = benchmark::parse<std::string>("type", "");
  bool directed = benchmark::has_flag("directed");
  size_t n = 0, rows = 0, cols = 0;
  if (type == "chain") {
    check_args({"type", "n", "o"});
    n = need_size("n");
  } else if (type == "grid") {
    check_args({"type", "rows", "cols", "o"});
    rows = need_size("rows");
    cols = need_size("cols");
  } else {
    fail(type.empty() ? "missing -type" : "unknown -type '" + type + "'");
  }
  std::string out = benchmark::parse<std::string>("o", "");
  if (out.empty())
    fail("missing -o");

  auto t0 = benchmark::clock::now();
  vgc::graph g = type == "chain" ? vgc::chain(n, directed)
                                 : vgc::grid(rows, cols, directed);
  double gen_time = benchmark::seconds_since(t0);
  t0 = benchmark::clock::now();
  vgc::write_bin(g, out);
  double write_time = benchmark::seconds_since(t0);

  printf("type %s (%s)\n", type.c_str(), directed ? "directed" : "symmetric");
  printf("n %zu\n", g.n);
  printf("m %zu\n", g.m);
  printf("generate %.6fs\n", gen_time);
  printf("write %.6fs\n", write_time);
  printf("output %s\n", out.c_str());
  return 0;
}
