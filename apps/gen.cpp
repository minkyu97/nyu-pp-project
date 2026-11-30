// gen.cpp
//
// Writes a generated graph in .bin format:
//   gen --type chain -n <n> [--directed] -o <out.bin>
//   gen --type grid --rows <rows> --cols <cols> [--directed] -o <out.bin>
#include <cstddef>
#include <cstdio>
#include <string>

#include "benchmark.h"
#include "generators.h"
#include "graph.h"
#include "graph_io.h"

static const char* usage =
    "usage: gen --type chain -n <n> [--directed] -o <out.bin>\n"
    "       gen --type grid --rows <rows> --cols <cols> [--directed]"
    " -o <out.bin>";

static size_t need_size(const std::string& key) {
  if (!benchmark::find_value(key))
    benchmark::usage_error("missing " + benchmark::option_name(key));
  return benchmark::parse<size_t>(key, 0);
}

int main(int argc, char** argv) {
  benchmark::init(argc, argv);
  benchmark::set_usage(usage);
  // --type is a value key for both types, so it can be read before the check.
  // The other type's options are reserved: rejected without a "did you mean"
  // and never taken as a value (-o --rows).
  std::string type = benchmark::parse<std::string>("type", "");
  bool directed = benchmark::has_flag("directed");
  size_t n = 0, rows = 0, cols = 0;
  if (type == "chain") {
    benchmark::check_args({"type", "n", "o"}, {"directed"}, {"rows", "cols"});
    n = need_size("n");
  } else if (type == "grid") {
    benchmark::check_args({"type", "rows", "cols", "o"}, {"directed"}, {"n"});
    rows = need_size("rows");
    cols = need_size("cols");
  } else {
    // A bad command line (-type chain) is reported before the missing --type.
    benchmark::check_args({"type", "n", "rows", "cols", "o"}, {"directed"});
    benchmark::usage_error(type.empty() ? "missing --type"
                                        : "unknown --type '" + type + "'");
  }
  std::string out = benchmark::parse<std::string>("o", "");
  if (out.empty())
    benchmark::usage_error("missing -o");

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
