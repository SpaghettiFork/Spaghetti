/*
 * Copyright © 2017 Broadcom
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <xcb/sync.h>

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

static const int64_t some_values[] = {
        0,
        1,
        -1,
        LLONG_MAX,
        LLONG_MIN,
};

static int64_t
pack_sync_value(xcb_sync_int64_t val)
{
    return (int64_t) val.hi * (INT64_C(1) << 32) + val.lo;
}

static int64_t
counter_value(struct xcb_connection_t *c,
              xcb_sync_query_counter_cookie_t cookie)
{
    xcb_sync_query_counter_reply_t *reply =
        xcb_sync_query_counter_reply(c, cookie, NULL);
    int64_t value = pack_sync_value(reply->counter_value);

    free(reply);
    return value;
}

static xcb_sync_int64_t
sync_value(int64_t value)
{
    xcb_sync_int64_t v = {
        .hi = value >> 32,
        .lo = value,
    };

    return v;
}

/* Initializes counters with a bunch of interesting values and makes
 * sure it comes back the same.
 */
static void
test_create_counter(xcb_connection_t *c)
{
    xcb_sync_query_counter_cookie_t queries[ARRAY_SIZE(some_values)];

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        xcb_sync_counter_t counter = xcb_generate_id(c);
        xcb_sync_create_counter(c, counter, sync_value(some_values[i]));
        queries[i] = xcb_sync_query_counter_unchecked(c, counter);
    }

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        int64_t value = counter_value(c, queries[i]);

        if (value != some_values[i]) {
            fprintf(stderr, "Creating counter with %lld returned %lld\n",
                    (long long)some_values[i],
                    (long long)value);
            exit(1);
        }
    }
}

/* Set a single counter to a bunch of interesting values and make sure
 * it comes the same.
 */
static void
test_set_counter(xcb_connection_t *c)
{
    xcb_sync_counter_t counter = xcb_generate_id(c);
    xcb_sync_query_counter_cookie_t queries[ARRAY_SIZE(some_values)];

    xcb_sync_create_counter(c, counter, sync_value(0));

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        xcb_sync_set_counter(c, counter, sync_value(some_values[i]));
        queries[i] = xcb_sync_query_counter_unchecked(c, counter);
    }

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        int64_t value = counter_value(c, queries[i]);

        if (value != some_values[i]) {
            fprintf(stderr, "Setting counter to %lld returned %lld\n",
                    (long long)some_values[i],
                    (long long)value);
            exit(1);
        }
    }
}

/* Add [0, 1, 2, 3] to a counter and check that the values stick. */
static void
test_change_counter_basic(xcb_connection_t *c)
{
#define T1_ITERATIONS 4
    xcb_sync_query_counter_cookie_t queries[T1_ITERATIONS];

    xcb_sync_counter_t counter = xcb_generate_id(c);
    xcb_sync_create_counter(c, counter, sync_value(0));

    for (int i = 0; i < T1_ITERATIONS; i++) {
        xcb_sync_change_counter(c, counter, sync_value(i));
        queries[i] = xcb_sync_query_counter_unchecked(c, counter);
    }

    int64_t expected_value = 0;
    for (int i = 0; i < T1_ITERATIONS; i++) {
        expected_value += i;
        int64_t value = counter_value(c, queries[i]);

        if (value != expected_value) {
            fprintf(stderr, "Adding %d to counter expected %lld returned %lld\n",
                    i,
                    (long long)expected_value,
                    (long long)value);
            exit(1);
        }
    }
}

