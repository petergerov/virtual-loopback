/*
 * check.h — a minimal test framework: CHECK(condition, message…) and a summary.
 */
#pragma once

#include <stdio.h>

static int gChecks, gFailures;

#define CHECK(cond, ...) do {                                                   \
        gChecks++;                                                              \
        if (!(cond)) {                                                          \
            gFailures++;                                                        \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                                \
            printf("\n");                                                       \
        }                                                                       \
    } while (0)

#define SECTION(...) do { printf("• "); printf(__VA_ARGS__); printf("\n"); } while (0)

static inline int check_summary(void)
{
    printf("\n%d checks, %d failed\n%s\n", gChecks, gFailures, gFailures ? "FAILED" : "ALL PASSED");
    return gFailures ? 1 : 0;
}
