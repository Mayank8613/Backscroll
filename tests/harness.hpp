#pragma once

#include <filesystem>
#include <iostream>
#include <string>
#include <unistd.h>

struct TestContext {
  int failed = 0;
  int passed = 0;
};

inline TestContext& test_context() {
  static TestContext context;
  return context;
}

inline void check(bool condition, const char* expr, const char* file, int line) {
  if (!condition) {
    std::cerr << "FAIL " << file << ":" << line << " " << expr << '\n';
    test_context().failed++;
  } else {
    test_context().passed++;
  }
}

template <typename A, typename B>
void check_eq(const A& actual, const B& expected, const char* actual_text, const char* expected_text,
              const char* file, int line) {
  if (!(actual == expected)) {
    std::cerr << "FAIL " << file << ":" << line << " " << actual_text << " == " << expected_text << " ("
              << actual << " vs " << expected << ")\n";
    test_context().failed++;
  } else {
    test_context().passed++;
  }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) \
  check_eq((actual), (expected), #actual, #expected, __FILE__, __LINE__)

inline int test_result() {
  std::cout << test_context().passed << " passed, " << test_context().failed << " failed\n";
  return test_context().failed == 0 ? 0 : 1;
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const std::string& name) {
    static int counter = 0;
    path = std::filesystem::temp_directory_path() /
           ("backscroll-test-" + name + "-" + std::to_string(::getpid()) + "-" +
            std::to_string(++counter));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
  std::string str() const { return path.string(); }
};
