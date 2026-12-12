// test_benchmark.cpp
//
// Tests for the command-line parser and run() in benchmark.h. Cases that must
// die re-invoke this binary as `test_benchmark <mode> <args...>`: the mode
// stands in for the program name, so benchmark::init sees exactly <args...>.
// A mode ending in "+usage" calls set_usage(USAGE) first.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "benchmark.h"
#include "testing.h"

using vgc::testing::expect_died;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::run_child;
using vgc::testing::self_path;
using vgc::testing::Stdout;

// The options of the imaginary tool that the check_args cases validate.
static const std::vector<std::string> VALUE_KEYS = {"type", "n", "rows", "o"};
static const std::vector<std::string> FLAG_KEYS = {"directed", "v"};
static const std::string USAGE = "usage: tool [--directed]";
static constexpr int EACH_SLEEP_MS = 30;

// Replaces the process-wide argument vector, as if this program had been run
// with args.
static void set_args(std::vector<std::string> args) {
  args.insert(args.begin(), "test_benchmark");
  std::vector<char*> argv;
  argv.reserve(args.size());
  for (auto& s : args)
    argv.push_back(s.data());
  benchmark::init(static_cast<int>(argv.size()), argv.data());
}

// Runs one child mode on the arguments already passed to init; returns false
// if mode is unknown.
static bool child(const std::string& mode) {
  if (mode == "check" || mode == "check-no-init") {
    benchmark::check_args(VALUE_KEYS, FLAG_KEYS);
  } else if (mode == "check-overlap") {
    benchmark::check_args({"n", "o"}, {"v", "o"});
  } else if (mode == "check-empty-key") {
    benchmark::check_args({"n", ""}, {});
  } else if (mode == "check-dash-key") {
    benchmark::check_args({"-n"}, {});
  } else if (mode == "option-name-empty") {
    printf("%s\n", benchmark::option_name("").c_str());
  } else if (mode == "option-name-dash") {
    printf("%s\n", benchmark::option_name("-").c_str());
  } else if (mode == "int-n") {
    printf("%d\n", benchmark::parse<int>("n", 0));
  } else if (mode == "size-rows") {
    printf("%zu\n", benchmark::parse<size_t>("rows", 0));
  } else if (mode == "double-x") {
    printf("%g\n", benchmark::parse<double>("x", 0));
  } else if (mode == "run" || mode == "run-no-init") {
    printf("%d\n", benchmark::run([] { return 1; }));
  } else if (mode == "run-each-sleep") {
    // each takes far longer than f; the times printed must not include it.
    benchmark::run([] { return 1; },
                   [](int) {
                     std::this_thread::sleep_for(
                         std::chrono::milliseconds(EACH_SLEEP_MS));
                   });
  } else {
    return false;
  }
  return true;
}

// Arguments that run this binary as `test_benchmark mode args`; shown is set
// to that command line as printed.
static std::vector<std::string> child_args(const std::string& mode,
                                           const std::vector<std::string>& args,
                                           std::string& shown) {
  std::vector<std::string> out = {mode};
  shown = mode;
  for (const auto& a : args) {
    out.push_back(a);
    shown += " " + (a.empty() ? "''" : a);
  }
  return out;
}

// Expects exit status 1 with an "ERROR: " message containing want. Only run()
// prints to stdout (threads, warmup, ...) before it can die.
static void expect_die(const std::string& mode,
                       const std::vector<std::string>& args,
                       const std::string& want) {
  std::string shown;
  auto c = run_child(self_path(), child_args(mode, args, shown));
  bool run = mode == "run" || mode == "run+usage";
  expect_died(c, shown, 44, want, run ? Stdout::Allowed : Stdout::MustBeEmpty);
}

static void expect_ok(const std::string& mode,
                      const std::vector<std::string>& args) {
  std::string shown;
  auto c = run_child(self_path(), child_args(mode, args, shown));
  if (c.status != 0 || !c.err.empty())
    fail("%s: expected exit 0, got %d: %s", shown.c_str(), c.status,
         c.err.c_str());
}

static void test_option_name() {
  EXPECT(benchmark::option_name("n") == "-n");
  EXPECT(benchmark::option_name("o") == "-o");
  EXPECT(benchmark::option_name("v") == "-v");
  EXPECT(benchmark::option_name("ab") == "--ab");
  EXPECT(benchmark::option_name("rows") == "--rows");
  EXPECT(benchmark::option_name("repeat") == "--repeat");
}

