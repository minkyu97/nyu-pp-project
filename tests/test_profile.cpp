// test_profile.cpp
//
// Runs vgc_profile from this binary's directory on small graphs written to
// the temporary directory, for every implementation at 1 and 3 workers, and
// checks that its output is consistent: the run's result passes the check,
// the rounds are bfs_seq's levels (frontier, reach-frontier) or at most
// them (the VGC ones), span <= work <= workers * time, the stretches of
// --rounds-out add up to the run's work, span and forks, and --grain-out
// counts one sub-dag per fork. Also that it rejects bad arguments, and that
// it picks the same default source as bench, whose max_degree_vertex is a
// separate copy of the rule in src/source.h.
// test_profile_vertex checks the measured work and span themselves.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "generators.h"
#include "graph.h"
#include "graph_io.h"
#include "graph_testing.h"
#include "source.h"
#include "testing.h"

using vgc::Graph;
using vgc::VertexId;
using vgc::testing::expect_died;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::run_child;
using vgc::testing::self_path;
using vgc::testing::Stdout;
using vgc::testing::tmp_path;

namespace {

const std::string PROFILE =
    self_path().substr(0, self_path().rfind('/') + 1) + "vgc_profile";
const std::string BENCH =
    self_path().substr(0, self_path().rfind('/') + 1) + "bench";
const char* const IMPLS[] = {"frontier", "reach-frontier", "reach-vgc",
                             "bfs-vgc"};

using Lines = std::vector<std::pair<std::string, std::string>>;

Lines parse(const std::string& out) {
  Lines lines;
  std::istringstream in(out);
  for (std::string line; std::getline(in, line);) {
    size_t sp = line.find(' ');
    lines.emplace_back(line.substr(0, sp),
                       sp == std::string::npos ? "" : line.substr(sp + 1));
  }
  return lines;
}

// The value of the only line with key, or "" if there is none or several.
std::string value(const Lines& lines, const std::string& key) {
  std::string v;
  int k = 0;
  for (const auto& [key2, v2] : lines)
    if (key2 == key) {
      v = v2;
      k++;
    }
  return k == 1 ? v : "";
}

// A number, with a trailing "s" (seconds) allowed; NAN if it is not one.
double number(const std::string& s) {
  std::string t = s.ends_with('s') ? s.substr(0, s.size() - 1) : s;
  char* end = nullptr;
  double x = std::strtod(t.c_str(), &end);
  return t.empty() || *end != '\0' ? NAN : x;
}

// The rows of a CSV file below its header, which must be header.
std::vector<std::vector<double>> read_csv(const std::string& path,
                                          const std::string& header) {
  std::ifstream in(path);
  std::string line;
  if (!std::getline(in, line) || line != header) {
    fail("%s: header '%s', expected '%s'", path.c_str(), line.c_str(),
         header.c_str());
    return {};
  }
  std::vector<std::vector<double>> rows;
  while (std::getline(in, line)) {
    std::vector<double> row;
    std::istringstream cells(line);
    for (std::string c; std::getline(cells, c, ',');)
      row.push_back(number(c));
    rows.push_back(row);
  }
  return rows;
}

// Within the rounding of the printed values (ns, 9 decimals, per row).
bool near(double a, double b, size_t rows) {
  return std::fabs(a - b) <= 1e-9 * static_cast<double>(rows + 1) + 1e-12;
}

void check_run(const std::string& name, const std::string& path, const Graph& g,
               const char* impl, const char* threads) {
  setenv("PARLAY_NUM_THREADS", threads, 1);
  const std::string rounds_csv = tmp_path(name + "_rounds.csv");
  const std::string grain_csv = tmp_path(name + "_grain.csv");
  auto c = run_child(PROFILE,
                     {"-i", path, "--impl", impl, "--warmup", "0",
                      "--rounds-out", rounds_csv, "--grain-out", grain_csv});
  std::string label = name + " " + impl + " threads=" + threads;
  if (c.status != 0 || !c.err.empty()) {
    fail("%s: exit %d, stderr: %s", label.c_str(), c.status, c.err.c_str());
    return;
  }
  Lines out = parse(c.out);
  const vgc::VertexId s = vgc::max_degree_vertex(g);
  auto dist = vgc::bfs_seq(g, s);
  const size_t levels = static_cast<size_t>(
      parlay::reduce(dist, parlay::maximum<vgc::Dist>()) + 1);
  auto num = [&](const char* key) {
    double x = number(value(out, key));
    if (std::isnan(x))
      fail("%s: no number for %s", label.c_str(), key);
    return x;
  };
  EXPECT(value(out, "source") == std::to_string(s));
  EXPECT(value(out, "threads") == threads);
  EXPECT(value(out, "check") == "ok");
  const double p = num("threads"), time = num("time"), work = num("work"),
               span = num("span"), forks = num("forks"), rounds = num("rounds");
  num("time_plain");
  if (std::string(impl).find("frontier") != std::string::npos)
    EXPECT(rounds == static_cast<double>(levels));
  else
    EXPECT(rounds >= 1 && rounds <= static_cast<double>(levels));
  EXPECT(span > 0 && span <= work + 1e-9);
  // Strands are disjoint stretches of time on the p workers.
  EXPECT(work <= p * time + 1e-6);
  EXPECT(near(num("other"), p * time - work, 1000));
  if (span > 0)
    EXPECT(std::fabs(num("parallelism") - work / span) <= 1e-3);

  // One row per stretch: -1 (setup), the rounds, and what follows.
  auto rs = read_csv(rounds_csv, "round,time,work,span,forks");
  EXPECT(rs.size() == static_cast<size_t>(rounds) + 2);
  double sw = 0, ss = 0, sf = 0;
  for (size_t i = 0; i < rs.size(); i++) {
    if (rs[i].size() != 5) {
      fail("%s: rounds row %zu has %zu cells", label.c_str(), i, rs[i].size());
      return;
    }
    EXPECT(rs[i][0] == static_cast<double>(i) - 1);
    EXPECT(rs[i][1] >= 0 && rs[i][2] >= 0 && rs[i][3] >= 0);
    EXPECT(rs[i][3] <= rs[i][2] + 1e-9);
    sw += rs[i][2];
    ss += rs[i][3];
    sf += rs[i][4];
  }
  EXPECT(near(sw, work, rs.size()));
  EXPECT(near(ss, span, rs.size()));
  EXPECT(sf == forks);

  // One sub-dag per fork, each with w / f <= w.
  double count = 0;
  for (const auto& row : read_csv(grain_csv, "work_bin,wpf_bin,count,work")) {
    EXPECT(row.size() == 4 && row[1] <= row[0] && row[2] >= 1);
    if (row.size() == 4)
      count += row[2];
  }
  EXPECT(count == forks);
}

void bad_arguments(const std::string& path) {
  setenv("PARLAY_NUM_THREADS", "1", 1);
  expect_died(
      run_child(PROFILE, {"-i", path, "--impl", "frontier", "--tau", "4"}),
      "frontier --tau", 20, "does not take --tau", Stdout::Allowed);
  expect_died(
      run_child(PROFILE, {"-i", path, "--impl", "reach-vgc", "--depth", "4"}),
      "reach-vgc --depth", 20, "does not take --depth", Stdout::Allowed);
  expect_died(run_child(PROFILE, {"-i", path, "--impl", "seq"}), "seq", 20,
              "unknown --impl 'seq'", Stdout::Allowed);
  expect_died(run_child(PROFILE, {"-i", path}), "no --impl", 20,
              "missing --impl", Stdout::Allowed);
}

// bench and vgc_profile choose the same default source on g (both keep a
// copy of the max-degree rule, see source.h).
void same_source_as_bench(const std::string& name, const Graph& g) {
  setenv("PARLAY_NUM_THREADS", "1", 1);
  const std::string path = tmp_path(name + ".bin");
  vgc::write_bin(g, path);
  auto b = run_child(BENCH, {"-i", path, "--impl", "frontier", "--no-check"});
  auto p = run_child(PROFILE, {"-i", path, "--impl", "frontier", "--warmup",
                               "0", "--no-check"});
  if (b.status != 0 || p.status != 0) {
    fail("%s: bench exit %d (%s), vgc_profile exit %d (%s)", name.c_str(),
         b.status, b.err.c_str(), p.status, p.err.c_str());
    return;
  }
  std::string bs = value(parse(b.out), "source"),
              ps = value(parse(p.out), "source");
  if (bs.empty() || bs != ps)
    fail("%s: bench source '%s', vgc_profile source '%s'", name.c_str(),
         bs.c_str(), ps.c_str());
  EXPECT(ps == std::to_string(vgc::max_degree_vertex(g)));
}

void same_sources() {
  using vgc::testing::EdgeList;
  // Out-degrees 0, 1, 1, 3, 0, 0, 0, 3: a tie at the top between 3 and 7.
  same_source_as_bench(
      "tie",
      vgc::testing::from_edges(
          8, {{1, 2}, {2, 3}, {3, 4}, {3, 5}, {3, 6}, {7, 0}, {7, 1}, {7, 2}}));
  // The highest degree at the last vertex.
  EdgeList es;
  for (VertexId v = 0; v < 49; v++)
    es.push_back({49, v});
  same_source_as_bench("last", vgc::testing::from_edges(50, es));
  std::mt19937_64 rng(7);
  same_source_as_bench("random",
                       vgc::testing::from_edges(
                           1000, vgc::testing::random_edges(rng, 1000, 5000)));
}

} // namespace

int main() {
  std::vector<std::pair<std::string, Graph>> graphs;
  graphs.emplace_back("chain", vgc::chain(300));
  graphs.emplace_back("grid", vgc::grid(40, 50));
  graphs.emplace_back("grid_directed", vgc::grid(30, 30, true));
  for (const auto& [name, g] : graphs) {
    const std::string path = tmp_path(name + ".bin");
    vgc::write_bin(g, path);
    for (const char* impl : IMPLS)
      for (const char* threads : {"1", "3"})
        check_run(name + "_" + impl + "_" + threads, path, g, impl, threads);
  }
  bad_arguments(tmp_path("chain.bin"));
  same_sources();
  return finish();
}
