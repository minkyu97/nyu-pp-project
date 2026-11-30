// testing.h
//
// Shared helpers for the tests, each of which is one program: checks that
// report a failure and go on, skipped cases, the summary line that ends main,
// a temporary directory, and child processes for code paths that exit.
#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

// If cond is false, prints "FAIL file:line: cond" and counts a failure; the
// test goes on. Unlike assert, it also checks under NDEBUG.
#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond))                                                               \
      ::vgc::testing::fail("%s:%d: %s", __FILE__, __LINE__, #cond);            \
  } while (0)

namespace vgc::testing {

// Absolute path of this test program.
inline const std::string& self_path() {
  static const std::string SELF_PATH = [] {
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
      fprintf(stderr, "setup failed: /proc/self/exe: %s\n",
              ec.message().c_str());
      std::exit(2);
    }
    return p.string();
  }();
  return SELF_PATH;
}

namespace detail {

inline std::string self_name() {
  return std::filesystem::path(self_path()).filename().string();
}

inline int failures = 0;
inline int skips = 0;

inline void print_line(FILE* f, const char* prefix, const char* fmt,
                       va_list ap) {
  fflush(stdout); // keeps a FAIL line after the output that led to it
  fputs(prefix, f);
  vfprintf(f, fmt, ap);
  fputc('\n', f);
}

} // namespace detail

// Prints "FAIL <message>" and counts a failure. Returns false, so that a
// predicate can `return fail(...)`.
[[gnu::format(printf, 1, 2)]] inline bool fail(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  detail::print_line(stderr, "FAIL ", fmt, ap);
  va_end(ap);
  detail::failures++;
  return false;
}

// Prints "SKIP <message>" for a case that cannot run here and counts it.
[[gnu::format(printf, 1, 2)]] inline void skip(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  detail::print_line(stdout, "SKIP ", fmt, ap);
  va_end(ap);
  detail::skips++;
}

// Prints the summary line and returns the exit status for main: 1 if a check
// failed, else 0.
inline int finish() {
  std::string name = detail::self_name();
  if (detail::failures > 0) {
    fflush(stdout);
    fprintf(stderr, "%s: %d check(s) failed, %d case(s) skipped\n",
            name.c_str(), detail::failures, detail::skips);
    return 1;
  }
  printf("%s: all tests passed, %d case(s) skipped\n", name.c_str(),
         detail::skips);
  return 0;
}

// A new directory under $TMPDIR (default /tmp), made on first use. It is
// removed with its contents when the program ends by returning from main or
// through exit(), also when the code under test calls exit().
inline const std::string& tmp_dir() {
  static const std::string TMP_DIR = [] {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    std::string dir = (base / (detail::self_name() + ".XXXXXX")).string();
    if (ec || !mkdtemp(dir.data())) {
      fprintf(stderr, "setup failed: cannot create %s: %s\n", dir.c_str(),
              ec ? ec.message().c_str() : strerror(errno));
      std::exit(2);
    }
    return dir;
  }();
  // Registered once TMP_DIR is constructed, so it runs before TMP_DIR is
  // destroyed.
  [[maybe_unused]] static const bool REMOVE_AT_EXIT =
      std::atexit([] {
        std::error_code ec;
        std::filesystem::remove_all(TMP_DIR, ec);
      }) == 0;
  return TMP_DIR;
}

inline std::string tmp_path(const std::string& name) {
  return tmp_dir() + "/" + name;
}

// How a child process ended and what it wrote.
struct Child {
  int status = -1; // exit status, or -1 if it did not exit normally
  std::string out;
  std::string err;
};

inline constexpr int CHILD_TIMEOUT_SECONDS = 20;

// Runs the program at path with args, in directory dir unless it is empty,
// and waits for it, killing it after CHILD_TIMEOUT_SECONDS. No shell is
// involved: path is not looked up in PATH and args are passed as they are.
inline Child run_child(const std::string& path,
                       const std::vector<std::string>& args,
                       const std::string& dir = "") {
  std::vector<char*> argv = {const_cast<char*>(path.c_str())};
  for (const std::string& a : args)
    argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

  int out[2], err[2];
  if (pipe2(out, O_CLOEXEC) != 0 || pipe2(err, O_CLOEXEC) != 0) {
    fprintf(stderr, "setup failed: pipe: %s\n", strerror(errno));
    std::exit(2);
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, err[1], STDERR_FILENO);
  if (!dir.empty())
    posix_spawn_file_actions_addchdir_np(&actions, dir.c_str());
  pid_t pid = 0;
  int e =
      posix_spawn(&pid, path.c_str(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(out[1]);
  close(err[1]);

  Child c;
  if (e != 0) {
    fflush(stdout);
    fprintf(stderr, "  cannot run %s: %s\n", path.c_str(), strerror(e));
    close(out[0]);
    close(err[0]);
    return c;
  }
  pollfd fds[] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
  std::string* dst[] = {&c.out, &c.err};
  auto deadline = std::chrono::steady_clock::now() +
                  std::chrono::seconds(CHILD_TIMEOUT_SECONDS);
  while (fds[0].fd >= 0 || fds[1].fd >= 0) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now())
                    .count();
    int r = left > 0 ? poll(fds, 2, static_cast<int>(left)) : 0;
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0) {
      fflush(stdout);
      fprintf(stderr, "  %s: killed after %d s\n", path.c_str(),
              CHILD_TIMEOUT_SECONDS);
      kill(pid, SIGKILL);
      break;
    }
    for (int i = 0; i < 2; i++) {
      if (fds[i].revents == 0)
        continue;
      char buf[4096];
      ssize_t k = read(fds[i].fd, buf, sizeof(buf));
      if (k > 0) {
        dst[i]->append(buf, static_cast<size_t>(k));
      } else if (k == 0 || errno != EINTR) {
        close(fds[i].fd);
        fds[i].fd = -1;
      }
    }
  }
  for (const pollfd& f : fds)
    if (f.fd >= 0)
      close(f.fd);
  int st = 0;
  pid_t w;
  do
    w = waitpid(pid, &st, 0);
  while (w < 0 && errno == EINTR);
  c.status = w == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return c;
}

// Expects c to have died through die(): exit status 1 and a stderr that starts
// with "ERROR: " and contains want. Prints "  <label> exit <status>: <first
// line of stderr>" with label padded to label_width; on failure also all that
// the child wrote.
inline void expect_died(const Child& c, const std::string& label,
                        int label_width, const std::string& want) {
  printf("  %-*s exit %d: %s\n", label_width, label.c_str(), c.status,
         c.err.substr(0, c.err.find('\n')).c_str());
  if (c.status == 1 && c.err.rfind("ERROR: ", 0) == 0 &&
      c.err.find(want) != std::string::npos)
    return;
  fail("%s: expected exit 1 and a message with \"%s\"", label.c_str(),
       want.c_str());
  auto dump = [](const char* name, const std::string& text) {
    if (!text.empty())
      fprintf(stderr, "  child %s:\n", name);
    for (size_t i = 0; i < text.size();) {
      size_t j = std::min(text.find('\n', i), text.size());
      fprintf(stderr, "    %.*s\n", static_cast<int>(j - i), text.data() + i);
      i = j + 1;
    }
  };
  dump("stderr", c.err);
  dump("stdout", c.out);
}

} // namespace vgc::testing
