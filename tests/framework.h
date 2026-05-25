#ifndef TEST_FRAMEWORK_H
#define TEST_FRAMEWORK_H

#include <stdio.h>
#include <stdlib.h>

typedef struct test_context {
    const char* name;
    void* state;
    struct test_context* parent;
    unsigned int depth;
    unsigned int failures_before;
    unsigned int assertions_before;
} test_context;

typedef void (*test_function)(test_context* ctx);

typedef struct test_case {
    const char* name;
    test_function function;
    struct test_case* next;
} test_case;

typedef struct test_runner {
    test_case* first;
    test_case* last;
    test_context* current;
    unsigned int tests;
    unsigned int assertions;
    unsigned int failures;
} test_runner;

static test_runner test_framework_runner;

static inline void test_framework_indent(unsigned int depth)
{
    unsigned int i;

    for (i = 0; i < depth; i++) {
        fputs("  ", stdout);
    }
}

static inline void test_framework_register(test_case* test)
{
    test->next = NULL;

    if (test_framework_runner.last) {
        test_framework_runner.last->next = test;
    } else {
        test_framework_runner.first = test;
    }

    test_framework_runner.last = test;
}

static inline void test_framework_begin(test_context* ctx, const char* name)
{
    test_context* parent = test_framework_runner.current;

    ctx->name = name;
    ctx->state = parent ? parent->state : NULL;
    ctx->parent = parent;
    ctx->depth = parent ? parent->depth + 1u : 0u;
    ctx->failures_before = test_framework_runner.failures;
    ctx->assertions_before = test_framework_runner.assertions;

    test_framework_runner.current = ctx;
    test_framework_runner.tests++;

    test_framework_indent(ctx->depth);
    printf("test: %s\n", name);
}

static inline void test_framework_end(test_context* ctx)
{
    unsigned int failed = test_framework_runner.failures - ctx->failures_before;
    unsigned int assertions = test_framework_runner.assertions - ctx->assertions_before;

    test_framework_indent(ctx->depth);
    if (failed) {
        printf("fail: %s (%u assertion%s, %u failure%s)\n",
               ctx->name,
               assertions,
               assertions == 1u ? "" : "s",
               failed,
               failed == 1u ? "" : "s");
    } else {
        printf("pass: %s (%u assertion%s)\n",
               ctx->name,
               assertions,
               assertions == 1u ? "" : "s");
    }

    test_framework_runner.current = ctx->parent;
}

static inline void test_framework_run_one(const char* name, test_function function)
{
    test_context ctx;

    test_framework_begin(&ctx, name);
    function(&ctx);
    test_framework_end(&ctx);
}

static inline void test_framework_expect(int passed,
                                         const char* file,
                                         int line,
                                         const char* actual,
                                         const char* op,
                                         const char* expected,
                                         const char* message)
{
    test_context* ctx = test_framework_runner.current;
    unsigned int depth = ctx ? ctx->depth + 1u : 0u;

    test_framework_runner.assertions++;
    if (passed) {
        return;
    }

    test_framework_runner.failures++;
    test_framework_indent(depth);
    printf("%s:%d: expected %s %s %s", file, line, actual, op, expected);
    if (message && message[0]) {
        printf(": %s", message);
    }
    putchar('\n');
}

static inline int test_framework_result(void)
{
    printf("\n%u test%s, %u assertion%s, %u failure%s\n",
           test_framework_runner.tests,
           test_framework_runner.tests == 1u ? "" : "s",
           test_framework_runner.assertions,
           test_framework_runner.assertions == 1u ? "" : "s",
           test_framework_runner.failures,
           test_framework_runner.failures == 1u ? "" : "s");

    return test_framework_runner.failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

static inline int test_framework_run_all(void)
{
    test_case* test;

    for (test = test_framework_runner.first; test; test = test->next) {
        test_framework_run_one(test->name, test->function);
    }

    return test_framework_result();
}

#define TEST_FRAMEWORK_JOIN_INNER(a, b) a##b
#define TEST_FRAMEWORK_JOIN(a, b) TEST_FRAMEWORK_JOIN_INNER(a, b)
#ifdef __COUNTER__
#define TEST_FRAMEWORK_UNIQUE(prefix) TEST_FRAMEWORK_JOIN(prefix, __COUNTER__)
#else
#define TEST_FRAMEWORK_UNIQUE(prefix) TEST_FRAMEWORK_JOIN(prefix, __LINE__)
#endif

#if defined(__GNUC__) || defined(__clang__)
#define TEST_FRAMEWORK_CONSTRUCTOR __attribute__((constructor))
#else
#error "top-level test() needs constructor support on this compiler"
#endif

#define test(name, ...) test_framework_define_test(name, TEST_FRAMEWORK_UNIQUE(_test_), __VA_ARGS__)

#define test_framework_define_test(name, test_id, ...) \
    static void test_id(test_context* ctx); \
    static test_case TEST_FRAMEWORK_JOIN(test_id, _case) = { (name), test_id, NULL }; \
    static void TEST_FRAMEWORK_CONSTRUCTOR TEST_FRAMEWORK_JOIN(test_id, _register)(void) \
    { \
        test_framework_register(&TEST_FRAMEWORK_JOIN(test_id, _case)); \
    } \
    static void test_id(test_context* ctx) \
    { \
        (void)ctx; \
        __VA_ARGS__ \
    }

#define subtest(name, ...) subtest_framework_run(name, TEST_FRAMEWORK_UNIQUE(_subtest_context_), __VA_ARGS__)

#define subtest_framework_run(name, context_name, ...) \
    do { \
        test_context context_name; \
        test_context* previous_ctx = ctx; \
        test_framework_begin(&context_name, (name)); \
        ctx = &context_name; \
        __VA_ARGS__ \
        test_framework_end(&context_name); \
        ctx = previous_ctx; \
    } while (0)

#define expect(actual, expected, message) \
    do { \
        test_framework_expect(((actual) == (expected)), \
                              __FILE__, \
                              __LINE__, \
                              #actual, \
                              "==", \
                              #expected, \
                              (message)); \
    } while (0)

#define expect_to(condition, message) \
    do { \
        test_framework_expect((condition), __FILE__, __LINE__, #condition, "is", "true", (message)); \
    } while (0)

#define fail(message) \
    do { \
        test_framework_expect(0, __FILE__, __LINE__, "test", "should", "pass", (message)); \
    } while (0)

#define test_result() test_framework_result()
#define test_run_all() test_framework_run_all()

#ifdef TEST_EXECUTABLE
int main(void)
{
    return test_framework_run_all();
}
#endif

#endif /* TEST_FRAMEWORK_H */
