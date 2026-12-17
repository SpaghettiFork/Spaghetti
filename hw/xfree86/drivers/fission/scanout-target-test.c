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

#include "scanout-target.h"
#include "damagestr.h"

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
    TEST_FD = 9,
    FB_A = 101,
    FB_B = 102,
};

struct fake_pixmap {
    PixmapRec pixmap;
    unsigned fb_id;
    DamagePtr damage;
    struct dumb_bo *backing_bo;
};

static struct fake_pixmap pixmap_a;
static struct fake_pixmap pixmap_b;

static unsigned damage_created;
static unsigned damage_destroyed;
static unsigned damage_registered;
static unsigned fb_added;
static unsigned fb_removed;
static unsigned map_calls;
static unsigned prepare_calls;

static Bool fail_prepare;
static Bool fail_map;
static Bool fail_damage;
static Bool fail_add_fb;

static Bool
test_prepare(void *data, PixmapPtr pixmap)
{
    (void) data;
    (void) pixmap;
    prepare_calls++;
    return !fail_prepare;
}

static void *
test_map(void *data, PixmapPtr pixmap)
{
    struct fake_pixmap *fake = (struct fake_pixmap *) pixmap;

    (void) data;
    map_calls++;
    if (fail_map || !fake->backing_bo)
        return NULL;
    return (void *) pixmap;
}

static DamagePtr
test_create_damage(void *data)
{
    struct _damage *damage;

    (void) data;
    if (fail_damage)
        return NULL;
    damage = calloc(1, sizeof(*damage));
    if (!damage)
        return NULL;
    damage_created++;
    return damage;
}

static int
test_add_fb(void *data, PixmapPtr pixmap)
{
    struct fake_pixmap *fake = (struct fake_pixmap *) pixmap;

    (void) data;
    if (fail_add_fb)
        return -1;
    fake->fb_id = fake == &pixmap_a ? FB_A : FB_B;
    fb_added++;
    return 0;
}

static void
test_rm_fb(void *data, unsigned fb_id)
{
    (void) data;
    REQUIRE(fb_id == FB_A || fb_id == FB_B);
    fb_removed++;
}

static struct scanout_pixmap_state
test_get_state(void *data, PixmapPtr pixmap)
{
    struct fake_pixmap *fake = (struct fake_pixmap *) pixmap;

    (void) data;
    return (struct scanout_pixmap_state) {
        .fb_id = &fake->fb_id,
        .damage = &fake->damage,
    };
}

static const struct scanout_target_ops ops = {
    .get_state = test_get_state,
    .prepare = test_prepare,
    .map = test_map,
    .create_damage = test_create_damage,
    .add_fb = test_add_fb,
    .rm_fb = test_rm_fb,
};

static void
reset_counts(void)
{
    damage_created = 0;
    damage_destroyed = 0;
    damage_registered = 0;
    fb_added = 0;
    fb_removed = 0;
    map_calls = 0;
    prepare_calls = 0;
    fail_prepare = FALSE;
    fail_map = FALSE;
    fail_damage = FALSE;
    fail_add_fb = FALSE;
}

static void
reset_pixmaps(void)
{
    memset(&pixmap_a, 0, sizeof(pixmap_a));
    memset(&pixmap_b, 0, sizeof(pixmap_b));
    pixmap_a.pixmap.drawable.width = 16;
    pixmap_a.pixmap.drawable.height = 16;
    pixmap_b.pixmap.drawable.width = 16;
    pixmap_b.pixmap.drawable.height = 16;
    pixmap_a.backing_bo = (struct dumb_bo *) 1;
    pixmap_b.backing_bo = (struct dumb_bo *) 1;
}

static void
test_switch_and_retarget(void)
{
    PixmapPtr target = NULL;

    reset_counts();
    reset_pixmaps();

    REQUIRE(scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 1 && damage_registered == 1);
    REQUIRE(pixmap_a.fb_id == FB_A);
    REQUIRE(pixmap_a.damage != NULL);

    REQUIRE(scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(damage_created == 1 && damage_registered == 1);
    REQUIRE(prepare_calls == 1 && map_calls == 1);

    REQUIRE(scanout_set_target(&pixmap_b.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_b.pixmap);
    REQUIRE(damage_created == 2 && damage_destroyed == 1);
    REQUIRE(pixmap_a.fb_id == 0 && pixmap_a.damage == NULL);
    REQUIRE(pixmap_b.fb_id == FB_B);

    REQUIRE(scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 3 && damage_destroyed == 2);
    REQUIRE(damage_created == damage_destroyed + 1);
    REQUIRE(pixmap_b.fb_id == 0 && pixmap_b.damage == NULL);
    REQUIRE(pixmap_a.fb_id == FB_A);

    REQUIRE(scanout_set_target(NULL, &target, &ops));
    REQUIRE(target == NULL);
    REQUIRE(damage_created == damage_destroyed);
    REQUIRE(pixmap_a.fb_id == 0 && pixmap_a.damage == NULL);

    REQUIRE(scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(damage_created == damage_destroyed + 1);
    REQUIRE(scanout_set_target(NULL, &target, &ops));
    REQUIRE(damage_created == damage_destroyed);
    REQUIRE(fb_added == 4 && fb_removed == 4);
}

static void
test_prepare_failures(void)
{
    PixmapPtr target = NULL;

    reset_counts();
    reset_pixmaps();
    pixmap_b.backing_bo = NULL;

    REQUIRE(scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);

    REQUIRE(!scanout_set_target(&pixmap_b.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 1 && damage_destroyed == 0);
    REQUIRE(pixmap_a.damage != NULL && pixmap_a.fb_id == FB_A);
    REQUIRE(pixmap_b.damage == NULL && pixmap_b.fb_id == 0);

    reset_counts();
    fail_map = TRUE;
    REQUIRE(!scanout_set_target(&pixmap_b.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 0 && damage_destroyed == 0);

    reset_counts();
    fail_damage = TRUE;
    REQUIRE(!scanout_set_target(&pixmap_b.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 0 && damage_destroyed == 0);

    reset_counts();
    pixmap_b.backing_bo = (struct dumb_bo *) 1;
    pixmap_b.fb_id = 0;
    fail_add_fb = TRUE;
    REQUIRE(!scanout_set_target(&pixmap_b.pixmap, &target, &ops));
    REQUIRE(target == &pixmap_a.pixmap);
    REQUIRE(damage_created == 1 && damage_destroyed == 1);
    REQUIRE(pixmap_b.damage == NULL && pixmap_b.fb_id == 0);

    REQUIRE(scanout_set_target(NULL, &target, &ops));
    REQUIRE(target == NULL);
}

static void
test_no_backing_bo(void)
{
    PixmapPtr target = NULL;

    reset_counts();
    reset_pixmaps();
    pixmap_a.backing_bo = NULL;

    REQUIRE(!scanout_set_target(&pixmap_a.pixmap, &target, &ops));
    REQUIRE(target == NULL);
    REQUIRE(damage_created == 0 && damage_destroyed == 0);
}

void __wrap_DamageDestroy(DamagePtr damage);

void
__wrap_DamageDestroy(DamagePtr damage)
{
    REQUIRE(damage != NULL);
    damage_destroyed++;
    free(damage);
}

void __wrap_DamageRegister(DrawablePtr drawable, DamagePtr damage);

void
__wrap_DamageRegister(DrawablePtr drawable, DamagePtr damage)
{
    REQUIRE(drawable != NULL && damage != NULL);
    damage_registered++;
}

int
main(void)
{
    test_switch_and_retarget();
    test_prepare_failures();
    test_no_backing_bo();
    return EXIT_SUCCESS;
}
