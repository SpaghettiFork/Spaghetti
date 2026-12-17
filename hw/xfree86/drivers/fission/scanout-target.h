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
#ifndef SCANOUT_TARGET_H
#define SCANOUT_TARGET_H

#include <regionstr.h>
#include <scrnintstr.h>
#include <damage.h>
#include <pixmapstr.h>

struct scanout_pixmap_state {
    unsigned *fb_id;
    DamagePtr *damage;
};

struct scanout_target_ops {
    struct scanout_pixmap_state (*get_state)(void *data, PixmapPtr pixmap);
    Bool (*prepare)(void *data, PixmapPtr pixmap);
    void *(*map)(void *data, PixmapPtr pixmap);
    DamagePtr (*create_damage)(void *data);
    int (*add_fb)(void *data, PixmapPtr pixmap);
    void (*rm_fb)(void *data, unsigned fb_id);
    void *data;
};

static inline Bool
scanout_set_target(PixmapPtr pixmap, PixmapPtr *target,
                   const struct scanout_target_ops *ops)
{
    struct scanout_pixmap_state state = { 0 };
    DamagePtr damage = NULL;
    void *ptr = NULL;

    if (*target == pixmap)
        return TRUE;

    if (pixmap) {
        state = ops->get_state(ops->data, pixmap);

        if (!ops->prepare(ops->data, pixmap))
            return FALSE;

        ptr = ops->map(ops->data, pixmap);
        if (!ptr)
            return FALSE;

        damage = ops->create_damage(ops->data);
        if (!damage)
            return FALSE;

        if (!*state.fb_id && ops->add_fb(ops->data, pixmap)) {
            DamageDestroy(damage);
            return FALSE;
        }
    }

    if (*target) {
        struct scanout_pixmap_state old =
            ops->get_state(ops->data, *target);

        ops->rm_fb(ops->data, *old.fb_id);
        *old.fb_id = 0;
        if (*old.damage) {
            DamageDestroy(*old.damage);
            *old.damage = NULL;
        }
    }

    if (pixmap) {
        pixmap->devPrivate.ptr = ptr;
        if (*state.damage) {
            DamageDestroy(*state.damage);
            *state.damage = NULL;
        }
        *state.damage = damage;
        DamageRegister(&pixmap->drawable, damage);
    }

    *target = pixmap;
    return TRUE;
}

#endif
