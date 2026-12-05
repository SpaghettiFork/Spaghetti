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

/* The mi drawing operations reach these fb primitives through the GC ops. */
#define SOFT2D_DRAW(name, fb_draw, patterned, parameters, arguments) \
    static void soft2d_##name parameters \
    { \
        struct soft2d_access access = { 0 }; \
        PixmapPtr pad = patterned ? soft2d_add_pattern_access(&access, dst, gc) : NULL; \
        soft2d_add_access(&access, dst, SOFT2D_READ_WRITE); \
        if (!soft2d_begin_access(&access)) \
            return; \
        if (pad) \
            fbPadPixmap(pad); \
        fb_draw arguments; \
        soft2d_end_access(&access); \
    }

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

static enum soft2d_access_mode
soft2d_source_mode(DrawablePtr drawable, unsigned subwindow_mode)
{
    /* Composite's SourceValidate can paint redirected children into a window. */
    if (drawable && drawable->type == DRAWABLE_WINDOW &&
        subwindow_mode == IncludeInferiors)
        return SOFT2D_READ_WRITE;

    return SOFT2D_READ;
}

static RegionPtr
soft2d_copy_area(DrawablePtr pSrc, DrawablePtr pDst, GCPtr pGC,
                 int srcx, int srcy, int width, int height,
                 int dstx, int dsty)
{
    struct soft2d_access access = { 0 };
    RegionPtr exposed;

    soft2d_add_access(&access, pSrc, soft2d_source_mode(pSrc, pGC->subWindowMode));
    soft2d_add_access(&access, pDst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return NULL;

    exposed = fbCopyArea(pSrc, pDst, pGC, srcx, srcy, width, height, dstx, dsty);
    soft2d_end_access(&access);
    return exposed;
}

static RegionPtr
soft2d_copy_plane(DrawablePtr src, DrawablePtr dst, GCPtr gc,
                  int srcx, int srcy, int width, int height,
                  int dstx, int dsty, unsigned long plane)
{
    struct soft2d_access access = { 0 };
    RegionPtr exposed;

    soft2d_add_access(&access, src, soft2d_source_mode(src, gc->subWindowMode));
    soft2d_add_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return NULL;

    exposed = fbCopyPlane(src, dst, gc, srcx, srcy, width, height, dstx, dsty, plane);
    soft2d_end_access(&access);
    return exposed;
}

static void
soft2d_put_image(DrawablePtr dst, GCPtr gc, int depth, int x, int y,
                  int width, int height, int left_pad, int format, char *pixels)
{
    struct soft2d_access access = { 0 };

    soft2d_add_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    fbPutImage(dst, gc, depth, x, y, width, height, left_pad, format, pixels);
    soft2d_end_access(&access);
}

static Bool
soft2d_pixmap_is_mapped(PixmapPtr pixmap)
{
    return pixmap && soft2dGetPixmapPriv(pixmap)->bo_map_size;
}

static PixmapPtr
soft2d_add_pattern_access(struct soft2d_access *access, DrawablePtr dst, GCPtr gc)
{
    PixmapPtr pattern = NULL;
    Bool pad = FALSE;

    if (gc->fillStyle == FillTiled && !gc->tileIsPixel) {
        pattern = gc->tile.pixmap;
        int bits = pattern->drawable.width * dst->bitsPerPixel;

        pad = bits < FB_UNIT && FbEvenTile(bits);
    }
    else if ((gc->fillStyle == FillStippled ||
              gc->fillStyle == FillOpaqueStippled) && gc->stipple) {
        pattern = gc->stipple;
        pad = pattern->drawable.width * dst->bitsPerPixel < FB_UNIT;
    }

    if (!soft2d_pixmap_is_mapped(pattern))
        return NULL;

    soft2d_add_access(access, &pattern->drawable,
                       pad ? SOFT2D_READ_WRITE : SOFT2D_READ);
    return pad ? pattern : NULL;
}

SOFT2D_DRAW(fill_spans, fbFillSpans, TRUE,
            (DrawablePtr dst, GCPtr gc, int count, DDXPointPtr points,
             int *widths, int sorted),
            (dst, gc, count, points, widths, sorted))

SOFT2D_DRAW(set_spans, fbSetSpans, FALSE,
            (DrawablePtr dst, GCPtr gc, char *pixels, DDXPointPtr points,
             int *widths, int count, int sorted),
            (dst, gc, pixels, points, widths, count, sorted))

SOFT2D_DRAW(poly_point, fbPolyPoint, FALSE,
            (DrawablePtr dst, GCPtr gc, int mode, int count, xPoint *points),
            (dst, gc, mode, count, points))

SOFT2D_DRAW(poly_line, fbPolyLine, TRUE,
            (DrawablePtr dst, GCPtr gc, int mode, int count, DDXPointPtr points),
            (dst, gc, mode, count, points))

SOFT2D_DRAW(poly_segment, fbPolySegment, TRUE,
            (DrawablePtr dst, GCPtr gc, int count, xSegment *segments),
            (dst, gc, count, segments))

SOFT2D_DRAW(poly_arc, fbPolyArc, TRUE,
            (DrawablePtr dst, GCPtr gc, int count, xArc *arcs),
            (dst, gc, count, arcs))

SOFT2D_DRAW(poly_fill_rect, fbPolyFillRect, TRUE,
            (DrawablePtr dst, GCPtr gc, int count, xRectangle *rects),
            (dst, gc, count, rects))

SOFT2D_DRAW(image_glyph_blt, fbImageGlyphBlt, FALSE,
            (DrawablePtr dst, GCPtr gc, int x, int y, unsigned int count,
             CharInfoPtr *glyphs, void *glyph_base),
            (dst, gc, x, y, count, glyphs, glyph_base))

SOFT2D_DRAW(poly_glyph_blt, fbPolyGlyphBlt, TRUE,
            (DrawablePtr dst, GCPtr gc, int x, int y, unsigned int count,
             CharInfoPtr *glyphs, void *glyph_base),
            (dst, gc, x, y, count, glyphs, glyph_base))

#undef SOFT2D_DRAW

static void
soft2d_push_pixels(GCPtr gc, PixmapPtr bitmap, DrawablePtr dst,
                   int width, int height, int x, int y)
{
    struct soft2d_access access = { 0 };

    PixmapPtr pad = soft2d_add_pattern_access(&access, dst, gc);

    soft2d_add_access(&access, &bitmap->drawable, SOFT2D_READ);
    soft2d_add_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    if (pad)
        fbPadPixmap(pad);
    fbPushPixels(gc, bitmap, dst, width, height, x, y);
    soft2d_end_access(&access);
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
soft2d_get_spans(DrawablePtr drawable, int max_width, DDXPointPtr points,
                  int *widths, int count, char *pixels)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(drawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_access(&access, drawable, SOFT2D_READ);
    if (!soft2d_begin_access(&access)) {
        for (int i = 0; i < count; i++) {
            size_t stride = PixmapBytePad(widths[i], drawable->depth);

            memset(pixels, 0, stride);
            pixels += stride;
        }
        return;
    }

    spriv->saved_GetSpans(drawable, max_width, points, widths, count, pixels);
    soft2d_end_access(&access);
}

static void
soft2d_copy_window(WindowPtr window, DDXPointRec old_origin, RegionPtr source)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(window->drawable.pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_access(&access, &window->drawable, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_CopyWindow(window, old_origin, source);
    soft2d_end_access(&access);
}

static Bool
soft2d_change_window_attributes(WindowPtr window, unsigned long mask)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(window->drawable.pScreen);

    /* fb only pads the window pixmaps here. Mapped patterns are padded at use. */
    if ((mask & CWBackPixmap) && window->backgroundState == BackgroundPixmap &&
        soft2d_pixmap_is_mapped(window->background.pixmap))
        mask &= ~CWBackPixmap;
    if ((mask & CWBorderPixmap) && !window->borderIsPixel &&
        soft2d_pixmap_is_mapped(window->border.pixmap))
        mask &= ~CWBorderPixmap;

    return spriv->saved_ChangeWindowAttributes(window, mask);
}

static void
soft2d_add_picture_access(struct soft2d_access *access, PicturePtr picture,
                          enum soft2d_access_mode mode)
{
    if (!picture)
        return;

    if (mode == SOFT2D_READ)
        soft2d_add_access(access, picture->pDrawable,
                          soft2d_source_mode(picture->pDrawable, picture->subWindowMode));
    else
        soft2d_add_access(access, picture->pDrawable, mode);

    if (picture->alphaMap) {
        PicturePtr alpha = picture->alphaMap;

        if (mode == SOFT2D_READ)
            mode = soft2d_source_mode(alpha->pDrawable, alpha->subWindowMode);
        soft2d_add_access(access, alpha->pDrawable, mode);
    }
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
soft2d_composite_rects(CARD8 op, PicturePtr dst, xRenderColor *color,
                       int count, xRectangle *rects)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(dst->pDrawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_CompositeRects(op, dst, color, count, rects);
    soft2d_end_access(&access);
}

static void
soft2d_glyphs(CARD8 op, PicturePtr src, PicturePtr dst, PictFormatPtr mask_format,
              INT16 x, INT16 y, int count, GlyphListPtr lists, GlyphPtr *glyphs)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(dst->pDrawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, src, SOFT2D_READ);
    soft2d_add_picture_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_Glyphs(op, src, dst, mask_format, x, y, count, lists, glyphs);
    soft2d_end_access(&access);
}

static void
soft2d_trapezoids(CARD8 op, PicturePtr src, PicturePtr dst,
                  PictFormatPtr mask_format, INT16 x, INT16 y,
                  int count, xTrapezoid *traps)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(dst->pDrawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, src, SOFT2D_READ);
    soft2d_add_picture_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_Trapezoids(op, src, dst, mask_format, x, y, count, traps);
    soft2d_end_access(&access);
}

static void
soft2d_triangles(CARD8 op, PicturePtr src, PicturePtr dst,
                  PictFormatPtr mask_format, INT16 x, INT16 y,
                  int count, xTriangle *triangles)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(dst->pDrawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, src, SOFT2D_READ);
    soft2d_add_picture_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_Triangles(op, src, dst, mask_format, x, y, count, triangles);
    soft2d_end_access(&access);
}

