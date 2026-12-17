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
#include "dix-config.h"

#include "shadow-create.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s failed at line %d\n", #condition, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static PixmapRec test_pixmap;
static int test_buffer;
static void *test_pixels = &test_buffer;

static unsigned allocate_calls;
static unsigned has_bo_calls;
static unsigned map_calls;
static unsigned create_calls;
static unsigned set_bo_calls;
static unsigned destroy_calls;

static Bool fail_allocate;
static Bool fail_has_bo;
static Bool fail_create;
static Bool fail_set_bo;

static void *destroyed_pixmap;
static void *destroyed_buffer;

static void *
test_allocate(void *data)
{
    (void) data;
    allocate_calls++;
    if (fail_allocate)
        return NULL;
    return &test_buffer;
}

static Bool
test_has_bo(void *data)
{
    (void) data;
    has_bo_calls++;
    return !fail_has_bo;
}

static void *
test_map(void *data)
{
    (void) data;
    map_calls++;
    return test_pixels;
}

static PixmapPtr
test_create_pixmap(void *data, void *pixels)
{
    (void) data;
    REQUIRE(pixels == test_pixels);
    create_calls++;
    if (fail_create)
        return NULL;
    return &test_pixmap;
}

static Bool
test_set_pixmap_bo(void *data, PixmapPtr pixmap)
{
    (void) data;
    REQUIRE(pixmap == &test_pixmap);
    set_bo_calls++;
    return !fail_set_bo;
}

static void
test_destroy(void *data, PixmapPtr pixmap, void *buffer)
{
    (void) data;
    destroy_calls++;
    destroyed_pixmap = pixmap;
    destroyed_buffer = buffer;
}

static const struct shadow_create_ops ops = {
    .allocate = test_allocate,
    .has_bo = test_has_bo,
    .map = test_map,
    .create_pixmap = test_create_pixmap,
    .set_pixmap_bo = test_set_pixmap_bo,
    .destroy = test_destroy,
};

static void
reset_state(void)
{
    allocate_calls = 0;
    has_bo_calls = 0;
    map_calls = 0;
    create_calls = 0;
    set_bo_calls = 0;
    destroy_calls = 0;
    fail_allocate = FALSE;
    fail_has_bo = FALSE;
    fail_create = FALSE;
    fail_set_bo = FALSE;
    destroyed_pixmap = NULL;
    destroyed_buffer = NULL;
    memset(&test_pixmap, 0, sizeof(test_pixmap));
}

static void
test_success_owned(void)
{
    reset_state();
    REQUIRE(shadow_create_pixmap(&ops, NULL) == &test_pixmap);
    REQUIRE(allocate_calls == 1 && has_bo_calls == 1);
    REQUIRE(map_calls == 1 && create_calls == 1 && set_bo_calls == 1);
    REQUIRE(destroy_calls == 0);
}

static void
test_success_caller_data(void)
{
    reset_state();
    REQUIRE(shadow_create_pixmap(&ops, &test_buffer) == &test_pixmap);
    REQUIRE(allocate_calls == 0);
    REQUIRE(destroy_calls == 0);
}

static void
test_allocate_failure(void)
{
    reset_state();
    fail_allocate = TRUE;
    REQUIRE(shadow_create_pixmap(&ops, NULL) == NULL);
    REQUIRE(allocate_calls == 1 && has_bo_calls == 0);
    REQUIRE(create_calls == 0 && set_bo_calls == 0);
    REQUIRE(destroy_calls == 0);
}

static void
test_has_bo_failure_owned(void)
{
    reset_state();
    fail_has_bo = TRUE;
    REQUIRE(shadow_create_pixmap(&ops, NULL) == NULL);
    REQUIRE(create_calls == 0 && set_bo_calls == 0);
    REQUIRE(destroy_calls == 1);
    REQUIRE(destroyed_pixmap == NULL);
    REQUIRE(destroyed_buffer == &test_buffer);
}

static void
test_has_bo_failure_caller(void)
{
    reset_state();
    fail_has_bo = TRUE;
    REQUIRE(shadow_create_pixmap(&ops, &test_buffer) == NULL);
    REQUIRE(destroy_calls == 1);
    REQUIRE(destroyed_pixmap == NULL);
    REQUIRE(destroyed_buffer == NULL);
}

static void
test_create_failure_owned(void)
{
    reset_state();
    fail_create = TRUE;
    REQUIRE(shadow_create_pixmap(&ops, NULL) == NULL);
    REQUIRE(set_bo_calls == 0);
    REQUIRE(destroy_calls == 1);
    REQUIRE(destroyed_pixmap == NULL);
    REQUIRE(destroyed_buffer == &test_buffer);
}

static void
test_set_bo_failure_caller(void)
{
    reset_state();
    fail_set_bo = TRUE;
    REQUIRE(shadow_create_pixmap(&ops, &test_buffer) == NULL);
    REQUIRE(destroy_calls == 1);
    REQUIRE(destroyed_pixmap == &test_pixmap);
    REQUIRE(destroyed_buffer == NULL);
}

int
main(void)
{
    test_success_owned();
    test_success_caller_data();
    test_allocate_failure();
    test_has_bo_failure_owned();
    test_has_bo_failure_caller();
    test_create_failure_owned();
    test_set_bo_failure_caller();
    return EXIT_SUCCESS;
}