/* Test change_counter where we trigger an integer overflow. */
static void
test_change_counter_overflow(xcb_connection_t *c)
{
#define T2_ITERATIONS 4
    xcb_sync_query_counter_cookie_t queries[T2_ITERATIONS];
    xcb_void_cookie_t changes[T2_ITERATIONS];
    static const struct {
        int64_t a, b;
    } overflow_args[] = {
        { LLONG_MAX, 1 },
        { LLONG_MAX, LLONG_MAX },
        { LLONG_MIN, -1 },
        { LLONG_MIN, LLONG_MIN },
    };

    xcb_sync_counter_t counter = xcb_generate_id(c);
    xcb_sync_create_counter(c, counter, sync_value(0));

    for (int i = 0; i < ARRAY_SIZE(overflow_args); i++) {
        int64_t a = overflow_args[i].a;
        int64_t b = overflow_args[i].b;
        xcb_sync_set_counter(c, counter, sync_value(a));
        changes[i] = xcb_sync_change_counter_checked(c, counter,
                                                     sync_value(b));
        queries[i] = xcb_sync_query_counter(c, counter);
    }

    for (int i = 0; i < ARRAY_SIZE(overflow_args); i++) {
        int64_t a = overflow_args[i].a;
        int64_t b = overflow_args[i].b;
        xcb_sync_query_counter_reply_t *reply =
            xcb_sync_query_counter_reply(c, queries[i], NULL);
        int64_t value = pack_sync_value(reply->counter_value);
        int64_t expected_value = a;

        /* The change_counter should have thrown BadValue */
        xcb_generic_error_t *e = xcb_request_check(c, changes[i]);
        if (!e) {
            fprintf(stderr, "(%lld + %lld) failed to return an error\n",
                    (long long)a,
                    (long long)b);
            exit(1);
        }

        if (e->error_code != XCB_VALUE) {
            fprintf(stderr, "(%lld + %lld) returned %d, not BadValue\n",
                    (long long)a,
                    (long long)b,
                    e->error_code);
            exit(1);
        }

        /* The change_counter should have had no other effect if it
         * errored out.
         */
        if (value != expected_value) {
            fprintf(stderr, "(%lld + %lld) expected %lld returned %lld\n",
                    (long long)a,
                    (long long)b,
                    (long long)expected_value,
                    (long long)value);
            exit(1);
        }

        free(e);
        free(reply);
    }
}

static void
test_change_alarm_value(xcb_connection_t *c)
{
    xcb_sync_alarm_t alarm = xcb_generate_id(c);
    xcb_sync_query_alarm_cookie_t queries[ARRAY_SIZE(some_values)];

    xcb_sync_create_alarm(c, alarm, 0, NULL);

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        uint32_t values[] = { some_values[i] >> 32, some_values[i] };

        xcb_sync_change_alarm(c, alarm, XCB_SYNC_CA_VALUE, values);
        queries[i] = xcb_sync_query_alarm_unchecked(c, alarm);
    }

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        xcb_sync_query_alarm_reply_t *reply =
            xcb_sync_query_alarm_reply(c, queries[i], NULL);
        int64_t value = pack_sync_value(reply->trigger.wait_value);

        if (value != some_values[i]) {
            fprintf(stderr, "Setting alarm value to %lld returned %lld\n",
                    (long long)some_values[i],
                    (long long)value);
            exit(1);
        }
        free(reply);
    }
}

static void
test_change_alarm_delta(xcb_connection_t *c)
{
    xcb_sync_alarm_t alarm = xcb_generate_id(c);
    xcb_sync_query_alarm_cookie_t queries[ARRAY_SIZE(some_values)];

    xcb_sync_create_alarm(c, alarm, 0, NULL);

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        uint32_t mask = XCB_SYNC_CA_TEST_TYPE | XCB_SYNC_CA_DELTA;
        uint32_t test_type = (some_values[i] >= 0 ?
                               XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON :
                               XCB_SYNC_TESTTYPE_NEGATIVE_COMPARISON);
        uint32_t values[] = { test_type, some_values[i] >> 32, some_values[i] };

        xcb_sync_change_alarm(c, alarm, mask, values);
        queries[i] = xcb_sync_query_alarm_unchecked(c, alarm);
    }

    for (int i = 0; i < ARRAY_SIZE(some_values); i++) {
        xcb_sync_query_alarm_reply_t *reply =
            xcb_sync_query_alarm_reply(c, queries[i], NULL);
        int64_t value = pack_sync_value(reply->delta);

        if (value != some_values[i]) {
            fprintf(stderr, "Setting alarm delta to %lld returned %lld\n",
                    (long long)some_values[i],
                    (long long)value);
            exit(1);
        }
        free(reply);
    }
}

