/*
 * Copyright © 2010 Intel Corporation.
 * Copyright @ 2022 Raspberry Pi Ltd
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without
 * restriction, including without limitation the rights to use, copy,
 * modify, merge, publish, distribute, sublicense, and/or sell copies
 * of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including
 * the next paragraph) shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
 * HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Authors:
 *    Zhigang Gong <zhigang.gong@linux.intel.com>
 *    Christopher Michael <cmichael@igalia.com>
 *    Juan A. Suarez <jasuarez@igalia.com>
 */

#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include "xf86.h"
#include "dri3.h"
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include "fb.h"
#include "gcstruct.h"
#include "picturestr.h"
#include "os/xserver_poll.h"
#include <poll.h>
#include "soft2d_priv.h"

static Bool soft2d_modifiers_get(ScreenPtr screen, uint32_t format,
                                   uint32_t *num, uint64_t **modifiers);
static Bool soft2d_pixmap_make_exportable(PixmapPtr pixmap, Bool mods);

static void
soft2d_release_backing(struct soft2d_pixmap_priv *priv)
{
    if (priv->bo_map_size) {
        munmap(priv->bo_map, priv->bo_map_size);
        close(priv->dma_buf_fd);
    }
    if (priv->bo)
        gbm_bo_destroy(priv->bo);
}

static Bool
soft2d_map_pixmap(PixmapPtr pixmap, struct gbm_bo *bo, int width, int height,
                  uint32_t stride, uint32_t offset)
{
    ScreenPtr screen = pixmap->drawable.pScreen;
    struct soft2d_pixmap_priv *priv = soft2dGetPixmapPriv(pixmap);
    unsigned int row_size;
    uint64_t end;
    struct stat st;
    off_t size;
    void *base;
    int fd, flags, access;
    int prot = PROT_READ;

    if (!width || !height)
        return FALSE;

    if (gbm_bo_get_plane_count(bo) != 1)
        return FALSE;

    row_size = PixmapBytePad(width, pixmap->drawable.depth);
    if (stride < row_size || stride > INT_MAX)
        return FALSE;
    if (stride % sizeof(FbBits))
        return FALSE;
    if (offset % sizeof(FbBits))
        return FALSE;

    end = (uint64_t) offset + (uint64_t) (height - 1) * stride + row_size;
    fd = gbm_bo_get_fd(bo);
    if (fd < 0)
        return FALSE;

    flags = fcntl(fd, F_GETFL);
    if (flags < 0) {
        close(fd);
        return FALSE;
    }

    access = flags & O_ACCMODE;
    if (access != O_RDONLY && access != O_RDWR) {
        close(fd);
        return FALSE;
    }
    if (access == O_RDWR)
        prot |= PROT_WRITE;

    size = lseek(fd, 0, SEEK_END);
    if (size < 0 || (uint64_t) size > SIZE_MAX || end > (uint64_t) size ||
        fstat(fd, &st) < 0) {
        close(fd);
        return FALSE;
    }

    base = mmap(NULL, size, prot, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        close(fd);
        return FALSE;
    }

    if (!screen->ModifyPixmapHeader(pixmap, width, height, 0, 0,
                                    stride, (char *) base + offset)) {
        munmap(base, size);
        close(fd);
        return FALSE;
    }

    soft2d_release_backing(priv);
    priv->bo = bo;
    priv->bo_map = base;
    priv->bo_map_size = size;
    priv->dma_buf_dev = st.st_dev;
    priv->dma_buf_ino = st.st_ino;
    priv->dma_buf_fd = fd;
    priv->read_only = access == O_RDONLY;
    return TRUE;
}

