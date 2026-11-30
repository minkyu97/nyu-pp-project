// test_benchmark.cpp
//
// Tests for the command-line parser and run() in benchmark.h. Cases that must
// die re-invoke this binary as `test_benchmark <mode> <args...>`: the mode
// stands in for the program name, so benchmark::init sees exactly <args...>.
// A mode ending in "+usage" calls set_usage(usage) first.
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "benchmark.h"

static int failures = 0;
static std::string self_path;

#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                              \
    }                                                                          \
  } while (0)

// The options of the imaginary tool that the check_args cases validate.
static const std::vector<std::string> value_keys = {"type", "n", "rows", "o"};
static const std::vector<std::string> flag_keys = {"directed", "v"};
static const std::vector<std::string> reserved_keys = {"cols", "m"};
static const std::string usage = "usage: tool [--directed]";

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
    benchmark::check_args(value_keys, flag_keys);
  } else if (mode == "check-reserved") {
    benchmark::check_args(value_keys, flag_keys, reserved_keys);
  } else if (mode == "check-overlap") {
    benchmark::check_args({"n", "o"}, {"v", "o"});
  } else if (mode == "check-overlap-reserved") {
    benchmark::check_args({"n", "o"}, {"v"}, {"o"});
  } else if (mode == "check-overlap-reserved-flag") {
    benchmark::check_args({"n"}, {"v"}, {"v"});
  } else if (mode == "check-empty-key") {
    benchmark::check_args({"n", ""}, {});
  } else if (mode == "check-dash-key") {
    benchmark::check_args({"-n"}, {});
  } else if (mode == "check-dash-reserved") {
    benchmark::check_args({"n"}, {}, {"-rows"});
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
  } else {
    return false;
  }
  return true;
}

// Runs `test_benchmark mode args`; returns its exit status (-1 if it did not
// exit normally) and its stderr in err.
static int run_child(const std::string& mode,
                     const std::vector<std::string>& args, std::string& err,
                     std::string& shown) {
  std::string cmd = "timeout 20 '" + self_path + "' " + mode;
  shown = mode;
  for (const auto& a : args) {
    cmd += " '" + a + "'";
    shown += " " + (a.empty() ? "''" : a);
  }
  FILE* p = popen((cmd + " 2>&1 >/dev/null").c_str(), "r");
  if (!p)
    return -1;
  err.clear();
  char buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof(buf), p)) > 0)
    err.append(buf, k);
  int st = pclose(p);
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

// Expects exit status 1 with an "ERROR: " message containing want.
static void expect_die(const std::string& mode,
                       const std::vector<std::string>& args,
                       const std::string& want) {
  std::string err, shown;
  int code = run_child(mode, args, err, shown);
  printf("  %-44s exit %d: %s\n", shown.c_str(), code,
         err.substr(0, err.find('\n')).c_str());
  if (code != 1 || err.rfind("ERROR: ", 0) != 0 ||
      err.find(want) == std::string::npos) {
    fprintf(stderr, "FAIL %s: expected exit 1 and a message with \"%s\"\n",
            shown.c_str(), want.c_str());
    failures++;
  }
}