static void
soft2d_add_traps(PicturePtr dst, INT16 x, INT16 y, int count, xTrap *traps)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(dst->pDrawable->pScreen);
    struct soft2d_access access = { 0 };

    soft2d_add_picture_access(&access, dst, SOFT2D_READ_WRITE);
    if (!soft2d_begin_access(&access))
        return;

    spriv->saved_AddTraps(dst, x, y, count, traps);
    soft2d_end_access(&access);
}

static void
soft2d_validate_gc(GCPtr pGC, unsigned long changes, DrawablePtr drawable)
{
    /* Defer mapped pattern padding until drawing can handle a failed wait. */
    if ((changes & GCTile) && !pGC->tileIsPixel &&
        soft2d_pixmap_is_mapped(pGC->tile.pixmap))
        changes &= ~GCTile;
    if ((changes & GCStipple) && soft2d_pixmap_is_mapped(pGC->stipple))
        changes &= ~GCStipple;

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
    ps->CompositeRects = spriv->saved_CompositeRects;
    ps->Glyphs = spriv->saved_Glyphs;
    ps->Trapezoids = spriv->saved_Trapezoids;
    ps->Triangles = spriv->saved_Triangles;
    ps->AddTraps = spriv->saved_AddTraps;
    screen->GetImage = spriv->saved_GetImage;
    screen->GetSpans = spriv->saved_GetSpans;
    screen->CopyWindow = spriv->saved_CopyWindow;
    screen->ChangeWindowAttributes = spriv->saved_ChangeWindowAttributes;
    screen->CreateGC = spriv->saved_CreateGC;
    screen->CloseScreen = spriv->saved_GCCloseScreen;

    return screen->CloseScreen(screen);
}