static void
test_comparison_alarm_rearm(xcb_connection_t *c)
{
    static const struct {
        int64_t start, threshold, delta, end, next;
        uint32_t type;
        uint8_t state;
    } cases[] = {
        { INT64_MIN, INT64_MIN + 1, INT64_MAX, 10, INT64_MAX,
          XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON, XCB_SYNC_ALARMSTATE_ACTIVE },
        { INT64_MAX, INT64_MAX - 1, INT64_MIN, -1, -2,
          XCB_SYNC_TESTTYPE_NEGATIVE_COMPARISON, XCB_SYNC_ALARMSTATE_ACTIVE },
        { 0, 1, 1, INT64_MAX, 1,
          XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON, XCB_SYNC_ALARMSTATE_INACTIVE },
    };

    for (int i = 0; i < ARRAY_SIZE(cases); i++) {
        xcb_sync_counter_t counter = xcb_generate_id(c);
        xcb_sync_alarm_t alarm = xcb_generate_id(c);
        xcb_sync_int64_t threshold = sync_value(cases[i].threshold);
        xcb_sync_int64_t delta = sync_value(cases[i].delta);
        uint32_t mask = XCB_SYNC_CA_COUNTER | XCB_SYNC_CA_VALUE |
                        XCB_SYNC_CA_TEST_TYPE | XCB_SYNC_CA_DELTA;
        uint32_t values[] = { counter, threshold.hi, threshold.lo,
                              cases[i].type, delta.hi, delta.lo };

        xcb_sync_create_counter(c, counter, sync_value(cases[i].start));
        xcb_sync_create_alarm(c, alarm, mask, values);
        xcb_sync_set_counter(c, counter, sync_value(cases[i].end));

        xcb_sync_query_alarm_reply_t *reply =
            xcb_sync_query_alarm_reply(c, xcb_sync_query_alarm(c, alarm), NULL);
        if (!reply || reply->state != cases[i].state ||
            pack_sync_value(reply->trigger.wait_value) != cases[i].next) {
            fprintf(stderr, "Unexpected comparison alarm rearm in case %d\n", i);
            exit(1);
        }

        free(reply);
        xcb_sync_destroy_alarm(c, alarm);
        xcb_sync_destroy_counter(c, counter);
    }
}

static void
test_change_alarm_rejected(xcb_connection_t *c)
{
    xcb_sync_alarm_t alarm = xcb_generate_id(c);
    uint32_t mask = XCB_SYNC_CA_VALUE | XCB_SYNC_CA_TEST_TYPE |
                    XCB_SYNC_CA_DELTA | XCB_SYNC_CA_EVENTS;
    uint32_t values[] = { 0, 5, UINT32_MAX, 0, 2, 0 };

    xcb_sync_create_alarm(c, alarm, 0, NULL);
    xcb_generic_error_t *error =
        xcb_request_check(c, xcb_sync_change_alarm_checked(c, alarm, mask, values));
    if (!error || error->error_code != XCB_VALUE) {
        fprintf(stderr, "Invalid alarm test type did not return BadValue\n");
        exit(1);
    }
    free(error);

    xcb_sync_query_alarm_reply_t *reply =
        xcb_sync_query_alarm_reply(c, xcb_sync_query_alarm(c, alarm), NULL);
    if (!reply || pack_sync_value(reply->trigger.wait_value) != 0 ||
        reply->trigger.test_type != XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON ||
        pack_sync_value(reply->delta) != 1 || !reply->events) {
        fprintf(stderr, "Rejected request changed alarm attributes\n");
        exit(1);
    }
    free(reply);
    xcb_sync_destroy_alarm(c, alarm);
}

static xcb_sync_counter_t
find_system_counter(xcb_connection_t *c, const char *counter_name)
{
    const size_t name_length = strlen(counter_name);
    const size_t wire_alignment = 4;
    xcb_sync_counter_t counter = XCB_NONE;
    xcb_sync_list_system_counters_reply_t *reply =
        xcb_sync_list_system_counters_reply(c, xcb_sync_list_system_counters(c),
                                            NULL);
    if (!reply) {
        fprintf(stderr, "Could not list system counters\n");
        exit(1);
    }

    xcb_sync_systemcounter_iterator_t it =
        xcb_sync_list_system_counters_counters_iterator(reply);
    const xcb_sync_systemcounter_t *entry = it.data;

    for (int i = 0; i < it.rem; i++) {
        /* The wire name starts just after name_len, inside the C padding. */
        const char *name = (const char *) (&entry->name_len + 1);
        size_t length = name - (const char *) entry + entry->name_len;

        if (entry->name_len == name_length &&
            memcmp(name, counter_name, name_length) == 0) {
            counter = entry->counter;
            break;
        }
        length = (length + wire_alignment - 1) & ~(wire_alignment - 1);
        entry = (const xcb_sync_systemcounter_t *) ((const char *) entry + length);
    }
    free(reply);
    if (counter == XCB_NONE) {
        fprintf(stderr, "Could not find %s\n", counter_name);
        exit(1);
    }

    return counter;
}

