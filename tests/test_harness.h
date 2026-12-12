#pragma once

#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// A dependency-free test runner: works offline, in the Docker build and with MSVC.
namespace test {

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Thrown by skip(): the test cannot run in this environment (reported, not failed).
struct Skipped : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline void skip(const std::string& reason) {
    throw Skipped(reason);
}

struct Case {
    const char* name;
    void (*run)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

inline bool add(const char* name, void (*run)()) {
    registry().push_back({name, run});
    return true;
}

inline std::string where(const char* file, int line) {
    return std::string(file) + ":" + std::to_string(line) + ": ";
}

template <class A, class B>
void expect_equal(const A& actual, const B& expected, const char* text, const char* file,
                  int line) {
    if (!(actual == expected)) {
        std::ostringstream message;
        message << where(file, line) << text << " — actual: " << actual
                << ", expected: " << expected;
        throw Failure(message.str());
    }
}

inline int run_all() {
    int failed = 0;
    int skipped = 0;
    for (const auto& test_case : registry()) {
        try {
            test_case.run();
            std::cout << "[  OK  ] " << test_case.name << '\n';
        } catch (const Skipped& reason) {
            ++skipped;
            std::cout << "[ SKIP ] " << test_case.name << " — " << reason.what() << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "[ FAIL ] " << test_case.name << "\n         " << error.what() << '\n';
        }
    }
    const auto passed = static_cast<int>(registry().size()) - failed - skipped;
    std::cout << passed << " passed, " << failed << " failed, " << skipped << " skipped\n";
    return failed == 0 ? 0 : 1;
}

}  // namespace test

#define TEST(name)                                           \
    static void name();                                      \
    static const bool name##_registered = test::add(#name, name); \
    static void name()

#define CHECK(condition)                                                            \
    do {                                                                            \
        if (!(condition)) {                                                         \
            throw test::Failure(test::where(__FILE__, __LINE__) + "CHECK(" #condition \
                                ") failed");                                        \
        }                                                                           \
    } while (false)

#define CHECK_EQ(actual, expected) \
    test::expect_equal((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

#define CHECK_THROWS(Exception, statement)                                                 \
    do {                                                                                   \
        bool thrown = false;                                                               \
        try {                                                                              \
            statement;                                                                     \
        } catch (const Exception&) {                                                       \
            thrown = true;                                                                 \
        }                                                                                  \
        if (!thrown) {                                                                     \
            throw test::Failure(test::where(__FILE__, __LINE__) + #statement               \
                                " did not throw " #Exception);                             \
        }                                                                                  \
    } while (false)
