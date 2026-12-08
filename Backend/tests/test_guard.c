#include "test.h"
#include "guard.h"

#include <stdio.h>

static guard_t g;

TEST(free_failures_then_a_doubling_wait) {
    guard_init(&g, 3);
    for (int i = 0; i < 3; i++) guard_fail(&g, "ali", 1000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 1000), 0);         /* three are free */
    guard_fail(&g, "ali", 1000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 1000), 1000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 1500), 500);
    CHECK_EQ_INT(guard_wait(&g, "ali", 2000), 0);
    guard_fail(&g, "ali", 2000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 2000), 2000);
    CHECK_EQ_INT(guard_wait(&g, "veli", 2000), 0);        /* per key */
    for (int i = 0; i < 40; i++) guard_fail(&g, "ali", 3000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 3000), GUARD_MAX_WAIT_MS); /* capped, never a lock-out */
    guard_ok(&g, "ali");
    CHECK_EQ_INT(guard_wait(&g, "ali", 3000), 0);
}

TEST(zero_turns_it_off) {
    guard_init(&g, 0);
    for (int i = 0; i < 100; i++) guard_fail(&g, "ali", 1000);
    CHECK_EQ_INT(guard_wait(&g, "ali", 1000), 0);
    for (int i = 0; i < 100; i++) CHECK_EQ_INT(guard_take(&g, "1.2.3.4", 1000), 0);
}

TEST(quota_per_hour) {
    guard_init(&g, 2);
    CHECK_EQ_INT(guard_take(&g, "1.2.3.4", 1000), 0);
    CHECK_EQ_INT(guard_take(&g, "1.2.3.4", 2000), 0);
    CHECK_EQ_INT(guard_take(&g, "1.2.3.4", 3000), -1);
    CHECK_EQ_INT(guard_take(&g, "5.6.7.8", 3000), 0);
    CHECK_EQ_INT(guard_take(&g, "1.2.3.4", 1000 + GUARD_WINDOW_MS), 0); /* a new hour */
}

TEST(a_full_table_forgets_the_oldest) {
    guard_init(&g, 1);
    char key[16];
    for (int i = 0; i < GUARD_SLOTS; i++) {
        snprintf(key, sizeof(key), "k%d", i);
        guard_fail(&g, key, 1000 + (uint64_t)i);
        guard_fail(&g, key, 1000 + (uint64_t)i);
    }
    CHECK(guard_wait(&g, "k0", 1500) > 0);
    guard_fail(&g, "new", 5000);                          /* replaces k0, the least recent */
    CHECK_EQ_INT(guard_wait(&g, "k0", 1500), 0);
    CHECK(guard_wait(&g, "k1", 1500) > 0);
}

int main(void) {
    RUN(free_failures_then_a_doubling_wait);
    RUN(zero_turns_it_off);
    RUN(quota_per_hour);
    RUN(a_full_table_forgets_the_oldest);
    return TEST_REPORT();
}
