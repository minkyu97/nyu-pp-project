// graph_io.h
//
// Binary CSR format (GBBS/PASGAL .bin), little-endian, no padding:
//   uint64 n, uint64 m, uint64 sizes = 24 + 8 * (n + 1) + 4 * m (file size),
//   uint64 offsets[n + 1], uint32 edges[m].
#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "parlay/monoid.h"
#include "parlay/parallel.h"
#include "parlay/primitives.h"

#include "die.h"
#include "graph.h"

namespace vgc {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
              "graph_io.h assumes a little-endian host");

namespace detail {

constexpr uint64_t header_bytes = 3 * sizeof(uint64_t);

inline uint64_t file_bytes(uint64_t n, uint64_t m) {
  return header_bytes + (n + 1) * sizeof(edge_id) + m * sizeof(vertex_id);
}

// Smallest i < n with bad(i), or n if there is none.
template <typename F> size_t first_bad(size_t n, const F &bad) {
  auto idx =
      parlay::delayed_tabulate(n, [&](size_t i) { return bad(i) ? i : n; });
  return std::min(n, parlay::reduce(idx, parlay::minimum<size_t>()));
}

// Applies io (pread, pwrite, or anything with their signature) to
// [off, off + len) of fd in parallel chunks. Returns 0 on success, otherwise
// an errno value (EIO for an unexpected EOF).
template <typename F, typename C>
int parallel_io(F io, int fd, C *buf, uint64_t len, uint64_t off,
                uint64_t chunk = uint64_t(1) << 24) {
  std::atomic<int> err{0};
  parlay::parallel_for(
      0, (len + chunk - 1) / chunk,
      [&](size_t i) {
        uint64_t lo = i * chunk, hi = std::min(len, lo + chunk);
        while (lo < hi && err == 0) {
          ssize_t r = io(fd, buf + lo, hi - lo, static_cast<off_t>(off + lo));
          if (r < 0 && errno == EINTR)
            continue;
          if (r <= 0) {
            err = r < 0 ? errno : EIO;
            return;
          }
          lo += static_cast<uint64_t>(r);
        }
      },
      1);
  return err;
}

} // namespace detail

// Returns a description of the first problem found in g, or "" if g is a
// valid CSR graph. The O(n + m) checks run in parallel.
inline std::string graph_error(const graph &g) {
  auto s = [](uint64_t x) { return std::to_string(x); };
  if (g.n > UINT32_MAX)
    return "n = " + s(g.n) + " exceeds the 32-bit vertex id range";
  if (g.offsets.size() != g.n + 1)
    return "offsets has length " + s(g.offsets.size()) +
           ", expected n + 1 = " + s(g.n + 1);
  if (g.edges.size() != g.m)
    return "edges has length " + s(g.edges.size()) + ", expected m = " +
           s(g.m);
  if (g.offsets[0] != 0)
    return "offsets[0] = " + s(g.offsets[0]) + ", expected 0";
  if (g.offsets[g.n] != g.m)
    return "offsets[n] = offsets[" + s(g.n) + "] = " + s(g.offsets[g.n]) +
           ", expected m = " + s(g.m);
  size_t i = detail::first_bad(
      g.n, [&](size_t k) { return g.offsets[k] > g.offsets[k + 1]; });
  if (i < g.n)
    return "offsets decrease at index " + s(i + 1) + ": offsets[" + s(i) +
           "] = " + s(g.offsets[i]) + " > offsets[" + s(i + 1) +
           "] = " + s(g.offsets[i + 1]);
  size_t j =
      detail::first_bad(g.m, [&](size_t k) { return g.edges[k] >= g.n; });
  if (j < g.m) {
    auto v = std::upper_bound(g.offsets.begin(), g.offsets.end(), j) -
             g.offsets.begin() - 1;
    return "edges[" + s(j) + "] = " + s(g.edges[j]) + " (out-edge of vertex " +
           s(static_cast<uint64_t>(v)) + ") is not < n = " + s(g.n);
  }
  return "";
}

inline void validate(const graph &g) {
  std::string err = graph_error(g);
  if (!err.empty())
    die("invalid graph: " + err);
}