static void test_parse() {
  set_args({"-n", "5", "--rows", "1000", "-x", "0.25", "--ratio", "1e-3",
            "--type", "grid", "-o", "out.bin", "--count", "7"});
  EXPECT(benchmark::parse<int>("n", 0) == 5);
  EXPECT(benchmark::parse<size_t>("n", 0) == 5);
  EXPECT(benchmark::parse<int>("count", 0) == 7);
  EXPECT(benchmark::parse<size_t>("rows", 0) == 1000);
  EXPECT(benchmark::parse<double>("x", 0) == 0.25);
  EXPECT(benchmark::parse<double>("ratio", 0) == 1e-3);
  EXPECT(benchmark::parse<std::string>("type", "") == "grid");
  EXPECT(benchmark::parse<std::string>("o", "") == "out.bin");
  EXPECT(benchmark::find_value("rows") == "1000");
  EXPECT(benchmark::find_value("o") == "out.bin");

  // Absent options give the default.
  EXPECT(!benchmark::find_value("absent").has_value());
  EXPECT(!benchmark::find_value("m").has_value());
  EXPECT(benchmark::parse<int>("absent", 42) == 42);
  EXPECT(benchmark::parse<size_t>("m", 9) == 9);
  EXPECT(benchmark::parse<double>("y", 1.5) == 1.5);
  EXPECT(benchmark::parse<std::string>("q", "dflt") == "dflt");

  // Values may start with '-'.
  set_args({"-n", "-5", "--rows", "18446744073709551615", "-x", "-inf",
            "--name", "-"});
  EXPECT(benchmark::parse<int>("n", 0) == -5);
  EXPECT(benchmark::parse<size_t>("rows", 0) == SIZE_MAX);
  double x = benchmark::parse<double>("x", 0);
  EXPECT(std::isinf(x) && x < 0);
  EXPECT(benchmark::parse<std::string>("name", "") == "-");

  // The last occurrence wins.
  set_args({"-n", "1", "--rows", "3", "--type", "a", "-n", "2", "--rows", "4",
            "--type", "b"});
  EXPECT(benchmark::parse<int>("n", 0) == 2);
  EXPECT(benchmark::parse<size_t>("rows", 0) == 4);
  EXPECT(benchmark::parse<std::string>("type", "") == "b");
}

static void test_flags() {
  set_args({"--directed", "-v"});
  EXPECT(benchmark::has_flag("directed"));
  EXPECT(benchmark::has_flag("v"));
  EXPECT(!benchmark::has_flag("q"));
  EXPECT(!benchmark::has_flag("verbose"));
  set_args({});
  EXPECT(!benchmark::has_flag("directed") && !benchmark::has_flag("v"));
}

// The spelling used before (-key for values, --key for flags) is not read.
static void test_old_spellings() {
  set_args({"-rows", "5", "--n", "6", "-directed", "--v", "-warmup", "1",
            "-repeat", "3"});
  EXPECT(benchmark::parse<int>("rows", -1) == -1);
  EXPECT(benchmark::parse<int>("n", -1) == -1);
  EXPECT(!benchmark::has_flag("directed"));
  EXPECT(!benchmark::has_flag("v"));
  EXPECT(benchmark::parse<double>("warmup", -1) == -1);
  EXPECT(benchmark::parse<int>("repeat", -1) == -1);
}

static void test_invalid_numbers() {
  expect_die("int-n", {"-n", "abc"}, "-n: invalid value 'abc'");
  expect_die("int-n", {"-n", "5x"}, "-n: invalid value '5x'");
  expect_die("int-n", {"-n", ""}, "-n: invalid value ''");
  expect_die("int-n", {"-n", "1.5"}, "-n: invalid value '1.5'");
  expect_die("int-n", {"-n", "3000000000"}, "-n: invalid value '3000000000'");
  expect_die("size-rows", {"--rows", "-5"}, "--rows: invalid value '-5'");
  expect_die("size-rows", {"--rows", "18446744073709551616"},
             "--rows: invalid value '18446744073709551616'");
  expect_die("double-x", {"-x", "1.5.2"}, "-x: invalid value '1.5.2'");
  expect_die("double-x", {"-x", "abc"}, "-x: invalid value 'abc'");
  // Without check_args, a value option at the end dies when it is read.
  expect_die("int-n", {"-n"}, "missing value for -n");
  expect_die("size-rows", {"--rows"}, "missing value for --rows");
}