static void expect_ok(const std::string& mode,
                      const std::vector<std::string>& args) {
  std::string err, shown;
  int code = run_child(mode, args, err, shown);
  if (code != 0 || !err.empty()) {
    fprintf(stderr, "FAIL %s: expected exit 0, got %d: %s\n", shown.c_str(),
            code, err.c_str());
    failures++;
  }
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
  benchmark::check_args(value_keys, flag_keys);
  set_args({});
  benchmark::check_args({}, {});

  expect_ok("check", {});
  expect_ok("check", {"--type", "grid", "--rows", "3", "-n", "5", "-o", "x",
                      "--directed", "-v"});
  expect_ok("check", {"-v", "--directed", "-v", "-n", "1", "-n", "2"});
  // Values that start with '-' but do not name a key.
  expect_ok("check", {"-n", "-5", "-o", "-x", "--type", "--grid"});
  expect_ok("check", {"-o", "-"});

  expect_die("check", {"--bogus"}, "unknown option '--bogus'\n");
  expect_die("check", {"-q"}, "unknown option '-q'\n");
  expect_die("check", {"-"}, "unknown option '-'\n");
  expect_die("check", {"--"}, "unknown option '--'\n");
  expect_die("check", {"stray"}, "unexpected argument 'stray'\n");
  expect_die("check", {"-n", "5", "stray"}, "unexpected argument 'stray'\n");
  expect_die("check", {"--directed", "5"}, "unexpected argument '5'\n");
  expect_die("check", {""}, "unexpected argument ''\n");

  expect_die("check", {"-n", "5", "-o"}, "missing value for -o\n");
  expect_die("check", {"--rows"}, "missing value for --rows\n");
  expect_die("check", {"-o", "--directed"}, "missing value for -o\n");
  expect_die("check", {"-n", "-o", "x"}, "missing value for -n\n");
  expect_die("check", {"--rows", "-v"}, "missing value for --rows\n");
  expect_die("check", {"--type", "--rows", "3"}, "missing value for --type\n");
  // A key in the wrong spelling is not a value either.
  expect_die("check", {"-o", "-rows"}, "missing value for -o\n");
  expect_die("check", {"-o", "-directed"}, "missing value for -o\n");
  expect_die("check", {"-o", "--n"}, "missing value for -o\n");
  expect_die("check", {"-o", "---type"}, "missing value for -o\n");
  expect_die("check", {"--type", "--v"}, "missing value for --type\n");

  expect_die("check", {"-rows", "5"},
             "unknown option '-rows' (did you mean '--rows'?)");
  expect_die("check", {"--n", "5"},
             "unknown option '--n' (did you mean '-n'?)");
  expect_die("check", {"-directed"},
             "unknown option '-directed' (did you mean '--directed'?)");
  expect_die("check", {"--v"}, "unknown option '--v' (did you mean '-v'?)");
  expect_die("check", {"---type", "a"},
             "unknown option '---type' (did you mean '--type'?)");
  expect_die("check", {"rows", "5"},
             "unexpected argument 'rows' (did you mean '--rows'?)");

  // Reserved keys: rejected in any spelling, never suggested, never a value.
  expect_ok("check-reserved", {"--type", "a", "-n", "1", "-o", "cols"});
  expect_die("check-reserved", {"--cols", "3"}, "unknown option '--cols'\n");
  expect_die("check-reserved", {"-cols", "3"}, "unknown option '-cols'\n");
  expect_die("check-reserved", {"-m", "3"}, "unknown option '-m'\n");
  expect_die("check-reserved", {"--m", "3"}, "unknown option '--m'\n");
  expect_die("check-reserved", {"cols"}, "unexpected argument 'cols'\n");
  expect_die("check-reserved", {"-o", "--cols"}, "missing value for -o\n");
  expect_die("check-reserved", {"-o", "-cols"}, "missing value for -o\n");
  expect_die("check-reserved", {"-n", "--m"}, "missing value for -n\n");
  expect_die("check-reserved", {"-rows", "5"},
             "unknown option '-rows' (did you mean '--rows'?)");

  expect_die("check+usage", {"--bogus"},
             "unknown option '--bogus'\n" + usage + "\n");
  expect_die("check-no-init", {},
             "check_args: benchmark::init(argc, argv) was not called");
  expect_die("check-overlap", {},
             "check_args: 'o' is both a value key and a flag key");
  expect_die("check-overlap-reserved", {},
             "check_args: 'o' is both reserved and a value or flag key");
  expect_die("check-overlap-reserved-flag", {},
             "check_args: 'v' is both reserved and a value or flag key");
  expect_die("check-empty-key", {}, "option_name: bad key ''");
  expect_die("check-dash-key", {}, "option_name: bad key '-n'");
  expect_die("check-dash-reserved", {}, "option_name: bad key '-rows'");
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

  // A tool that uses run() and check_args() passes run_value_keys.
  std::vector<std::string> keys = {"n"};
  keys.insert(keys.end(), benchmark::run_value_keys.begin(),
              benchmark::run_value_keys.end());
  set_args({"-n", "1", "--repeat", "2", "--warmup", "0"});
  benchmark::check_args(keys, {});
  calls = 0;
  benchmark::run(count);
  EXPECT(calls == 2);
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
             "-n: invalid value 'abc'\n" + usage + "\n");
  expect_die("int-n+usage", {"-n"}, "missing value for -n\n" + usage + "\n");
  expect_die("run+usage", {"--repeat", "0"},
             "--repeat must be at least 1\n" + usage + "\n");
  expect_die("run+usage", {"--warmup", "nan"},
             "--warmup must be finite and >= 0\n" + usage + "\n");
}

int main(int argc, char** argv) {
  if (argc >= 2) {
    std::string mode = argv[1];
    const std::string suffix = "+usage";
    if (mode.size() > suffix.size() &&
        mode.compare(mode.size() - suffix.size(), suffix.size(), suffix) == 0) {
      mode.resize(mode.size() - suffix.size());
      benchmark::set_usage(usage);
    }
    if (mode != "run-no-init" && mode != "check-no-init")
      benchmark::init(argc - 1, argv + 1);
    if (!child(mode)) {
      fprintf(stderr, "unknown mode %s\n", argv[1]);
      return 2;
    }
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

  test_option_name();
  test_parse();
  test_flags();
  test_old_spellings();
  test_run();
  printf("expected failures:\n");
  test_invalid_numbers();
  test_check_args();
  test_run_errors();
  test_usage();

  if (failures > 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("all benchmark tests passed\n");
  return 0;
}
