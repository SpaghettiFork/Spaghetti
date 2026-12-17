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
#ifndef SHADOW_CREATE_H
#define SHADOW_CREATE_H

#include <pixmapstr.h>

struct shadow_create_ops {
    void *(*allocate)(void *data);
    Bool (*has_bo)(void *data);
    void *(*map)(void *data);
    PixmapPtr (*create_pixmap)(void *data, void *pixels);
    Bool (*set_pixmap_bo)(void *data, PixmapPtr pixmap);
    void (*destroy)(void *data, PixmapPtr pixmap, void *buffer);
    void *data;
};

static inline PixmapPtr
shadow_create_pixmap(const struct shadow_create_ops *ops, void *data)
{
    PixmapPtr pixmap = NULL;
    void *buffer = NULL;
    Bool own_data = !data;

    if (own_data) {
        buffer = ops->allocate(ops->data);
        if (!buffer)
            return NULL;
    }

    if (!ops->has_bo(ops->data))
        goto fail;

    pixmap = ops->create_pixmap(ops->data, ops->map(ops->data));
    if (!pixmap)
        goto fail;

    if (!ops->set_pixmap_bo(ops->data, pixmap))
        goto fail;

    return pixmap;

 fail:
    ops->destroy(ops->data, pixmap, own_data ? buffer : NULL);
    return NULL;
}

#endif
