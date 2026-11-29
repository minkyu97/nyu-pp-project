// benchmark.h
#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <numeric>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#if __has_include(<parlay/parallel.h>)
#include <parlay/parallel.h>
#define BENCHMARK_HAS_PARLAY 1
#endif

namespace benchmark {
inline std::vector<std::string> &args_storage() {
  static std::vector<std::string> storage;
  return storage;
}

inline bool init_called = false;

inline void init(int argc, char **argv) {
  auto &a = args_storage();
  a.assign(std::next(argv), std::next(argv, argc));
  init_called = true;
}

[[noreturn]] inline void die(const std::string &msg) {
  std::fprintf(stderr, "ERROR: %s\n", msg.c_str());
  std::exit(1);
}

inline std::optional<std::string> find_value(const std::string &key) {
  const auto &a = args_storage();
  const std::string k = "-" + key;
  for (size_t i = a.size(); i-- > 0;) {
    if (a[i] == k) {
      if (i + 1 >= a.size())
        die("missing value for " + k);
      return a[i + 1];
    }
  }
  return std::nullopt;
}

inline bool has_flag(const std::string &name) {
  const auto &a = args_storage();
  return std::find(a.begin(), a.end(), "--" + name) != a.end();
}

template <typename T> struct identity {
  using type = T;
};

template <typename T> inline constexpr bool dependent_false = false;

template <typename T>
T parse(const std::string &key, typename identity<T>::type dflt) {
  auto v = find_value(key);
  if (!v)
    return dflt;
  if constexpr (std::is_same_v<T, std::string>) {
    return *v;
  } else if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) {
    T x{};
    auto [p, ec] = std::from_chars(v->data(), v->data() + v->size(), x);
    if (ec != std::errc{} || p != v->data() + v->size())
      die("-" + key + ": invalid value '" + *v + "'");
    return x;
  } else {
    static_assert(dependent_false<T>, "parse<T>: unsupported type");
  }
}

// ---------------- timer -------------------

using clock = std::chrono::steady_clock;

inline double seconds_since(clock::time_point t0) {
  return std::chrono::duration<double>(clock::now() - t0).count();
}

template <typename T> inline void do_not_optimize(T &x) {
#if defined(__GNUC__) || defined(__clang__)
  asm volatile("" : : "g"(&x) : "memory");
#else
  (void)x;
#endif
}

template <typename F, typename R>
double time_call(F &f, std::optional<R> *out) {
  auto t0 = clock::now();
  R r = f();
  do_not_optimize(r);
  double t = seconds_since(t0);
  if (out)
    out->emplace(std::move(r));
  return t;
}

template <typename F> double time_call(F &f) {
  static_assert(std::is_void_v<std::invoke_result_t<F &>>);
  auto t0 = clock::now();
  f();
  return seconds_since(t0);
}

// ---------------- run -------------------

inline void print_status(const std::vector<double> &times) {
  const size_t n = times.size();
  if (n == 0)
    die("print_status: no times");
  const double total = std::reduce(times.begin(), times.end());
  const double avg = total / static_cast<double>(n);
  const double ss =
      std::transform_reduce(times.begin(), times.end(), 0.0, std::plus<>{},
                            [avg](double t) { return (t - avg) * (t - avg); });
  const double sd = n == 1 ? 0.0 : std::sqrt(ss / static_cast<double>(n - 1));
  auto [mn, mx] = std::minmax_element(times.begin(), times.end());
  std::printf("\n");
  std::printf("average %.6fs\n", avg);
  std::printf("minimum %.6fs\n", *mn);
  std::printf("maximum %.6fs\n", *mx);
  std::printf("std dev %.6fs\n", sd);
}

template <typename F>
auto run(F f) -> std::remove_cv_t<std::invoke_result_t<F &>> {
  using R = std::remove_cv_t<std::invoke_result_t<F &>>;
  static_assert(!std::is_reference_v<R>, "run: f must return by value");
  if (!init_called)
    die("run: benchmark::init(argc, argv) was not called");
#ifdef BENCHMARK_HAS_PARLAY
  std::printf("threads %zu\n", parlay::num_workers());
#endif
  const double warmup = parse<double>("warmup", 0.0);
  const int repeat = parse<int>("repeat", 1);
  if (!std::isfinite(warmup) || warmup < 0)
    die("-warmup must be finite and >= 0");
  if (repeat < 1)
    die("-repeat must be at least 1");
  std::printf("warmup %.6f\n", warmup);
  std::printf("repeat %d\n", repeat);

  if (warmup > 0) {
    std::printf("====== WARMUP ======\n");
    const auto w0 = clock::now();
    while (seconds_since(w0) < warmup) {
      double t;
      if constexpr (std::is_void_v<R>)
        t = time_call(f);
      else
        t = time_call<F, R>(f, nullptr);
      std::printf("warmup_run %.6fs\n", t);
    }
    std::printf("==== END WARMUP ====\n");
  }

  std::vector<double> times(static_cast<size_t>(repeat));
  if constexpr (std::is_void_v<R>) {
    for (auto &t : times) {
      t = time_call(f);
      std::printf("time %.6fs\n", t);
    }
    print_status(times);
  } else {
    std::optional<R> res;
    for (auto &t : times) {
      res.reset(); // destroy the previous result outside the timed region
      t = time_call(f, &res);
      std::printf("time %.6fs\n", t);
    }
    print_status(times);
    return std::move(*res);
  }
}
} // namespace benchmark
