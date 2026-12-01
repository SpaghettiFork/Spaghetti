/*
 * Copyright © 2007 Red Hat, Inc.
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
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * Authors:
 *    Dave Airlie <airlied@redhat.com>
 *
 */

#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include "dumb_bo.h"

#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

struct dumb_bo_handle {
    struct dumb_bo_handle *next;
    uint32_t handle;
    unsigned refs;
    int fd;
    bool dumb;
};

static struct dumb_bo_handle *handles;

static void
add_bo_handle(struct dumb_bo_handle *ref, int fd, uint32_t handle, bool dumb)
{
    *ref = (struct dumb_bo_handle) {
        .next = handles,
        .handle = handle,
        .refs = 1,
        .fd = fd,
        .dumb = dumb,
    };
    handles = ref;
}

struct dumb_bo_handle *
dumb_bo_import(int fd, int dma_fd, uint32_t *handle)
{
    struct dumb_bo_handle *new_ref = malloc(sizeof(*new_ref));

    if (!new_ref)
        return NULL;
    if (drmPrimeFDToHandle(fd, dma_fd, handle)) {
        free(new_ref);
        return NULL;
    }

    /* PRIME can return the handle already owned by an alias on this fd. */
    for (struct dumb_bo_handle *ref = handles; ref; ref = ref->next) {
        if (ref->fd == fd && ref->handle == *handle) {
            ref->refs++;
            free(new_ref);
            return ref;
        }
    }

    add_bo_handle(new_ref, fd, *handle, false);
    return new_ref;
}

void
dumb_bo_unref(struct dumb_bo_handle *ref)
{
    if (--ref->refs)
        return;

    struct dumb_bo_handle **link = &handles;

    while (*link != ref) {
        assert(*link);
        link = &(*link)->next;
    }

    *link = ref->next;
    if (ref->dumb) {
        struct drm_mode_destroy_dumb destroy;

        memset(&destroy, 0, sizeof(destroy));
        destroy.handle = ref->handle;
        drmIoctl(ref->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    } else {
        struct drm_gem_close close;

        memset(&close, 0, sizeof(close));
        close.handle = ref->handle;
        drmIoctl(ref->fd, DRM_IOCTL_GEM_CLOSE, &close);
    }
    free(ref);
}

struct dumb_bo *
dumb_bo_create(int fd,
               const unsigned width, const unsigned height, const unsigned bpp)
{
    struct drm_mode_create_dumb arg;
    struct dumb_bo *bo = calloc(1, sizeof(*bo));
    struct dumb_bo_handle *ref = malloc(sizeof(*ref));

    if (!bo || !ref)
        goto err_free;

    memset(&arg, 0, sizeof(arg));
    arg.width = width;
    arg.height = height;
    arg.bpp = bpp;

    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &arg))
        goto err_free;

    add_bo_handle(ref, fd, arg.handle, true);
    bo->ref = ref;
    bo->handle = arg.handle;
    bo->size = arg.size;
    bo->pitch = arg.pitch;

    return bo;
 err_free:
    free(ref);
    free(bo);
    return NULL;
}

int
dumb_bo_map(int fd, struct dumb_bo *bo)
{
    struct drm_mode_map_dumb arg;
    int ret;
    void *map;

    if (bo->ptr) {
        return 0;
    }

    memset(&arg, 0, sizeof(arg));
    arg.handle = bo->handle;

    ret = drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &arg);
    if (ret)
        return ret;

    map = mmap(0, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, arg.offset);
    if (map == MAP_FAILED)
        return -errno;

    bo->ptr = map;
    return 0;
}

void
dumb_bo_destroy(struct dumb_bo *bo)
{
    if (!bo)
        return;

    if (bo->ptr)
        munmap(bo->ptr, bo->size);

    dumb_bo_unref(bo->ref);
    free(bo);
}

struct dumb_bo *
dumb_bo_from_fd(int fd, int dma_fd, int pitch, int size)
{
    struct dumb_bo *bo = calloc(1, sizeof(*bo));

    if (!bo)
        return NULL;

    bo->ref = dumb_bo_import(fd, dma_fd, &bo->handle);
    if (!bo->ref) {
        free(bo);
        return NULL;
    }
    bo->pitch = pitch;
    bo->size = size;
    return bo;
}