static Bool
soft2d_pixmap_make_exportable(PixmapPtr pixmap, Bool mods)
{
    ScreenPtr screen = pixmap->drawable.pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    struct soft2d_pixmap_priv *pixmap_priv, *exported_priv;
    uint32_t format = GBM_FORMAT_ARGB8888;
    struct gbm_bo *bo = NULL;
    PixmapPtr exported;
    void *baddr;
    GCPtr sgc;
    struct soft2d_access access = { 0 };
    Bool copied;

    pixmap_priv = soft2dGetPixmapPriv(pixmap);

    if (pixmap_priv->bo &&
        (mods || !pixmap_priv->use_modifiers))
        return TRUE;

    if (pixmap->drawable.bitsPerPixel != 32)
        return FALSE;

    switch (pixmap->drawable.depth) {
    case 16:
        format = GBM_FORMAT_RGB565;
        break;
    case 24:
        format = GBM_FORMAT_XRGB8888;
        break;
    case 30:
        format = GBM_FORMAT_ARGB2101010;
        break;
    default:
        format = GBM_FORMAT_ARGB8888;
        break;
    }

    exported = fbCreatePixmap(screen, 0, 0, pixmap->drawable.depth, 0);
    if (!exported)
        return FALSE;
    exported_priv = soft2dGetPixmapPriv(exported);

    if (mods) {
        uint32_t num;
        uint64_t *modifiers = NULL;

        soft2d_modifiers_get(screen, format, &num, &modifiers);

        bo = gbm_bo_create_with_modifiers(spriv->gbm,
                                          pixmap->drawable.width,
                                          pixmap->drawable.height,
                                          format, modifiers, num);
        if (bo)
            exported_priv->use_modifiers = TRUE;
        free(modifiers);
    }

    if (!bo) {
        uint32_t flags = GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT;

        if (pixmap->usage_hint == CREATE_PIXMAP_USAGE_SHARED)
            flags |= GBM_BO_USE_LINEAR;

        bo = gbm_bo_create(spriv->gbm, pixmap->drawable.width,
                           pixmap->drawable.height, format, flags);
        if (!bo)
            goto map_fail;
    }

    if (!soft2d_map_pixmap(exported, bo, pixmap->drawable.width,
                           pixmap->drawable.height, gbm_bo_get_stride(bo),
                           gbm_bo_get_offset(bo, 0))) {
        gbm_bo_destroy(bo);
        goto map_fail;
    }
    baddr = exported->devPrivate.ptr;

    sgc = GetScratchGC(pixmap->drawable.depth, screen);
    if (!sgc)
        goto map_fail;
    ValidateGC(&exported->drawable, sgc);
    soft2d_add_access(&access, &pixmap->drawable, SOFT2D_READ);
    soft2d_add_access(&access, &exported->drawable, SOFT2D_READ_WRITE);
    copied = soft2d_begin_access(&access);
    if (copied) {
        fbCopyArea(&pixmap->drawable, &exported->drawable, sgc, 0, 0,
                   pixmap->drawable.width, pixmap->drawable.height, 0, 0);
        copied = soft2d_end_access(&access);
    }
    FreeScratchGC(sgc);
    if (!copied)
        goto map_fail;

    if (!screen->ModifyPixmapHeader(pixmap, pixmap->drawable.width,
                                    pixmap->drawable.height, 0, 0,
                                    exported->devKind, baddr))
        goto map_fail;

    soft2d_buffers_exchange(pixmap, exported);
    soft2d_destroy_pixmap(exported);
    return TRUE;

map_fail:
    soft2d_destroy_pixmap(exported);
    return FALSE;
}

Bool
soft2d_pixmap_from_gbm_bo(PixmapPtr pixmap, struct gbm_bo *bo)
{
    struct soft2d_pixmap_priv *priv = soft2dGetPixmapPriv(pixmap);
    uint32_t stride, w, h;

    if (!priv)
        return FALSE;

    w = gbm_bo_get_width(bo);
    h = gbm_bo_get_height(bo);
    stride = gbm_bo_get_stride(bo);

    if (!soft2d_map_pixmap(pixmap, bo, w, h, stride, gbm_bo_get_offset(bo, 0)))
        return FALSE;

    priv->use_modifiers =
        gbm_bo_get_modifier(bo) != DRM_FORMAT_MOD_INVALID &&
        gbm_bo_get_modifier(bo) != DRM_FORMAT_MOD_LINEAR;
    return TRUE;
}

