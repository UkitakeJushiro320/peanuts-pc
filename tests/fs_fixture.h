#pragma once
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
struct Workspace {
  fs::path root;
  explicit Workspace(const char *prefix)
      : root(fs::temp_directory_path() /
             (prefix + std::to_string(std::chrono::steady_clock::now()
                                          .time_since_epoch()
                                          .count()))) {
    if (!fs::create_directory(root))
      throw std::runtime_error("temp directory");
  }
  ~Workspace() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      std::cerr << "failed: " #c " line " << __LINE__ << '\n';                 \
      return 1;                                                                \
    }                                                                          \
  } while (0)
