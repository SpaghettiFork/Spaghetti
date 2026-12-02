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
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial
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
 */

#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include "soft2d_priv.h"

DevPrivateKeyRec soft2d_pixmap_private_key;
DevPrivateKeyRec soft2d_screen_private_key;

static void soft2d_validate_gc(GCPtr pGC, unsigned long changes,
                               DrawablePtr drawable);
static int soft2d_create_gc(GCPtr pGC);
static void soft2d_destroy_gc(GCPtr pGC);

static GCOps soft2dGCOps;
static GCFuncs soft2dGCFuncs = {
    soft2d_validate_gc,
    miChangeGC,
    miCopyGC,
    soft2d_destroy_gc,
    miChangeClip,
    miDestroyClip,
    miCopyClip
};

static RegionPtr
soft2d_copy_area(DrawablePtr pSrc, DrawablePtr pDst, GCPtr pGC,
                 int srcx, int srcy, int width, int height,
                 int dstx, int dsty)
{
    struct soft2d_access access = { 0 };
    RegionPtr exposed;

    soft2d_add_access(&access, pSrc, SOFT2D_READ);
    soft2d_add_access(&access, pDst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return NULL;

    exposed = fbCopyArea(pSrc, pDst, pGC, srcx, srcy, width, height, dstx, dsty);
    soft2d_end_access(&access);
    return exposed;
}

static void
soft2d_get_image(DrawablePtr pDrawable, int x, int y, int w, int h,
                 unsigned int format, unsigned long planeMask, char *d)
{
    ScreenPtr screen = pDrawable->pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    struct soft2d_access access = { 0 };

    soft2d_add_access(&access, pDrawable, SOFT2D_READ);
    if (!soft2d_begin_access(&access)) {
        size_t stride = format == ZPixmap ?
            PixmapBytePad(w, pDrawable->depth) : BitmapBytePad(w);

        memset(d, 0, stride * h);
        return;
    }

    spriv->saved_GetImage(pDrawable, x, y, w, h, format, planeMask, d);
    soft2d_end_access(&access);
}

static void
soft2d_add_picture_access(struct soft2d_access *access, PicturePtr picture,
                          enum soft2d_access_mode mode)
{
    if (!picture)
        return;

    soft2d_add_access(access, picture->pDrawable, mode);
    if (picture->alphaMap)
        soft2d_add_access(access, picture->alphaMap->pDrawable, mode);
}

static void
soft2d_composite(CARD8 op, PicturePtr pSrc, PicturePtr pMask, PicturePtr pDst,
                 INT16 xSrc, INT16 ySrc, INT16 xMask, INT16 yMask,
                 INT16 xDst, INT16 yDst, CARD16 width, CARD16 height)
{
    ScreenPtr screen = pDst->pDrawable->pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);

    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, pSrc, SOFT2D_READ);
    soft2d_add_picture_access(&access, pMask, SOFT2D_READ);
    soft2d_add_picture_access(&access, pDst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_Composite(op, pSrc, pMask, pDst, xSrc, ySrc,
                           xMask, yMask, xDst, yDst, width, height);
    soft2d_end_access(&access);
}

static void
soft2d_validate_gc(GCPtr pGC, unsigned long changes, DrawablePtr drawable)
{
    fbValidateGC(pGC, changes, drawable);
    pGC->ops = &soft2dGCOps;
}

static int
soft2d_create_gc(GCPtr pGC)
{
    ScreenPtr screen = pGC->pScreen;
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    int ret;

    ret = spriv->saved_CreateGC(pGC);
    if (ret) {
        pGC->funcs = &soft2dGCFuncs;
        pGC->ops = &soft2dGCOps;
    }

    return ret;
}

static void
soft2d_destroy_gc(GCPtr pGC)
{
    miDestroyGC(pGC);
}

static Bool
soft2d_gc_close_screen(ScreenPtr screen)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    PictureScreenPtr ps = GetPictureScreenIfSet(screen);

    ps->Composite = spriv->saved_Composite;
    screen->GetImage = spriv->saved_GetImage;
    screen->CreateGC = spriv->saved_CreateGC;
    screen->CloseScreen = spriv->saved_GCCloseScreen;

    return screen->CloseScreen(screen);
}

Bool
soft2d_init_gc(ScreenPtr screen)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    PictureScreenPtr ps = GetPictureScreenIfSet(screen);

    if (!spriv)
        return FALSE;

    spriv->saved_CreateGC = screen->CreateGC;
    screen->CreateGC = soft2d_create_gc;

    soft2dGCOps = fbGCOps;
    soft2dGCOps.CopyArea = soft2d_copy_area;

    spriv->saved_GetImage = screen->GetImage;
    screen->GetImage = soft2d_get_image;

    spriv->saved_Composite = ps->Composite;
    ps->Composite = soft2d_composite;

    spriv->saved_GCCloseScreen = screen->CloseScreen;
    screen->CloseScreen = soft2d_gc_close_screen;

    return TRUE;
}
