#pragma once

#include <concepts>
#include <functional>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

/// A small runner: a failed check throws, and main counts the tests.
namespace check {

struct Failure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void add(std::string name, std::function<void()> body);

struct Registration {
  Registration(const char* name, void (*body)()) {
    add(name, body);
  }
};

[[noreturn]] inline void fail(const std::string& why, std::source_location at) {
  std::ostringstream text;
  text << at.file_name() << ':' << at.line() << ": " << why;
  throw Failure(text.str());
}

inline void that(bool correct, const std::string& what,
                 std::source_location at = std::source_location::current()) {
  if (!correct) {
    fail(what, at);
  }
}

template <class A, class B>
void equal(const A& found, const B& wanted,
           std::source_location at = std::source_location::current()) {
  if (!(found == wanted)) {
    std::ostringstream text;
    if constexpr (requires { text << found << wanted; }) {
      text << "found " << found << ", wanted " << wanted;
    } else {
      text << "the values differ";
    }
    fail(text.str(), at);
  }
}

inline void contains(const std::string& text, const std::string& part,
                     std::source_location at = std::source_location::current()) {
  if (!text.contains(part)) {
    fail('"' + text + "\" does not have \"" + part + '"', at);
  }
}

/// The value of a correct result.
template <class R> auto ok(R result, std::source_location at = std::source_location::current()) {
  if (!result) {
    fail("unexpected error: " + to_string(result.error()), at);
  }
  return *std::move(result);
}

/// The error of a result, which must be of the type E.
template <class E, class R>
E error(const R& result, std::source_location at = std::source_location::current()) {
  if (result) {
    fail("an error was expected", at);
  }
  if (const auto* found = std::get_if<E>(&result.error())) {
    return *found;
  }
  fail("another type of error: " + to_string(result.error()), at);
}

} // namespace check

#define TEST(name)                                                                                 \
  static void name();                                                                              \
  static const check::Registration name##_registration(#name, &(name));                            \
  static void name()