Bool
soft2d_back_pixmap_from_fd(PixmapPtr pixmap, int fd,
                            CARD16 width, CARD16 height,
                            CARD16 stride, CARD8 depth, CARD8 bpp)
{
    ScreenPtr screen = pixmap->drawable.pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    struct gbm_import_fd_data import = { 0 };
    struct gbm_bo *bo;

    if ((bpp != 32) ||
        !(depth == 24 || depth == 32 || depth == 30) || width == 0 || height == 0)
        return FALSE;

    import.fd = fd;
    import.width = width;
    import.height = height;
    import.stride = stride;

    switch (depth) {
    case 16:
        import.format = GBM_FORMAT_RGB565;
        break;
    case 24:
        import.format = GBM_FORMAT_XRGB8888;
        break;
    case 30:
        import.format = GBM_FORMAT_ARGB2101010;
        break;
    default:
        import.format = GBM_FORMAT_ARGB8888;
        break;
    }

    bo = gbm_bo_import(spriv->gbm, GBM_BO_IMPORT_FD, &import, 0);
    if (!bo) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR,
                   "Failed to import bo (%s)\n", strerror(errno));
        return FALSE;
    }

    if (gbm_bo_get_offset(bo, 0) ||
        !soft2d_map_pixmap(pixmap, bo, width, height, stride, 0)) {
        gbm_bo_destroy(bo);
        return FALSE;
    }
    soft2dGetPixmapPriv(pixmap)->use_modifiers = FALSE;
    return TRUE;
}

static int
soft2d_render_node(int fd, struct stat *st)
{
    if (fstat(fd, st)) return -1;
    if (!S_ISCHR(st->st_mode)) return -1;
    return (st->st_rdev & 0x80);
}

static int
soft2d_open(ScreenPtr screen, RRProviderPtr provider, int *out)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    struct stat buff;
    char *dev;
    int fd = -1;

    dev = drmGetDeviceNameFromFd2(spriv->fd);

#ifdef O_CLOEXEC
    fd = open(dev, O_RDWR | O_CLOEXEC);
#endif
    if (fd < 0)
        fd = open(dev, O_RDWR);

    free(dev);
    if (fd < 0)
        return -BadMatch;

    if (fstat(fd, &buff)) {
        close(fd);
        return -BadMatch;
    }

    if (!soft2d_render_node(fd, &buff)) {
        drm_magic_t magic;

        if ((drmGetMagic(fd, &magic)) || (drmAuthMagic(spriv->fd, magic))) {
            close(fd);
            return -BadMatch;
        }
    }

    *out = fd;
    return Success;
}

static Bool
soft2d_formats_get(ScreenPtr screen, CARD32 *num, CARD32 **formats)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    if (_X_LIKELY(spriv->get_formats))
        return spriv->get_formats(screen, num, formats);
    else
        return FALSE;
}

void
soft2d_set_formats_func(ScreenPtr screen, dri3_get_formats_proc func)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    spriv->get_formats = func;
}

void
soft2d_set_modifiers_func(ScreenPtr screen, dri3_get_modifiers_proc func)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    spriv->get_modifiers = func;
}

void
soft2d_set_drawable_modifiers_func(ScreenPtr screen,
                                   dri3_get_drawable_modifiers_proc func)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    spriv->get_drawable_modifiers = func;
}

static Bool
soft2d_modifiers_get(ScreenPtr screen, uint32_t format,
                     uint32_t *num, uint64_t **modifiers)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    if (_X_LIKELY(spriv->get_modifiers))
        return spriv->get_modifiers(screen, format, num, modifiers);
    else
        return FALSE;
}

static Bool
soft2d_get_drawable_modifiers(DrawablePtr draw, uint32_t format,
                              uint32_t *num, uint64_t **modifiers)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(draw->pScreen);

    if (_X_LIKELY(spriv->get_drawable_modifiers))
        return spriv->get_drawable_modifiers(draw, format, num, modifiers);
    else
        return FALSE;
}

