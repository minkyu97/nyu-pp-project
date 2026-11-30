// test_testing.cpp
//
// Tests for testing.h. A case about how a whole test program ends re-invokes
// this binary as `test_testing <mode>`; so does a case about what run_child
// prints, where the mode itself runs a grandchild such as `sleep` or `signal`.
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "testing.h"

using vgc::testing::Child;
using vgc::testing::expect_died;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::run_child;
using vgc::testing::self_path;
using vgc::testing::skip;
using vgc::testing::Stdout;
using vgc::testing::tmp_dir;
using vgc::testing::tmp_path;

// Bytes the "big" mode writes to each of stdout and stderr, in chunks.
static const size_t BIG = size_t(1) << 20;
static const size_t CHUNK = size_t(1) << 16;

static bool has(const std::string& s, const std::string& sub) {
  bool ok = s.find(sub) != std::string::npos;
  if (!ok)
    fprintf(stderr, "  \"%s\" lacks \"%s\"\n", s.c_str(), sub.c_str());
  return ok;
}

static std::string pattern(char first, size_t n) {
  std::string s(n, ' ');
  for (size_t i = 0; i < n; i++)
    s[i] = static_cast<char>(first + i % 26);
  return s;
}

// Puts a file and a subdirectory into tmp_dir() and prints its path.
static void fill_tmp_dir() {
  FILE* f = fopen(tmp_path("file").c_str(), "w");
  if (!f || fputs("x", f) < 0 || fclose(f) != 0 ||
      mkdir(tmp_path("sub").c_str(), 0755) != 0)
    return;
  printf("%s\n", tmp_dir().c_str());
  fflush(stdout);
}

// Runs a grandchild and prints its status; run_child itself prints why it
// did not start or exit normally.
static int report(const Child& c) {
  printf("status %d\n", c.status);
  return 0;
}

// Runs one mode as a whole program; returns its exit status.
static int child(const std::string& mode, int argc, char** argv) {
  const std::string& self = self_path();
  if (mode == "fail") {
    EXPECT(1 + 1 == 3);
    return finish();
  }
  if (mode == "no-finish") {
    EXPECT(1 + 1 == 3);
    return 0;
  }
  if (mode == "skips") {
    skip("first");
    skip("second %d", 2);
    return finish();
  }
  if (mode == "tmp-pass") {
    fill_tmp_dir();
    return finish();
  }
  if (mode == "tmp-fail") {
    fill_tmp_dir();
    EXPECT(false);
    return finish();
  }
  if (mode == "tmp-exit") {
    fill_tmp_dir();
    std::exit(3);
  }
  if (mode == "tmp-no-finish") {
    fill_tmp_dir();
    EXPECT(false);
    return 0;
  }
  if (mode == "big") {
    std::string out = pattern('a', BIG), err = pattern('A', BIG);
    for (size_t i = 0; i < BIG; i += CHUNK)
      if (fwrite(out.data() + i, 1, CHUNK, stdout) != CHUNK ||
          fflush(stdout) != 0 ||
          fwrite(err.data() + i, 1, CHUNK, stderr) != CHUNK)
        return 1;
    return 0;
  }
  if (mode == "args") {
    for (int i = 2; i < argc; i++)
      printf("[%s]", argv[i]);
    return 0;
  }
  if (mode == "cwd") {
    char buf[4096];
    if (!getcwd(buf, sizeof(buf)))
      return 1;
    printf("%s\n", buf);
    return 0;
  }
  if (mode == "die") {
    fprintf(stderr, "ERROR: boom\n");
    std::exit(1);
  }
  if (mode == "die-after-stdout") {
    printf("progress\n");
    fflush(stdout);
    fprintf(stderr, "ERROR: boom\n");
    std::exit(1);
  }
  if (mode == "signal") {
    raise(SIGTERM);
    return 0;
  }
  if (mode == "sleep") {
    sleep(30);
    return 0;
  }
  if (mode == "close-and-sleep") {
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
    sleep(30);
    return 0;
  }
  if (mode == "run-missing")
    return report(run_child(self + ".missing", {}));
  if (mode == "run-missing-dir")
    return report(run_child(self, {"skips"}, self + ".no such dir"));
  if (mode == "run-signal")
    return report(run_child(self, {"signal"}));
  if (mode == "run-timeout")
    return report(run_child(self, {"sleep"}, "", 1));
  if (mode == "run-timeout-closed")
    return report(run_child(self, {"close-and-sleep"}, "", 1));
  if (mode == "died-with-stdout") {
    Child c = run_child(self, {"die-after-stdout"});
    expect_died(c, "default", 8, "boom");
    expect_died(c, "allowed", 8, "boom", Stdout::Allowed);
    return finish();
  }
  fprintf(stderr, "unknown mode %s\n", mode.c_str());
  return 2;
}