// Reads a .bin file. The header and file size are always checked; check =
// false skips the O(n + m) graph_error() pass.
inline graph read_bin(const std::string &path, bool check = true) {
  auto s = [](uint64_t x) { return std::to_string(x); };
  // O_NONBLOCK keeps open() from blocking on a FIFO; S_ISREG then rejects it.
  int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    die("cannot open " + path + ": " + strerror(errno));
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    die(path + ": not a regular file");
  uint64_t bytes = static_cast<uint64_t>(st.st_size);
  if (bytes < detail::header_bytes)
    die(path + ": file has " + s(bytes) + " bytes, too small for the header");

  uint64_t h[3];
  if (int e = detail::parallel_io(pread, fd, reinterpret_cast<char *>(h),
                                  sizeof(h), 0))
    die(path + ": read failed: " + strerror(e));
  uint64_t n = h[0], m = h[1];
  if (n > UINT32_MAX)
    die(path + ": n = " + s(n) + " exceeds the 32-bit vertex id range");
  if (m > (UINT64_MAX - detail::file_bytes(n, 0)) / sizeof(vertex_id))
    die(path + ": m = " + s(m) + " is too large");
  uint64_t expect = detail::file_bytes(n, m);
  if (h[2] != expect)
    die(path + ": header sizes = " + s(h[2]) +
        ", expected 24 + 8 * (n + 1) + 4 * m = " + s(expect) + " (n = " +
        s(n) + ", m = " + s(m) + ")");
  if (bytes != expect)
    die(path + ": file size is " + s(bytes) + " bytes, header says " +
        s(expect) + (bytes < expect ? " (truncated)" : " (trailing data)"));

  graph g;
  g.n = n;
  g.m = m;
  g.offsets = parlay::sequence<edge_id>::uninitialized(n + 1);
  g.edges = parlay::sequence<vertex_id>::uninitialized(m);
  uint64_t off_bytes = (n + 1) * sizeof(edge_id);
  int e = detail::parallel_io(pread, fd,
                              reinterpret_cast<char *>(g.offsets.data()),
                              off_bytes, detail::header_bytes);
  if (e == 0)
    e = detail::parallel_io(pread, fd, reinterpret_cast<char *>(g.edges.data()),
                            m * sizeof(vertex_id),
                            detail::header_bytes + off_bytes);
  close(fd);
  if (e != 0)
    die(path + ": read failed: " + strerror(e));

  if (check) {
    std::string err = graph_error(g);
    if (!err.empty())
      die(path + ": invalid graph: " + err);
  }
  return g;
}

// Writes g in .bin format to path + ".tmp", then renames it over path, so a
// failed or killed write never leaves a partial file at path. Dies if g is not
// valid.
inline void write_bin(const graph &g, const std::string &path) {
  std::string err = graph_error(g);
  if (!err.empty())
    die("cannot write " + path + ": invalid graph: " + err);
  std::string tmp = path + ".tmp";
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0)
    die("cannot create " + tmp + ": " + strerror(errno));

  uint64_t h[3] = {g.n, g.m, detail::file_bytes(g.n, g.m)};
  uint64_t off_bytes = (g.n + 1) * sizeof(edge_id);
  int e = detail::parallel_io(pwrite, fd, reinterpret_cast<const char *>(h),
                              sizeof(h), 0);
  if (e == 0)
    e = detail::parallel_io(pwrite, fd,
                            reinterpret_cast<const char *>(g.offsets.data()),
                            off_bytes, detail::header_bytes);
  if (e == 0)
    e = detail::parallel_io(pwrite, fd,
                            reinterpret_cast<const char *>(g.edges.data()),
                            g.m * sizeof(vertex_id),
                            detail::header_bytes + off_bytes);
  if (close(fd) != 0 && e == 0)
    e = errno;
  if (e == 0 && std::rename(tmp.c_str(), path.c_str()) != 0)
    e = errno;
  if (e != 0) {
    unlink(tmp.c_str());
    die(path + ": write failed: " + strerror(e));
  }
}

} // namespace vgc
