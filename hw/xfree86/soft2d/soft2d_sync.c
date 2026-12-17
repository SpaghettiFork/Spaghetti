/*
 * Copyright © 2014 Keith Packard
 * Copyright @ 2022 Raspberry Pi Ltd
 *
 * Permission to use, copy, modify, distribute, and sell this software and its
 * documentation for any purpose is hereby granted without fee, provided that
 * the above copyright notice appear in all copies and that both that copyright
 * notice and this permission notice appear in supporting documentation, and
 * that the name of the copyright holders not be used in advertising or
 * publicity pertaining to distribution of the software without specific,
 * written prior permission.  The copyright holders make no representations
 * about the suitability of this software for any purpose.  It is provided "as
 * is" without express or implied warranty.
 *
 * THE COPYRIGHT HOLDERS DISCLAIM ALL WARRANTIES WITH REGARD TO THIS SOFTWARE,
 * INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO
 * EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY SPECIAL, INDIRECT OR
 * CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE,
 * DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
 * TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 *
 * Authors:
 *    Christopher Michael <cmichael@igalia.com>
 */
#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include "soft2d_priv.h"
#include "dri3.h"
#ifdef XSYNC
#include "misync.h"
#include "misyncfd.h"
#ifdef HAVE_XSHMFENCE
#include "misyncshm.h"
#endif
#include "misyncstr.h"
#endif

#if XSYNC
static DevPrivateKeyRec dri3_sync_fence_key;

struct dri3_sync_fence
{
    SyncFenceSetTriggeredFunc set_triggered;
};

static inline struct dri3_sync_fence *
soft2d_get_sync_fence(SyncFence *fence)
{
    return (struct dri3_sync_fence *)dixLookupPrivate(&fence->devPrivates, &dri3_sync_fence_key);
}

static void
soft2d_sync_fence_set_triggered(SyncFence *fence)
{
    struct dri3_sync_fence *dri3_fence = soft2d_get_sync_fence(fence);

    fence->funcs.SetTriggered = dri3_fence->set_triggered;
    fence->funcs.SetTriggered(fence);
    dri3_fence->set_triggered = fence->funcs.SetTriggered;
    fence->funcs.SetTriggered = soft2d_sync_fence_set_triggered;
}

static void
soft2d_sync_create_fence(ScreenPtr screen, SyncFence *fence, Bool triggered)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    SyncScreenFuncsPtr scrn_funcs = miSyncGetScreenFuncs(screen);
    struct dri3_sync_fence *dri3_fence = soft2d_get_sync_fence(fence);

    scrn_funcs->CreateFence = spriv->saved_sync_funcs.CreateFence;
    scrn_funcs->CreateFence(screen, fence, triggered);
    spriv->saved_sync_funcs.CreateFence = scrn_funcs->CreateFence;
    scrn_funcs->CreateFence = soft2d_sync_create_fence;

    dri3_fence->set_triggered = fence->funcs.SetTriggered;
    fence->funcs.SetTriggered = soft2d_sync_fence_set_triggered;
}

static int
soft2d_sync_create_fence_from_fd(ScreenPtr screen, SyncFence *fence, int fd,
                                  Bool triggered)
{
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    SyncFdScreenFuncsPtr fd_funcs = miSyncGetFdScreenFuncs(screen);
    int ret;

    fd_funcs->CreateFenceFromFd = spriv->saved_sync_fd_funcs.CreateFenceFromFd;
    ret = fd_funcs->CreateFenceFromFd(screen, fence, fd, triggered);
    spriv->saved_sync_fd_funcs.CreateFenceFromFd = fd_funcs->CreateFenceFromFd;
    fd_funcs->CreateFenceFromFd = soft2d_sync_create_fence_from_fd;

    /* The fd creator calls miSyncInitFence, which routes through
     * CreateFence and already installs the wrapper. */
    return ret;
}
#endif

Bool
soft2d_sync_init(ScreenPtr screen)
{
#if XSYNC
    struct soft2d_screen_priv *spriv;
    SyncScreenFuncsPtr scrn_funcs;
    SyncFdScreenFuncsPtr fd_funcs;

    if (!dixRegisterPrivateKey(&dri3_sync_fence_key,
                               PRIVATE_SYNC_FENCE,
                               sizeof(struct dri3_sync_fence)))
        return FALSE;

#ifdef HAVE_XSHMFENCE
    if (!miSyncShmScreenInit(screen))
        return FALSE;
#else
    if (!miSyncSetup(screen))
        return FALSE;
#endif

    /* Sync initialization can reallocate the screen privates. */
    spriv = soft2dGetScreenPriv(screen);
    scrn_funcs = miSyncGetScreenFuncs(screen);
    spriv->saved_sync_funcs.CreateFence = scrn_funcs->CreateFence;
    scrn_funcs->CreateFence = soft2d_sync_create_fence;

    fd_funcs = miSyncGetFdScreenFuncs(screen);
    if (fd_funcs && fd_funcs->CreateFenceFromFd) {
        spriv->saved_sync_fd_funcs = *fd_funcs;
        fd_funcs->CreateFenceFromFd = soft2d_sync_create_fence_from_fd;
    }
#endif

    return TRUE;
}

void
soft2d_sync_close(ScreenPtr screen)
{
#if XSYNC
    struct soft2d_screen_priv *spriv = soft2dGetScreenPriv(screen);
    SyncScreenFuncsPtr scrn_funcs = miSyncGetScreenFuncs(screen);
    SyncFdScreenFuncsPtr fd_funcs = miSyncGetFdScreenFuncs(screen);

    if (_X_LIKELY(scrn_funcs))
        scrn_funcs->CreateFence = spriv->saved_sync_funcs.CreateFence;
    if (fd_funcs)
        fd_funcs->CreateFenceFromFd =
            spriv->saved_sync_fd_funcs.CreateFenceFromFd;
#endif
}