static void test_check_args() {
  set_args({"--type", "grid", "-n", "-5", "--directed"});
  benchmark::check_args(VALUE_KEYS, FLAG_KEYS);
  set_args({});
  benchmark::check_args({}, {});

  expect_ok("check", {});
  expect_ok("check", {"--type", "grid", "--rows", "3", "-n", "5", "-o", "x",
                      "--directed", "-v"});
  expect_ok("check", {"-v", "--directed", "-v", "-n", "1", "-n", "2"});
  // Values that start with '-' but are not exactly an option: any other
  // spelling of a key is a value too.
  expect_ok("check", {"-n", "-5", "-o", "-x", "--type", "--grid"});
  expect_ok("check", {"-o", "-"});
  expect_ok("check", {"-o", "-rows"});
  expect_ok("check", {"-o", "-directed"});
  expect_ok("check", {"-o", "--n"});
  expect_ok("check", {"-o", "---type"});
  expect_ok("check", {"--type", "--v"});
  set_args({"-o", "-rows", "--type", "--v"});
  benchmark::check_args(VALUE_KEYS, FLAG_KEYS);
  EXPECT(benchmark::parse<std::string>("o", "") == "-rows");
  EXPECT(benchmark::parse<std::string>("type", "") == "--v");

  expect_die("check", {"--bogus"}, "unknown option '--bogus'\n");
  expect_die("check", {"-q"}, "unknown option '-q'\n");
  expect_die("check", {"-"}, "unknown option '-'\n");
  expect_die("check", {"--"}, "unknown option '--'\n");
  expect_die("check", {"stray"}, "unexpected argument 'stray'\n");
  expect_die("check", {"-n", "5", "stray"}, "unexpected argument 'stray'\n");
  expect_die("check", {"--directed", "5"}, "unexpected argument '5'\n");
  expect_die("check", {""}, "unexpected argument ''\n");
  // Another spelling of a key is unknown, with no hint.
  expect_die("check", {"-rows", "5"}, "unknown option '-rows'\n");
  expect_die("check", {"--n", "5"}, "unknown option '--n'\n");
  expect_die("check", {"-directed"}, "unknown option '-directed'\n");
  expect_die("check", {"--v"}, "unknown option '--v'\n");
  expect_die("check", {"---type", "a"}, "unknown option '---type'\n");
  expect_die("check", {"rows", "5"}, "unexpected argument 'rows'\n");

  // The exact spelling of an option is never a value.
  expect_die("check", {"-n", "5", "-o"}, "missing value for -o\n");
  expect_die("check", {"--rows"}, "missing value for --rows\n");
  expect_die("check", {"-o", "--directed"}, "missing value for -o\n");
  expect_die("check", {"-o", "-v"}, "missing value for -o\n");
  expect_die("check", {"-o", "-n"}, "missing value for -o\n");
  expect_die("check", {"-o", "--type"}, "missing value for -o\n");
  expect_die("check", {"-n", "-o", "x"}, "missing value for -n\n");
  expect_die("check", {"--rows", "-v"}, "missing value for --rows\n");
  expect_die("check", {"--type", "--rows", "3"}, "missing value for --type\n");

  expect_die("check+usage", {"--bogus"},
             "unknown option '--bogus'\n" + USAGE + "\n");
  expect_die("check-no-init", {},
             "check_args: benchmark::init(argc, argv) was not called");
  expect_die("check-overlap", {},
             "check_args: 'o' is both a value key and a flag key");
  expect_die("check-empty-key", {}, "option_name: bad key ''");
  expect_die("check-dash-key", {}, "option_name: bad key '-n'");
  expect_die("option-name-empty", {}, "option_name: bad key ''");
  expect_die("option-name-dash", {}, "option_name: bad key '-'");
}

static void test_run() {
  int calls = 0;
  auto count = [&] { return ++calls; };
  set_args({});
  EXPECT(benchmark::run(count) == 1 && calls == 1);

  calls = 0;
  set_args({"--repeat", "3"});
  int r = benchmark::run(count);
  EXPECT(calls == 3 && r == 3);

  // Warmup calls come first; the result is from the last timed call.
  calls = 0;
  set_args({"--warmup", "0.02", "--repeat", "2"});
  r = benchmark::run([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return ++calls;
  });
  EXPECT(calls >= 3 && r == calls);

  calls = 0;
  set_args({"--repeat", "4"});
  benchmark::run([&] { calls++; });
  EXPECT(calls == 4);

  calls = 0;
  set_args({"--repeat", "3"});
  std::unique_ptr<int> p =
      benchmark::run([&] { return std::make_unique<int>(++calls); });
  EXPECT(p && *p == 3);

  // The old spelling is ignored when check_args is not called.
  calls = 0;
  set_args({"-repeat", "3"});
  benchmark::run(count);
  EXPECT(calls == 1);

  // A tool that uses run() and check_args() passes RUN_VALUE_KEYS.
  std::vector<std::string> keys = {"n"};
  keys.insert(keys.end(), benchmark::RUN_VALUE_KEYS.begin(),
              benchmark::RUN_VALUE_KEYS.end());
  set_args({"-n", "1", "--repeat", "2", "--warmup", "0"});
  benchmark::check_args(keys, {});
  calls = 0;
  benchmark::run(count);
  EXPECT(calls == 2);
}

