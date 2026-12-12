// testing.h
//
// Shared helpers for the tests, each of which is one program: checks that
// report a failure and go on, skipped cases, the summary line that ends main,
// a temporary directory, whether a huge allocation can succeed, and child
// processes for code paths that exit.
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
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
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
inline bool finished = false;
inline std::string tmp_dir_path; // empty until tmp_dir() makes the directory

inline void remove_tmp_dir() {
  std::error_code ec;
  if (!tmp_dir_path.empty())
    std::filesystem::remove_all(tmp_dir_path, ec);
}

// Registered at the first failure: a test that ends without calling finish()
// must not exit with status 0. Exits through _exit(), which skips the other
// exit handlers, so it removes the temporary directory itself.
inline void exit_unless_finished() {
  if (finished)
    return;
  fflush(stdout);
  fprintf(stderr, "%s: %d check(s) failed and finish() was not called\n",
          self_name().c_str(), failures);
  remove_tmp_dir();
  fflush(nullptr);
  _exit(1);
}

[[gnu::format(printf, 3, 0)]] inline void
print_line(FILE* f, const char* prefix, const char* fmt, va_list ap) {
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
  if (detail::failures++ == 0)
    std::atexit(detail::exit_unless_finished);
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
  detail::finished = true;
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
  if (detail::tmp_dir_path.empty()) {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    std::string dir = (base / (detail::self_name() + ".XXXXXX")).string();
    if (ec || !mkdtemp(dir.data())) {
      fprintf(stderr, "setup failed: cannot create %s: %s\n", dir.c_str(),
              ec ? ec.message().c_str() : strerror(errno));
      std::exit(2);
    }
    detail::tmp_dir_path = dir;
    std::atexit(detail::remove_tmp_dir);
  }
  return detail::tmp_dir_path;
}

inline std::string tmp_path(const std::string& name) {
  return tmp_dir() + "/" + name;
}

// True if a private anonymous mapping of the given size can be created.
// Without MAP_NORESERVE it goes through the same overcommit accounting as a
// heap allocation of that size, which with vm.overcommit_memory = 0 fails
// (bad_alloc, or an AddressSanitizer abort) above RAM + swap.
inline bool can_reserve(size_t bytes) {
  void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED)
    return false;
  munmap(p, bytes);
  return true;
}

// How a child process ended and what it wrote.
struct Child {
  int status = -1; // exit status; -1 if it did not start or exit normally
  std::string out;
  std::string err;
};

inline constexpr int CHILD_TIMEOUT_SECONDS = 20;

