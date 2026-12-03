/* Host unit tests for the restart policy of plc-super. */
#include <string.h>

#include "check.h"
#include "supervise.h"

static sv_child_t fresh(void)
{
    sv_policy_t p;
    sv_child_t c;
    sv_default_policy(&p);
    sv_init(&c, &p);
    return c;
}

static void test_first_start_is_due_at_once(void)
{
    sv_child_t c = fresh();
    CHECK(c.state == SV_WAITING);
    CHECK(sv_due(&c, 0));
    sv_started(&c, 0);
    CHECK(c.state == SV_RUNNING);
    CHECK(!sv_due(&c, 1000));
    CHECK(c.starts == 1);
}

static void test_delay_doubles_up_to_the_cap(void)
{
    sv_policy_t p;
    sv_default_policy(&p);
    p.max_deaths = 15;
    sv_child_t c;
    sv_init(&c, &p);

    uint64_t t = 0;
    uint32_t expect[] = { 200, 400, 800, 1600, 3200, 5000, 5000 };
    for (unsigned i = 0; i < sizeof expect / sizeof expect[0]; i++) {
        sv_started(&c, t);
        t += 100;                         /* dies quickly */
        CHECK(sv_exited(&c, t, 0) == SV_WAITING);
        CHECK(c.delay_ms == expect[i]);
        CHECK(!sv_due(&c, t + expect[i] - 1));
        CHECK(sv_due(&c, t + expect[i]));
        t += expect[i];
    }
}

static void test_stable_run_resets_the_delay(void)
{
    sv_child_t c = fresh();
    sv_started(&c, 0);
    sv_exited(&c, 100, 0);
    sv_started(&c, 300);
    sv_exited(&c, 400, 0);
    CHECK(c.delay_ms == 400);

    sv_started(&c, 1000);
    sv_exited(&c, 1000 + 10000, 0);       /* ran 10 s */
    CHECK(c.delay_ms == 200);
    CHECK(c.due_ms == 11000 + 200);
}

static void test_crash_loop_gives_up(void)
{
    sv_child_t c = fresh();
    uint64_t t = 0;
    for (int i = 0; i < 5; i++) {         /* 5 deaths: still restarted */
        sv_started(&c, t);
        CHECK(sv_exited(&c, t + 50, 0) == SV_WAITING);
        t = c.due_ms;
    }
    sv_started(&c, t);
    CHECK(sv_exited(&c, t + 50, 0) == SV_FAILED);   /* the 6th within 60 s */
    CHECK(!sv_due(&c, t + 100000));
    CHECK(strcmp(sv_state_name(c.state), "FAILED") == 0);
}

static void test_old_deaths_drop_out_of_the_window(void)
{
    sv_child_t c = fresh();
    /* One death every 15 s: never more than 4 inside 60 s. */
    uint64_t t = 0;
    for (int i = 0; i < 20; i++) {
        sv_started(&c, t);
        t += 15000;
        CHECK(sv_exited(&c, t, 0) == SV_WAITING);
        t = c.due_ms;
    }
    CHECK(c.ndeaths <= 5);
}

static void test_frequent_deaths_fail_even_after_stable_runs(void)
{
    /* Running 10 s resets the delay but not the death count: a program
     * that crashes every 11 s is still broken. */
    sv_child_t c = fresh();
    uint64_t t = 0;
    sv_state_t s = SV_WAITING;
    for (int i = 0; i < 6; i++) {
        sv_started(&c, t);
        t += 11000;
        s = sv_exited(&c, t, 0);
        t = c.due_ms;
    }
    CHECK(s == SV_FAILED);
}

static void test_clean_exit_is_a_death(void)
{
    /* plc-scan or plc-iomgr ending with status 0 (a stray SIGTERM, -n) is
     * still a PLC process gone: restarted like a crash, and counted. */
    sv_child_t c = fresh();
    uint64_t t = 0;
    for (int i = 0; i < 5; i++) {
        sv_started(&c, t);
        CHECK(sv_exited(&c, t + 50, 0) == SV_WAITING);
        t = c.due_ms;
    }
    sv_started(&c, t);
    CHECK(sv_exited(&c, t + 50, 0) == SV_FAILED);
}

static void test_not_restarted_while_stopping(void)
{
    /* Only plc-super shutting down ends a process for good. */
    sv_child_t c = fresh();
    sv_started(&c, 0);
    CHECK(sv_exited(&c, 5000, 1) == SV_DONE);
    CHECK(!sv_due(&c, 100000));
    CHECK(c.ndeaths == 0);
    CHECK(strcmp(sv_state_name(c.state), "DONE") == 0);
}

static void test_spawn_failure_counts_as_a_death(void)
{
    sv_child_t c = fresh();
    CHECK(sv_exited(&c, 0, 0) == SV_WAITING);   /* never started */
    CHECK(c.due_ms == 200);
}

static void test_split(void)
{
    char cmd[] = "  plc-sim -r 500\t-B  3 ";
    char *argv[8];
    CHECK(sv_split(cmd, argv, 8) == 5);
    CHECK(strcmp(argv[0], "plc-sim") == 0);
    CHECK(strcmp(argv[2], "500") == 0);
    CHECK(strcmp(argv[4], "3") == 0);
    CHECK(argv[5] == NULL);

    char blank[] = "   ";
    CHECK(sv_split(blank, argv, 8) == -1);

    char many[] = "a b c d";
    CHECK(sv_split(many, argv, 4) == -1);   /* 4 words + NULL need 5 slots */
    char fits[] = "a b c";
    CHECK(sv_split(fits, argv, 4) == 3);
}

int main(void)
{
    test_first_start_is_due_at_once();
    test_delay_doubles_up_to_the_cap();
    test_stable_run_resets_the_delay();
    test_crash_loop_gives_up();
    test_old_deaths_drop_out_of_the_window();
    test_frequent_deaths_fail_even_after_stable_runs();
    test_clean_exit_is_a_death();
    test_not_restarted_while_stopping();
    test_spawn_failure_counts_as_a_death();
    test_split();
    return check_summary("supervise");
}