PixmapPtr
soft2d_pixmap_from_fds(ScreenPtr screen, CARD8 num, const int *fds,
                        CARD16 width, CARD16 height, const CARD32 *strides,
                        const CARD32 *offsets, CARD8 depth, CARD8 bpp, uint64_t modifier)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    PixmapPtr pixmap;
    Bool ret = FALSE;
    int i;

    if (num > GBM_MAX_PLANES)
        return NULL;
    if (!width || !height)
        return NULL;
    if (modifier == DRM_FORMAT_MOD_INVALID &&
        (offsets[0] || strides[0] > UINT16_MAX))
        return NULL;

    pixmap = fbCreatePixmap(screen, 0, 0, depth, 0);
    if (!pixmap)
        return NULL;

    if (modifier != DRM_FORMAT_MOD_INVALID) {
        struct gbm_import_fd_modifier_data import = {0};
        struct gbm_bo *bo;

        import.width = width;
        import.height = height;
        import.num_fds = num;
        import.modifier = modifier;
        for (i = 0; i < num; i++) {
            import.fds[i] = fds[i];
            import.strides[i] = strides[i];
            import.offsets[i] = offsets[i];
        }

        switch (depth) {
        case 16:
            import.format = GBM_FORMAT_RGB565;
            break;
        case 24:
            import.format = GBM_FORMAT_XRGB8888;
            break;
        case 30:
            import.format = GBM_FORMAT_ARGB2101010;
            break;
        default:
            import.format = GBM_FORMAT_ARGB8888;
            break;
        }

        bo = gbm_bo_import(spriv->gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, 0);
        if (!bo)
            goto map_fail;

        if (!soft2d_map_pixmap(pixmap, bo, width, height, strides[0],
                               offsets[0])) {
            gbm_bo_destroy(bo);
            goto map_fail;
        }
        soft2dGetPixmapPriv(pixmap)->use_modifiers = TRUE;
        ret = TRUE;
    } else {
        if (num == 1)
            ret = soft2d_back_pixmap_from_fd(pixmap, fds[0], width, height,
                                              strides[0], depth, bpp);
    }

map_fail:
    if (ret == FALSE) {
        screen->DestroyPixmap(pixmap);
        return NULL;
    }

    return pixmap;
}

static int
soft2d_fds_from_pixmap(ScreenPtr screen, PixmapPtr pixmap, int *fds,
                        uint32_t *strides, uint32_t *offsets, uint64_t *modifier)
{
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    struct soft2d_pixmap_priv * ppriv;
    struct gbm_bo *bo;
    int num, i;
#ifndef GBM_BO_FD_FOR_PLANE
    int32_t first_handle;
#endif

    if (!soft2d_pixmap_make_exportable(pixmap, TRUE))
        return 0;

    ppriv = soft2dGetPixmapPriv(pixmap);

    if (!ppriv->bo)
        ppriv->bo = soft2d_gbm_bo_from_pixmap(screen, pixmap);

    bo = ppriv->bo;
    if (!bo) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR,
                   "soft2d_fds_from_pixmap: pixmap has no bo\n");
        return 0;
    }

    num = gbm_bo_get_plane_count(bo);
    if (num < 1 || num > GBM_MAX_PLANES)
        return 0;

#ifndef GBM_BO_FD_FOR_PLANE
    first_handle = gbm_bo_get_handle_for_plane(bo, 0).s32;
#endif
    for (i = 0; i < num; i++) {
        if (ppriv->read_only) {
            fds[i] = fcntl(ppriv->dma_buf_fd, F_DUPFD_CLOEXEC, 0);
        } else {
#ifdef GBM_BO_FD_FOR_PLANE
            fds[i] = gbm_bo_get_fd_for_plane(bo, i);
#else
            /* The primary FD can describe other planes that share its handle. */
            if (i > 0) {
                int32_t handle = gbm_bo_get_handle_for_plane(bo, i).s32;

                if (first_handle == -1 || handle != first_handle)
                    goto fail;
            }
            fds[i] = gbm_bo_get_fd(bo);
#endif
        }
        if (fds[i] < 0)
            goto fail;

        strides[i] = gbm_bo_get_stride_for_plane(bo, i);
        offsets[i] = gbm_bo_get_offset(bo, i);
    }
    *modifier = gbm_bo_get_modifier(bo);
    return num;