Bool
soft2d_init_gc(ScreenPtr screen)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    PictureScreenPtr ps = GetPictureScreenIfSet(screen);

    if (!spriv || !ps)
        return FALSE;

    spriv->saved_CreateGC = screen->CreateGC;
    screen->CreateGC = soft2d_create_gc;

    soft2dGCOps = fbGCOps;
    soft2dGCOps.CopyArea = soft2d_copy_area;
    soft2dGCOps.CopyPlane = soft2d_copy_plane;
    soft2dGCOps.PutImage = soft2d_put_image;
    soft2dGCOps.FillSpans = soft2d_fill_spans;
    soft2dGCOps.SetSpans = soft2d_set_spans;
    soft2dGCOps.PolyPoint = soft2d_poly_point;
    soft2dGCOps.Polylines = soft2d_poly_line;
    soft2dGCOps.PolySegment = soft2d_poly_segment;
    soft2dGCOps.PolyArc = soft2d_poly_arc;
    soft2dGCOps.PolyFillRect = soft2d_poly_fill_rect;
    soft2dGCOps.ImageGlyphBlt = soft2d_image_glyph_blt;
    soft2dGCOps.PolyGlyphBlt = soft2d_poly_glyph_blt;
    soft2dGCOps.PushPixels = soft2d_push_pixels;

    spriv->saved_GetImage = screen->GetImage;
    screen->GetImage = soft2d_get_image;
    spriv->saved_GetSpans = screen->GetSpans;
    screen->GetSpans = soft2d_get_spans;
    spriv->saved_CopyWindow = screen->CopyWindow;
    screen->CopyWindow = soft2d_copy_window;
    spriv->saved_ChangeWindowAttributes = screen->ChangeWindowAttributes;
    screen->ChangeWindowAttributes = soft2d_change_window_attributes;

    spriv->saved_Composite = ps->Composite;
    ps->Composite = soft2d_composite;
    spriv->saved_CompositeRects = ps->CompositeRects;
    ps->CompositeRects = soft2d_composite_rects;
    spriv->saved_Glyphs = ps->Glyphs;
    ps->Glyphs = soft2d_glyphs;
    spriv->saved_Trapezoids = ps->Trapezoids;
    ps->Trapezoids = soft2d_trapezoids;
    spriv->saved_Triangles = ps->Triangles;
    ps->Triangles = soft2d_triangles;
    spriv->saved_AddTraps = ps->AddTraps;
    ps->AddTraps = soft2d_add_traps;

    spriv->saved_GCCloseScreen = screen->CloseScreen;
    screen->CloseScreen = soft2d_gc_close_screen;

    return TRUE;
}