// Runs the program at path with args, in directory dir unless it is empty,
// and waits for it, killing it after timeout_seconds. No shell is involved:
// path is not looked up in PATH and args are passed as they are. Why a child
// did not start, did not exit normally, or was killed is printed to stderr.
inline Child run_child(const std::string& path,
                       const std::vector<std::string>& args,
                       const std::string& dir = "",
                       int timeout_seconds = CHILD_TIMEOUT_SECONDS) {
  std::vector<char*> argv = {const_cast<char*>(path.c_str())};
  for (const std::string& a : args)
    argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

  // The child's stdout and stderr, and the step at which it failed to start.
  int out[2], err[2], setup[2];
  if (pipe2(out, O_CLOEXEC) != 0 || pipe2(err, O_CLOEXEC) != 0 ||
      pipe2(setup, O_CLOEXEC) != 0) {
    fprintf(stderr, "setup failed: pipe: %s\n", strerror(errno));
    std::exit(2);
  }
  pid_t pid = fork();
  if (pid == 0) {
    // Only async-signal-safe calls from here on: the parent has threads.
    int step = 0;
    if (dup2(out[1], STDOUT_FILENO) < 0 || dup2(err[1], STDERR_FILENO) < 0)
      step = 1;
    else if (!dir.empty() && chdir(dir.c_str()) != 0)
      step = 2;
    else if (execv(path.c_str(), argv.data()) != 0)
      step = 3;
    int msg[2] = {step, errno};
    [[maybe_unused]] ssize_t k = write(setup[1], msg, sizeof(msg));
    _exit(127);
  }
  int msg[2] = {0, errno}; // the step that failed (0: fork) and its errno
  close(out[1]);
  close(err[1]);
  close(setup[1]);
  ssize_t k = 0; // > 0 if the child reported a failure; 0 once it ran execv
  if (pid > 0) {
    do
      k = read(setup[0], msg, sizeof(msg));
    while (k < 0 && errno == EINTR);
  }
  close(setup[0]);

  Child c;
  if (pid < 0 || k > 0) {
    if (pid > 0)
      waitpid(pid, nullptr, 0);
    close(out[0]);
    close(err[0]);
    fflush(stdout);
    if (msg[0] == 2)
      fprintf(stderr, "  cannot chdir to %s: %s\n", dir.c_str(),
              strerror(msg[1]));
    else
      fprintf(stderr, "  cannot %s %s: %s\n",
              msg[0] == 0   ? "fork for"
              : msg[0] == 1 ? "redirect"
                            : "run",
              path.c_str(), strerror(msg[1]));
    return c;
  }

  // Read both pipes until the child closes them, then wait for it to exit,
  // all before the deadline.
  auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
  auto ms_left = [&] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               deadline - std::chrono::steady_clock::now())
        .count();
  };
  bool timed_out = false;
  pollfd fds[] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
  std::string* dst[] = {&c.out, &c.err};
  while (!timed_out && (fds[0].fd >= 0 || fds[1].fd >= 0)) {
    auto left = ms_left();
    int r = left > 0 ? poll(fds, 2, static_cast<int>(left)) : 0;
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0) {
      timed_out = true;
      break;
    }
    for (int i = 0; i < 2; i++) {
      if (fds[i].revents == 0)
        continue;
      char buf[4096];
      ssize_t n = read(fds[i].fd, buf, sizeof(buf));
      if (n > 0) {
        dst[i]->append(buf, static_cast<size_t>(n));
      } else if (n == 0 || errno != EINTR) {
        close(fds[i].fd);
        fds[i].fd = -1;
      }
    }
  }
  for (const pollfd& f : fds)
    if (f.fd >= 0)
      close(f.fd);
  int st = 0;
  pid_t w = 0;
  while (!timed_out) {
    w = waitpid(pid, &st, WNOHANG);
    if (w == pid || (w < 0 && errno != EINTR))
      break;
    if (ms_left() <= 0)
      timed_out = true;
    else
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  fflush(stdout);
  if (timed_out) {
    kill(pid, SIGKILL);
    do
      w = waitpid(pid, &st, 0);
    while (w < 0 && errno == EINTR);
    fprintf(stderr, "  %s: killed after %d s\n", path.c_str(), timeout_seconds);
    return c;
  }
  if (w == pid && WIFSIGNALED(st))
    fprintf(stderr, "  %s: killed by signal %d (%s)\n", path.c_str(),
            WTERMSIG(st), strsignal(WTERMSIG(st)));
  c.status = w == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return c;
}

// What expect_died accepts on the child's stdout.
enum class Stdout { MustBeEmpty, Allowed };

// Expects c to have died through die(): exit status 1, a stderr that starts
// with "ERROR: " and contains want, and, unless stdout_rule is Allowed,
// nothing on stdout. Prints "  <label> exit <status>: <first line of
// stderr>" with label padded to label_width; on failure also all that the
// child wrote.
inline void expect_died(const Child& c, const std::string& label,
                        int label_width, const std::string& want,
                        Stdout stdout_rule = Stdout::MustBeEmpty) {
  printf("  %-*s exit %d: %s\n", label_width, label.c_str(), c.status,
         c.err.substr(0, c.err.find('\n')).c_str());
  bool quiet = stdout_rule == Stdout::Allowed || c.out.empty();
  if (c.status == 1 && quiet && c.err.rfind("ERROR: ", 0) == 0 &&
      c.err.find(want) != std::string::npos)
    return;
  fail("%s: expected exit 1%s and a message with \"%s\"", label.c_str(),
       stdout_rule == Stdout::Allowed ? "" : ", nothing on stdout",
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
