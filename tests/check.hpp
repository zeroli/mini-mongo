#pragma once
// Minimal test helpers shared by the unit test programs.

#include <iostream>
#include <type_traits>
#include <utility>

namespace testing {
inline int failures = 0;

template <class T, class = void>
struct Printable : std::false_type {};
template <class T>
struct Printable<T, std::void_t<decltype(std::declval<std::ostream&>() << std::declval<const T&>())>>
    : std::true_type {};

template <class A, class E>
void printMismatch(const A& actual, const E& expected) {
    if constexpr (Printable<A>::value && Printable<E>::value) {
        std::cerr << "    actual:   " << actual << "\n    expected: " << expected << '\n';
    }
}

inline int report(const char* suite) {
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all " << suite << " tests passed\n";
    return 0;
}
} // namespace testing

#define CHECK(condition)                                                                   \
    do {                                                                                   \
        if (!(condition)) {                                                                \
            ++testing::failures;                                                           \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK(" #condition ") failed\n"; \
        }                                                                                  \
    } while (0)

// Copies both operands: `actual` is often a reference into a temporary (e.g. status().reason()).
#define CHECK_EQ(actual, expected)                                                         \
    do {                                                                                   \
        const auto a_ = (actual);                                                          \
        const auto e_ = (expected);                                                        \
        if (!(a_ == e_)) {                                                                 \
            ++testing::failures;                                                           \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK_EQ(" #actual ", " #expected  \
                      << ") failed\n";                                                     \
            testing::printMismatch(a_, e_);                                                \
        }                                                                                  \
    } while (0)

// Expects `statement` to throw an exception of type `ExceptionT`.
#define CHECK_THROWS(statement, ExceptionT)                                                \
    do {                                                                                   \
        bool thrown_ = false;                                                              \
        try {                                                                              \
            statement;                                                                     \
        } catch (const ExceptionT&) {                                                      \
            thrown_ = true;                                                                \
        }                                                                                  \
        if (!thrown_) {                                                                    \
            ++testing::failures;                                                           \
            std::cerr << __FILE__ << ':' << __LINE__ << ": expected " #ExceptionT          \
                      << " from " #statement "\n";                                         \
        }                                                                                  \
    } while (0)

// Expects `statement` to throw a mongo::DBException carrying error code `expectedCode`.
#define CHECK_THROWS_CODE(statement, expectedCode)                                         \
    do {                                                                                   \
        bool thrown_ = false;                                                              \
        try {                                                                              \
            statement;                                                                     \
        } catch (const ::mongo::DBException& exception_) {                                 \
            thrown_ = true;                                                                \
            CHECK_EQ(exception_.code(), (expectedCode));                                   \
        }                                                                                  \
        if (!thrown_) {                                                                    \
            ++testing::failures;                                                           \
            std::cerr << __FILE__ << ':' << __LINE__ << ": expected DBException from "     \
                      << #statement "\n";                                                  \
        }                                                                                  \
    } while (0)
