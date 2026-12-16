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
#include "dumb_bo.h"

#include <stdio.h>
#include <stdlib.h>
#include <xf86drm.h>

enum {
    PRIMARY_FD = 9,
    OTHER_FD = 10,
    DMA_FD = 11,
    HANDLE = 31,
    WIDTH = 16,
    HEIGHT = 16,
    BPP = 32,
    PITCH = WIDTH * BPP / 8,
    SIZE = PITCH * HEIGHT,
};

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s failed at line %d\n", #condition, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static unsigned gem_closes;
static unsigned dumb_destroys;

int
drmIoctl(int fd, unsigned long request, void *arg)
{
    REQUIRE(fd == PRIMARY_FD || fd == OTHER_FD);
    switch (request) {
    case DRM_IOCTL_MODE_CREATE_DUMB: {
        struct drm_mode_create_dumb *create = arg;

        REQUIRE(create->width == WIDTH && create->height == HEIGHT);
        REQUIRE(create->bpp == BPP);
        create->handle = HANDLE;
        create->pitch = PITCH;
        create->size = SIZE;
        return 0;
    }
    case DRM_IOCTL_MODE_DESTROY_DUMB: {
        struct drm_mode_destroy_dumb *destroy = arg;

        REQUIRE(destroy->handle == HANDLE);
        dumb_destroys++;
        return 0;
    }
    case DRM_IOCTL_GEM_CLOSE: {
        struct drm_gem_close *close = arg;

        REQUIRE(close->handle == HANDLE);
        gem_closes++;
        return 0;
    }
    default:
        fputs("Unexpected DRM ioctl\n", stderr);
        exit(EXIT_FAILURE);
    }
}

int
drmPrimeFDToHandle(int fd, int dma_fd, uint32_t *handle)
{
    REQUIRE(fd == PRIMARY_FD || fd == OTHER_FD);
    REQUIRE(dma_fd == DMA_FD);
    *handle = HANDLE;
    return 0;
}

int
main(void)
{
    struct dumb_bo *dumb = dumb_bo_create(PRIMARY_FD, WIDTH, HEIGHT, BPP);
    struct dumb_bo *alias =
        dumb_bo_from_fd(PRIMARY_FD, DMA_FD, PITCH, SIZE);

    REQUIRE(dumb && alias);
    REQUIRE(dumb->handle == alias->handle);
    dumb_bo_destroy(dumb);
    REQUIRE(dumb_destroys == 0 && gem_closes == 0);
    dumb_bo_destroy(alias);
    REQUIRE(dumb_destroys == 1 && gem_closes == 0);

    uint32_t handle = 0;
    struct dumb_bo_handle *first = dumb_bo_import(PRIMARY_FD, DMA_FD, &handle);
    struct dumb_bo_handle *second = dumb_bo_import(PRIMARY_FD, DMA_FD, &handle);
    struct dumb_bo_handle *other = dumb_bo_import(OTHER_FD, DMA_FD, &handle);

    REQUIRE(first && second && other);
    REQUIRE(first == second && first != other);
    dumb_bo_unref(first);
    REQUIRE(gem_closes == 0);
    dumb_bo_unref(other);
    REQUIRE(gem_closes == 1);
    dumb_bo_unref(second);
    REQUIRE(gem_closes == 2 && dumb_destroys == 1);
    return EXIT_SUCCESS;
}