fail:
    while (i > 0)
        close(fds[--i]);
    return 0;
}

static inline int
soft2d_export_fd(const struct soft2d_pixmap_priv *priv)
{
    if (priv->read_only)
        return fcntl(priv->dma_buf_fd, F_DUPFD_CLOEXEC, 0);
    else
        return gbm_bo_get_fd(priv->bo);
}

int
soft2d_shareable_fd_from_pixmap(ScreenPtr screen, PixmapPtr pixmap,
                                CARD16 *stride, CARD32 *size)
{
    unsigned ohint = pixmap->usage_hint;
    struct soft2d_pixmap_priv * ppriv;
    struct gbm_bo *bo;
    uint32_t pitch;
    size_t buffer_size;
    int fd = -1;

    ppriv = soft2dGetPixmapPriv(pixmap);
    if (!ppriv)
        return -1;

    pixmap->usage_hint = CREATE_PIXMAP_USAGE_SHARED;

    if (!ppriv->bo)
        ppriv->bo = soft2d_gbm_bo_from_pixmap(screen, pixmap);

    bo = ppriv->bo;
    if (!bo)
        goto out;

    if (gbm_bo_get_plane_count(bo) != 1)
        goto out;

    if (gbm_bo_get_offset(bo, 0))
        goto out;

    pitch = gbm_bo_get_stride(bo);
    if (!pitch || pitch > UINT16_MAX)
        goto out;

    buffer_size = ppriv->bo_map_size;
    if (buffer_size > UINT32_MAX ||
        buffer_size < (uint64_t) pitch * gbm_bo_get_height(bo))
        goto out;

    fd = soft2d_export_fd(ppriv);
    if (fd < 0)
        goto out;

    *stride = pitch;
    *size = buffer_size;

out:
    pixmap->usage_hint = ohint;
    return fd;
}

struct gbm_bo *
soft2d_gbm_bo_from_pixmap(ScreenPtr screen, PixmapPtr pixmap)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    struct soft2d_pixmap_priv * ppriv;
    uint32_t format = GBM_FORMAT_ARGB8888;
    struct gbm_bo *bo;
    uint32_t num;
    uint64_t *modifiers = NULL;

    ppriv = soft2dGetPixmapPriv(pixmap);
    if (pixmap == screen->GetScreenPixmap(screen) && (!ppriv || !ppriv->bo))
        return NULL;

    if (!soft2d_pixmap_make_exportable(pixmap, TRUE))
        return NULL;

    if (ppriv->bo)
        return ppriv->bo;

    switch (pixmap->drawable.depth) {
    case 16:
        format = GBM_FORMAT_RGB565;
        break;
    case 24:
        format = GBM_FORMAT_XRGB8888;
        break;
    case 30:
        format = GBM_FORMAT_ARGB2101010;
        break;
    default:
        format = GBM_FORMAT_ARGB8888;
        break;
    }

    soft2d_modifiers_get(screen, format, &num, &modifiers);

    bo = gbm_bo_create_with_modifiers(spriv->gbm,
                                      pixmap->drawable.width,
                                      pixmap->drawable.height,
                                      format, modifiers, num);
    free(modifiers);

    if (!bo) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR,
                   "Failed to make GBM bo (%s)\n", strerror(errno));
        return NULL;
    }

    return bo;
}

Bool
soft2d_destroy_pixmap(PixmapPtr pixmap)
{
    if (pixmap->refcnt == 1) {
        struct soft2d_pixmap_priv * ppriv = soft2dGetPixmapPriv(pixmap);

        if (ppriv)
            soft2d_release_backing(ppriv);
    }

    fbDestroyPixmap(pixmap);
    return TRUE;
}

