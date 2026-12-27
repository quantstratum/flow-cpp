#include "check.hpp"

#include <exception>
#include <iostream>
#include <vector>

namespace {

struct Test {
  std::string name;
  std::function<void()> body;
};

std::vector<Test>& tests() {
  static std::vector<Test> all;
  return all;
}

} // namespace

void check::add(std::string name, std::function<void()> body) {
  tests().push_back({.name = std::move(name), .body = std::move(body)});
}

int main() {
  int failed = 0;
  for (const auto& test : tests()) {
    try {
      test.body();
    } catch (const std::exception& error) {
      ++failed;
      std::cout << "FAILED " << test.name << ": " << error.what() << '\n';
    }
  }
  std::cout << tests().size() - static_cast<std::size_t>(failed) << " passed, " << failed
            << " failed\n";
  return failed == 0 && !tests().empty() ? 0 : 1;
}