// A result that logs its destruction, unless it was moved from.
struct Tracked {
  int id;
  std::vector<std::string>* log;
  Tracked(int id, std::vector<std::string>* log) : id(id), log(log) {}
  Tracked(Tracked&& o) noexcept : id(std::exchange(o.id, 0)), log(o.log) {}
  Tracked& operator=(Tracked&&) = delete;
  Tracked(const Tracked&) = delete;
  Tracked& operator=(const Tracked&) = delete;
  ~Tracked() {
    if (id != 0)
      log->push_back("destroy " + std::to_string(id));
  }
};

// run(f, each): each sees every timed result once, in order, after f
// returned it and before it is destroyed, and no warm-up result.
static void test_run_each() {
  std::vector<std::string> log;
  int calls = 0;
  auto make = [&] {
    log.push_back("f " + std::to_string(++calls));
    return Tracked(calls, &log);
  };
  auto each = [&](const Tracked& t) {
    log.push_back("each " + std::to_string(t.id));
  };
  set_args({"--repeat", "3"});
  Tracked last = benchmark::run(make, each);
  EXPECT(last.id == 3);
  const std::vector<std::string> want = {"f 1", "each 1", "destroy 1",
                                         "f 2", "each 2", "destroy 2",
                                         "f 3", "each 3"};
  EXPECT(log == want);

  // Warm-up results are destroyed without each.
  log.clear();
  calls = 0;
  set_args({"--warmup", "0.01", "--repeat", "2"});
  Tracked last2 = benchmark::run(make, each);
  size_t k = log.size();
  EXPECT(calls >= 3 && last2.id == calls && k >= 5);
  if (k >= 5) {
    std::vector<std::string> tail(log.end() - 5, log.end());
    std::string a = std::to_string(calls - 1), b = std::to_string(calls);
    EXPECT(tail ==
           std::vector<std::string>(
               {"f " + a, "each " + a, "destroy " + a, "f " + b, "each " + b}));
    EXPECT(std::count_if(log.begin(), log.end(), [](const std::string& e) {
             return e.rfind("each", 0) == 0;
           }) == 2);
  }

  // each runs outside the timed region.
  std::string shown;
  auto c = run_child(self_path(),
                     child_args("run-each-sleep", {"--repeat", "3"}, shown));
  EXPECT(c.status == 0 && c.err.empty());
  int times = 0;
  for (size_t i = 0; (i = c.out.find("\ntime ", i)) != std::string::npos;) {
    i += 6;
    times++;
    double t = std::stod(c.out.substr(i));
    if (t >= EACH_SLEEP_MS / 2000.0)
      fail("run-each-sleep: time %g s includes each", t);
  }
  EXPECT(times == 3);
}

static void test_run_errors() {
  expect_die("run", {"--repeat", "0"}, "--repeat must be at least 1");
  expect_die("run", {"--repeat", "-2"}, "--repeat must be at least 1");
  expect_die("run", {"--repeat", "abc"}, "--repeat: invalid value 'abc'");
  expect_die("run", {"--repeat"}, "missing value for --repeat");
  expect_die("run", {"--warmup", "nan"}, "--warmup must be finite and >= 0");
  expect_die("run", {"--warmup", "inf"}, "--warmup must be finite and >= 0");
  expect_die("run", {"--warmup", "-1"}, "--warmup must be finite and >= 0");
  expect_die("run-no-init", {},
             "run: benchmark::init(argc, argv) was not called");
}

// Errors in the command line end with the usage text, if one was set.
static void test_usage() {
  expect_die("int-n+usage", {"-n", "abc"},
             "-n: invalid value 'abc'\n" + USAGE + "\n");
  expect_die("int-n+usage", {"-n"}, "missing value for -n\n" + USAGE + "\n");
  expect_die("run+usage", {"--repeat", "0"},
             "--repeat must be at least 1\n" + USAGE + "\n");
  expect_die("run+usage", {"--warmup", "nan"},
             "--warmup must be finite and >= 0\n" + USAGE + "\n");
}

int main(int argc, char** argv) {
  if (argc >= 2) {
    std::string mode = argv[1];
    const std::string suffix = "+usage";
    if (mode.size() > suffix.size() &&
        mode.compare(mode.size() - suffix.size(), suffix.size(), suffix) == 0) {
      mode.resize(mode.size() - suffix.size());
      benchmark::set_usage(USAGE);
    }
    if (mode != "run-no-init" && mode != "check-no-init")
      benchmark::init(argc - 1, argv + 1);
    if (!child(mode)) {
      fprintf(stderr, "unknown mode %s\n", argv[1]);
      return 2;
    }
    return 0;
  }

  test_option_name();
  test_parse();
  test_flags();
  test_old_spellings();
  test_run();
  test_run_each();
  printf("expected failures:\n");
  test_invalid_numbers();
  test_check_args();
  test_run_errors();
  test_usage();
  return finish();
}
