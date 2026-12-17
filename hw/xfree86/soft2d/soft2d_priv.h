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
#ifndef SOFT2D_PRIV_H
#define SOFT2D_PRIV_H

#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include <errno.h>
#include "xf86.h"
#include "xf86Crtc.h"
#include "xf86drm.h"
#include <drm.h>
#include "dri3.h"
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <gbm.h>
#include "fb.h"
#include "gcstruct.h"
#include "picturestr.h"
#include "os/xserver_poll.h"
#include <poll.h>

#include "soft2d.h"

#ifdef XSYNC
#include "misync.h"
#include "misyncfd.h"
#ifdef HAVE_XSHMFENCE
#include "misyncshm.h"
#endif
#endif

struct soft2d_pixmap_priv {
    struct gbm_bo *bo;
    size_t bo_map_size;
    void *bo_map;
    dev_t dma_buf_dev;
    ino_t dma_buf_ino;
    int dma_buf_fd;
    Bool use_modifiers;
    Bool read_only;
};

struct soft2d_screen_priv {
    struct gbm_device *gbm;
    int fd;

    dri3_get_formats_proc            get_formats;
    dri3_get_modifiers_proc          get_modifiers;
    dri3_get_drawable_modifiers_proc get_drawable_modifiers;

    CreateGCProcPtr      saved_CreateGC;
    DestroyPixmapProcPtr saved_DestroyPixmap;
    CloseScreenProcPtr   saved_CloseScreen;
    CloseScreenProcPtr   saved_GCCloseScreen;
    GetImageProcPtr      saved_GetImage;
    GetSpansProcPtr      saved_GetSpans;
    CopyWindowProcPtr    saved_CopyWindow;
    ChangeWindowAttributesProcPtr saved_ChangeWindowAttributes;
    CompositeProcPtr     saved_Composite;
    CompositeRectsProcPtr saved_CompositeRects;
    GlyphsProcPtr        saved_Glyphs;
    TrapezoidsProcPtr    saved_Trapezoids;
    TrianglesProcPtr     saved_Triangles;
    AddTrapsProcPtr      saved_AddTraps;
#ifdef XSYNC
    SyncScreenFuncsRec   saved_sync_funcs;
    SyncFdScreenFuncsRec saved_sync_fd_funcs;
#endif
};

extern DevPrivateKeyRec soft2d_pixmap_private_key;
extern DevPrivateKeyRec soft2d_screen_private_key;

#define soft2dGetPixmapPriv(p) \
    ((struct soft2d_pixmap_priv *)dixGetPrivateAddr(&(p)->devPrivates, &soft2d_pixmap_private_key))
#define soft2dGetScreenPriv(s) \
    ((struct soft2d_screen_priv *)dixLookupPrivate(&(s)->devPrivates, &soft2d_screen_private_key))

enum soft2d_access_mode {
    SOFT2D_READ = 1 << 0,
    SOFT2D_WRITE = 1 << 1,
    SOFT2D_READ_WRITE = SOFT2D_READ | SOFT2D_WRITE,
};

struct soft2d_access_buffer {
    struct soft2d_pixmap_priv *priv;
    enum soft2d_access_mode mode;
    Bool started;
};

#define SOFT2D_ACCESS_BUFFERS_PER_PICTURE 2
#define SOFT2D_ACCESS_PICTURES 3

#define SOFT2D_MAX_ACCESS_BUFFERS \
    (SOFT2D_ACCESS_PICTURES * SOFT2D_ACCESS_BUFFERS_PER_PICTURE)

_Static_assert(SOFT2D_MAX_ACCESS_BUFFERS >= 6,
               "Composite needs src, mask, and dst plus their alpha maps");

struct soft2d_access {
    struct soft2d_access *previous;
    unsigned count;
    Bool denied;
    struct soft2d_access_buffer buffers[SOFT2D_MAX_ACCESS_BUFFERS];
};

void
soft2d_add_access(struct soft2d_access *access, DrawablePtr drawable,
                  enum soft2d_access_mode mode);

Bool
soft2d_begin_access(struct soft2d_access *access);

Bool
soft2d_end_access(struct soft2d_access *access);

Bool
soft2d_init_gc(ScreenPtr screen);

Bool
soft2d_screen_init(ScreenPtr screen);

Bool
soft2d_sync_init(ScreenPtr screen);

Bool
soft2d_destroy_pixmap(PixmapPtr pixmap);

int
soft2d_pixmap_name_get(PixmapPtr pixmap, CARD16 *stride, CARD32 *size);

void
soft2d_buffers_exchange(PixmapPtr front, PixmapPtr back);

#endif /* SOFT2D_PRIV_H */
