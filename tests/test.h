#pragma once
#include <math.h>
#include <stdio.h>
#include <string.h>

extern int test_failures;
extern int test_checks;

#define CHECK(cond) do { \
    test_checks++; \
    if (!(cond)) { \
        test_failures++; \
        fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define CHECK_STR(a, b) do { \
    const char *a_ = (a), *b_ = (b); \
    test_checks++; \
    if (!a_ || !b_ || strcmp(a_, b_)) { \
        test_failures++; \
        fprintf(stderr, "%s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, \
                a_ ? a_ : "(null)", b_ ? b_ : "(null)"); \
    } \
} while (0)

#define CHECK_NUM(a, b) do { \
    double a_ = (a), b_ = (b); \
    test_checks++; \
    if (fabs(a_ - b_) > 1e-9) { \
        test_failures++; \
        fprintf(stderr, "%s:%d: %.17g != %.17g\n", __FILE__, __LINE__, a_, b_); \
    } \
} while (0)

#define TEST_MAIN(...) \
    int test_failures = 0; \
    int test_checks = 0; \
    int main(void) \
    { \
        void (*tests[])(void) = { __VA_ARGS__ }; \
        for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) tests[i](); \
        printf("%s: %d checks, %d failures\n", __FILE__, test_checks, test_failures); \
        return test_failures ? 1 : 0; \
    }
