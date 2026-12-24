#pragma once

// A deliberately tiny test harness: the Core library has no dependencies and the tests
// should not be the thing that adds one (no vcpkg, no fetched GoogleTest). ctest runs the
// one exe; a non-zero exit fails the release script's test step.

#include <cmath>
#include <string>
#include <vector>

struct TestCase {
    const char* name;
    void (*run)();
};

std::vector<TestCase>& TestRegistry();

struct TestRegistrar {
    TestRegistrar(const char* name, void (*run)()) { TestRegistry().push_back({name, run}); }
};

struct TestFailure {
    std::string message;
};

// House rule: a test that needs something outside the machine (the MySQL server) skips
// rather than fails when it is unreachable - a red test that only means "you are off the
// network" trains people to ignore red tests and blocks releases.
struct TestSkipped {
    std::string reason;
};
#define SKIP(text) throw TestSkipped{text}

#define TEST(name)                                               \
    static void name();                                          \
    static TestRegistrar name##_registrar(#name, &name);         \
    static void name()

#define SQC_FAIL(text) throw TestFailure{std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " + (text)}

#define CHECK(expr)                                  \
    do {                                             \
        if (!(expr)) SQC_FAIL("CHECK(" #expr ")");   \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        if (!((a) == (b))) SQC_FAIL("CHECK_EQ(" #a ", " #b ")");        \
    } while (0)

#define CHECK_NEAR(a, b, tolerance)                                                  \
    do {                                                                             \
        if (std::abs((double)(a) - (double)(b)) > (tolerance))                        \
            SQC_FAIL("CHECK_NEAR(" #a ", " #b ") got " + std::to_string((double)(a)) + \
                     " vs " + std::to_string((double)(b)));                          \
    } while (0)
