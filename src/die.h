// die.h
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

namespace vgc {

[[noreturn]] inline void die(const std::string& msg) {
  fprintf(stderr, "ERROR: %s\n", msg.c_str());
  std::exit(1);
}

} // namespace vgc