// Runs `test_testing mode`, killed after 10 s if it hangs.
static Child run_mode(const std::string& mode) {
  return run_child(self_path(), {mode}, "", 10);
}

static void test_finish() {
  Child c = run_mode("fail");
  EXPECT(c.status == 1);
  EXPECT(has(c.err, "test_testing.cpp:"));
  EXPECT(has(c.err, ": 1 + 1 == 3\n"));
  EXPECT(has(c.err, "test_testing: 1 check(s) failed, 0 case(s) skipped"));

  c = run_mode("no-finish");
  EXPECT(c.status == 1);
  EXPECT(has(c.err, "1 check(s) failed and finish() was not called"));
}

static void test_skip() {
  Child c = run_mode("skips");
  EXPECT(c.status == 0);
  EXPECT(has(c.out, "SKIP first\nSKIP second 2\n"));
  EXPECT(has(c.out, "test_testing: all tests passed, 2 case(s) skipped"));
}

// The child's temporary directory is gone however it ends.
static void test_tmp_dir() {
  struct Case {
    const char* mode;
    int status;
  };
  for (Case k : {Case{"tmp-pass", 0}, Case{"tmp-fail", 1}, Case{"tmp-exit", 3},
                 Case{"tmp-no-finish", 1}}) {
    Child c = run_mode(k.mode);
    std::string dir = c.out.substr(0, c.out.find('\n'));
    bool left = std::filesystem::exists(dir);
    if (c.status != k.status ||
        dir.find("/test_testing.") == std::string::npos || left)
      fail("%s: exit %d, expected %d; tmp dir '%s'%s", k.mode, c.status,
           k.status, dir.c_str(), left ? " left behind" : "");
  }
}

static void test_run_child() {
  Child c = run_child(self_path(), {"big"});
  EXPECT(c.status == 0);
  EXPECT(c.out == pattern('a', BIG));
  EXPECT(c.err == pattern('A', BIG));

  std::vector<std::string> args = {"args",  "",      "a b", "  two  ", "it's",
                                   "\"q\"", "$HOME", "*",   "-o",      "\\"};
  c = run_child(self_path(), args);
  EXPECT(c.status == 0);
  EXPECT(c.out == "[][a b][  two  ][it's][\"q\"][$HOME][*][-o][\\]");

  std::string dir = tmp_path("dir with space");
  EXPECT(mkdir(dir.c_str(), 0755) == 0);
  c = run_child(self_path(), {"cwd"}, dir);
  EXPECT(c.status == 0);
  EXPECT(c.out == std::filesystem::canonical(dir).string() + "\n");

  const std::string& self = self_path();
  c = run_mode("run-missing");
  EXPECT(c.status == 0 && c.out == "status -1\n");
  EXPECT(has(c.err, "cannot run " + self + ".missing: No such file"));

  c = run_mode("run-missing-dir");
  EXPECT(c.status == 0 && c.out == "status -1\n");
  EXPECT(has(c.err, "cannot chdir to " + self + ".no such dir: No such file"));

  c = run_mode("run-signal");
  EXPECT(c.status == 0 && c.out == "status -1\n");
  EXPECT(has(c.err, self + ": killed by signal 15 (Terminated)"));

  // A child that keeps its pipes open, and one that closes them, both past
  // a 1 s limit.
  for (const char* mode : {"run-timeout", "run-timeout-closed"}) {
    auto t0 = std::chrono::steady_clock::now();
    c = run_mode(mode);
    double s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
            .count();
    EXPECT(c.status == 0 && c.out == "status -1\n");
    EXPECT(has(c.err, self + ": killed after 1 s"));
    EXPECT(s < 5);
  }
}

static void test_expect_died() {
  expect_died(run_child(self_path(), {"die"}), "die", 4, "boom");

  Child c = run_mode("died-with-stdout");
  EXPECT(c.status == 1);
  EXPECT(has(c.out, "  allowed  exit 1: ERROR: boom\n"));
  EXPECT(has(c.err, "FAIL default: expected exit 1, nothing on stdout and a "
                    "message with \"boom\""));
  EXPECT(has(c.err, "  child stdout:\n    progress\n"));
  EXPECT(c.err.find("FAIL allowed") == std::string::npos);
  EXPECT(has(c.err, "test_testing: 1 check(s) failed"));
}

int main(int argc, char** argv) {
  if (argc > 1)
    return child(argv[1], argc, argv);
  test_finish();
  test_skip();
  test_tmp_dir();
  test_run_child();
  test_expect_died();
  return finish();
}