static void
test_servertime_alarm_rearm(xcb_connection_t *c, uint8_t first_event)
{
    static const char counter_name[] = "SERVERTIME";
    const uint32_t period_ms = 50;
    xcb_sync_counter_t counter = find_system_counter(c, counter_name);
    xcb_sync_alarm_t alarm = xcb_generate_id(c);

    uint32_t mask = XCB_SYNC_CA_COUNTER | XCB_SYNC_CA_VALUE_TYPE |
                    XCB_SYNC_CA_DELTA;
    uint32_t values[] = { counter, XCB_SYNC_VALUETYPE_RELATIVE, 0, period_ms };
    xcb_generic_error_t *error =
        xcb_request_check(c, xcb_sync_create_alarm_checked(c, alarm, mask, values));
    if (error) {
        fprintf(stderr, "Could not create %s alarm\n", counter_name);
        exit(1);
    }

    /* A relative threshold of zero fires immediately. The next event
     * requires a system-counter wakeup at the rearmed threshold.
     */
    int count = 0;
    int64_t first_value = 0;
    while (count < 2) {
        xcb_generic_event_t *event = xcb_wait_for_event(c);
        if (!event) {
            fprintf(stderr, "Connection closed while waiting for alarm\n");
            exit(1);
        }

        if (event->response_type == first_event + XCB_SYNC_ALARM_NOTIFY) {
            xcb_sync_alarm_notify_event_t *notify =
                (xcb_sync_alarm_notify_event_t *) event;

            if (notify->alarm == alarm) {
                int64_t value = pack_sync_value(notify->alarm_value);

                if (count == 0)
                    first_value = value;
                else if (value != first_value + period_ms) {
                    fprintf(stderr, "Unexpected rearmed %s threshold\n", counter_name);
                    exit(1);
                }

                count++;
            }
        }
        free(event);
    }
    xcb_sync_destroy_alarm(c, alarm);
}

static void
test_servertime_await(xcb_connection_t *c)
{
    const int64_t sooner_ms = 25;
    const int64_t later_ms = 50;
    xcb_sync_counter_t counter = find_system_counter(c, "SERVERTIME");
    xcb_sync_waitcondition_t conditions[] = {
        {
            .trigger = {
                .counter = counter,
                .wait_type = XCB_SYNC_VALUETYPE_RELATIVE,
                .wait_value = sync_value(later_ms),
                .test_type = XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON,
            },
            .event_threshold = sync_value(INT64_MAX),
        },
        {
            .trigger = {
                .counter = counter,
                .wait_type = UINT32_MAX,
                .wait_value = sync_value(sooner_ms),
                .test_type = XCB_SYNC_TESTTYPE_POSITIVE_COMPARISON,
            },
            .event_threshold = sync_value(INT64_MAX),
        },
    };

    xcb_generic_error_t *error = xcb_request_check(c,
        xcb_sync_await_checked(c, ARRAY_SIZE(conditions), conditions));
    if (!error || error->error_code != XCB_VALUE) {
        fprintf(stderr, "Invalid system counter Await did not return BadValue\n");
        exit(1);
    }
    free(error);

    /* A fresh Await must wake up after the partial registration is undone. */
    conditions[1].trigger.wait_type = XCB_SYNC_VALUETYPE_RELATIVE;
    error = xcb_request_check(c,
        xcb_sync_await_checked(c, ARRAY_SIZE(conditions), conditions));
    if (error || xcb_connection_has_error(c)) {
        fprintf(stderr, "Await on repeated SERVERTIME conditions failed\n");
        exit(1);
    }
}

int main(int argc, char **argv)
{
    int screen;
    xcb_connection_t *c = xcb_connect(NULL, &screen);
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(c, &xcb_sync_id);

    if (!ext->present) {
        printf("No XSync present\n");
        exit(77);
    }

    test_create_counter(c);
    test_set_counter(c);
    test_change_counter_basic(c);
    test_change_counter_overflow(c);
    test_change_alarm_value(c);
    test_change_alarm_delta(c);
    test_comparison_alarm_rearm(c);
    test_change_alarm_rejected(c);
    test_servertime_alarm_rearm(c, ext->first_event);
    test_servertime_await(c);

    xcb_disconnect(c);
    exit(0);
}