static Bool
soft2d_flink_name_get(int fd, int handle, int *name)
{
    struct drm_gem_flink f;

    f.handle = handle;
    if (ioctl(fd, DRM_IOCTL_GEM_FLINK, &f) < 0) {
        if (errno == ENODEV) {
            *name = handle;
            return TRUE;
        } else {
            return FALSE;
        }
    }

    *name = f.name;
    return TRUE;
}

static void
soft2d_bo_name_get(int fd, struct gbm_bo *bo, int *name)
{
    union gbm_bo_handle hdl;

    hdl = gbm_bo_get_handle(bo);
    if (!soft2d_flink_name_get(fd, hdl.u32, name))
      *name = -1;
}

int
soft2d_pixmap_name_get(PixmapPtr pixmap, CARD16 *stride, CARD32 *size)
{
    ScreenPtr screen = pixmap->drawable.pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    struct soft2d_pixmap_priv * ppriv;
    struct gbm_bo *bo;
    int fd = -1;

    ppriv = soft2dGetPixmapPriv(pixmap);

    if (!soft2d_pixmap_make_exportable(pixmap, TRUE))
        goto fail;

    bo = ppriv->bo;
    if (!bo)
        goto fail;

    pixmap->devKind = gbm_bo_get_stride(bo);
    soft2d_bo_name_get(spriv->fd, bo, &fd);
    *stride = pixmap->devKind;
    *size = pixmap->devKind * gbm_bo_get_height(bo);

fail:
    return fd;
}

void
soft2d_buffers_exchange(PixmapPtr front, PixmapPtr back)
{
    struct soft2d_pixmap_priv *fpriv, *bpriv;

    fpriv = soft2dGetPixmapPriv(front);
    bpriv = soft2dGetPixmapPriv(back);

    XORG_EXCHANGE(*fpriv, *bpriv)
}

static Bool
soft2d_close_screen(ScreenPtr screen)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    screen->DestroyPixmap = spriv->saved_DestroyPixmap;
    screen->CloseScreen = spriv->saved_CloseScreen;

    return screen->CloseScreen(screen);
}

static const dri3_screen_info_rec soft2d_screen_info = {
    .version = 2,

    .open = soft2d_open,
    .fd_from_pixmap = soft2d_shareable_fd_from_pixmap,

    .pixmap_from_fds = soft2d_pixmap_from_fds,
    .fds_from_pixmap = soft2d_fds_from_pixmap,

    .get_formats = soft2d_formats_get,
    .get_modifiers = soft2d_modifiers_get,
    .get_drawable_modifiers = soft2d_get_drawable_modifiers,
};

Bool
soft2d_init(ScreenPtr screen, struct gbm_device *gbm, int fd)
{
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    struct soft2d_screen_priv *spriv;

    if (!dixRegisterPrivateKey(&soft2d_screen_private_key,
                               PRIVATE_SCREEN,
                               sizeof(struct soft2d_screen_priv)))
        return FALSE;

    if (!dixRegisterPrivateKey(&soft2d_pixmap_private_key,
                               PRIVATE_PIXMAP,
                               sizeof(struct soft2d_pixmap_priv)))
        return FALSE;

    spriv = soft2dGetScreenPriv(screen);
    spriv->gbm = gbm;
    spriv->fd = fd;

    if (!soft2d_init_gc(screen)) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "soft2d: GC init failed\n");
        return FALSE;
    }

    spriv->saved_DestroyPixmap = screen->DestroyPixmap;
    screen->DestroyPixmap = soft2d_destroy_pixmap;

    spriv->saved_CloseScreen = screen->CloseScreen;
    screen->CloseScreen = soft2d_close_screen;

    if (!soft2d_sync_init(screen)) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "soft2d: SYNC initialization failed\n");
        return FALSE;
    }

    if (!dri3_screen_init(screen, &soft2d_screen_info)) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "soft2d: DRI3 initialization failed\n");
        return FALSE;
    }

    return TRUE;
}

