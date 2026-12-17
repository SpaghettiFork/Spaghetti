/**
 * Spaghetti Display Server
 * Copyright (C) 2026  SpaghettiFork
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include "vblank-queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s failed at line %d\n", #condition, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum {
    TEST_SEQ = 7,
    TEST_MSC = 1234,
};

static unsigned alloc_calls;
static unsigned queue_calls;
static unsigned abort_calls;
static unsigned handler_calls;

static Bool fail_alloc;
static Bool fail_queue;

static void
test_handler(uint64_t frame, uint64_t usec, void *data)
{
    (void) frame;
    (void) usec;
    (void) data;
    handler_calls++;
}

static void
test_abort(void *data)
{
    int *event = data;

    abort_calls++;
    REQUIRE(event != NULL && *event == 42);
    free(event);
}

static uint32_t
test_alloc(void *data, xf86CrtcPtr crtc, void *event,
           ms_drm_handler_proc handler, ms_drm_abort_proc abort)
{
    (void) data;
    (void) crtc;
    REQUIRE(event != NULL);
    REQUIRE(handler == test_handler);
    REQUIRE(abort == test_abort);
    alloc_calls++;
    if (fail_alloc)
        return 0;
    return TEST_SEQ;
}

static Bool
test_queue(void *data, xf86CrtcPtr crtc, ms_queue_flag flags,
           uint64_t msc, uint64_t *queued, uint32_t seq)
{
    (void) data;
    (void) crtc;
    REQUIRE(flags == MS_QUEUE_ABSOLUTE);
    REQUIRE(msc == TEST_MSC);
    REQUIRE(seq == TEST_SEQ);
    queue_calls++;
    if (fail_queue)
        return FALSE;
    *queued = TEST_MSC + 1;
    return TRUE;
}

static const struct vblank_queue_ops ops = {
    .alloc = test_alloc,
    .queue = test_queue,
};

static void
reset_state(void)
{
    alloc_calls = 0;
    queue_calls = 0;
    abort_calls = 0;
    handler_calls = 0;
    fail_alloc = FALSE;
    fail_queue = FALSE;
}

static int *
make_event(void)
{
    int *event = malloc(sizeof(*event));

    REQUIRE(event != NULL);
    *event = 42;
    return event;
}

static void
test_success(void)
{
    int *event = make_event();
    uint64_t queued = 0;

    reset_state();
    REQUIRE(vblank_queue_event(&ops, NULL, event, test_handler, test_abort,
                               MS_QUEUE_ABSOLUTE, TEST_MSC,
                               &queued) == VBLANK_QUEUED);
    REQUIRE(alloc_calls == 1 && queue_calls == 1);
    REQUIRE(abort_calls == 0 && handler_calls == 0);
    REQUIRE(queued == TEST_MSC + 1);
    free(event);
}

static void
test_alloc_failure(void)
{
    int *event = make_event();
    uint64_t queued = 0;

    reset_state();
    fail_alloc = TRUE;
    REQUIRE(vblank_queue_event(&ops, NULL, event, test_handler, test_abort,
                               MS_QUEUE_ABSOLUTE, TEST_MSC,
                               &queued) == VBLANK_ALLOC_FAILED);
    REQUIRE(alloc_calls == 1 && queue_calls == 0);
    REQUIRE(abort_calls == 0);
    free(event);
}

static void
test_queue_failure(void)
{
    int *event = make_event();
    uint64_t queued = 0;

    reset_state();
    fail_queue = TRUE;
    REQUIRE(vblank_queue_event(&ops, NULL, event, test_handler, test_abort,
                               MS_QUEUE_ABSOLUTE, TEST_MSC,
                               &queued) == VBLANK_QUEUE_FAILED);
    REQUIRE(alloc_calls == 1 && queue_calls == 1);
    REQUIRE(abort_calls == 0);
    free(event);
}

int
main(void)
{
    test_success();
    test_alloc_failure();
    test_queue_failure();
    return EXIT_SUCCESS;
}
