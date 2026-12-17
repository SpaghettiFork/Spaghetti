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
#include "soft2d_priv.h"

#ifdef __linux__
#include <linux/dma-buf.h>
#endif

#define SOFT2D_WAIT_MS 1000

/* Drawing hooks can call other drawing hooks on the server thread. */
static struct soft2d_access *active_access;

static Bool
soft2d_same_buffer(const struct soft2d_pixmap_priv *a,
                   const struct soft2d_pixmap_priv *b)
{
    return a == b || (a->dma_buf_dev == b->dma_buf_dev &&
                      a->dma_buf_ino == b->dma_buf_ino);
}

void
soft2d_add_access(struct soft2d_access *access, DrawablePtr drawable,
                  enum soft2d_access_mode mode)
{
    struct soft2d_pixmap_priv *priv;
    PixmapPtr pixmap;

    if (!drawable)
        return;

    if (drawable->type == DRAWABLE_PIXMAP)
        pixmap = (PixmapPtr) drawable;
    else if (drawable->type == DRAWABLE_WINDOW)
        pixmap = drawable->pScreen->GetWindowPixmap((WindowPtr) drawable);
    else
        return;

    if (!pixmap)
        return;
    priv = soft2dGetPixmapPriv(pixmap);
    if (!priv || !priv->bo_map_size)
        return;

    /* The mapping must permit writes even if a different alias would. */
    if (priv->read_only && (mode & SOFT2D_WRITE)) {
        access->denied = TRUE;
        return;
    }

    for (unsigned i = 0; i < access->count; i++) {
        struct soft2d_access_buffer *buffer = &access->buffers[i];

        if (!soft2d_same_buffer(buffer->priv, priv))
            continue;

        if (buffer->priv->read_only && (mode & SOFT2D_WRITE))
            buffer->priv = priv;
        buffer->mode |= mode;
        return;
    }

    if (access->count == ARRAY_SIZE(access->buffers)) {
        access->denied = TRUE;
    } else {
        access->buffers[access->count++] = (struct soft2d_access_buffer) {
            .priv = priv,
            .mode = mode,
        };
    }
}

static int
soft2d_sync_buffer(const struct soft2d_access_buffer *buffer, Bool end)
{
#ifdef __linux__
    struct dma_buf_sync sync = { .flags = end ? DMA_BUF_SYNC_END : DMA_BUF_SYNC_START };
    int ret;

    if (buffer->mode & SOFT2D_READ)
        sync.flags |= DMA_BUF_SYNC_READ;
    if (buffer->mode & SOFT2D_WRITE)
        sync.flags |= DMA_BUF_SYNC_WRITE;

    do {
        ret = ioctl(buffer->priv->dma_buf_fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (ret < 0 && (errno == EINTR || errno == EAGAIN));

    return ret;
#else
    return 0;
#endif
}

static Bool
soft2d_wait_buffers(struct pollfd *fds, unsigned count)
{
    CARD32 start;
    unsigned pending = count;

    if (!count)
        return TRUE;

    start = GetTimeInMillis();
    while (pending) {
        CARD32 elapsed = GetTimeInMillis() - start;
        int timeout = elapsed < SOFT2D_WAIT_MS ? SOFT2D_WAIT_MS - elapsed : 0;
        int ret = xserver_poll(fds, count, timeout);
        unsigned ready = 0;

        if (ret < 0 && errno == EINTR && timeout > 0)
            continue;
        if (ret <= 0) {
#ifdef DEBUG
            ErrorF("soft2d: DMA-BUF fence wait failed "
                   "(ret=%d errno=%d, %u pending)\n", ret, errno, pending);
#endif
            return FALSE;
        }

        for (unsigned i = 0; i < count; i++) {
            if (fds[i].fd < 0)
                continue;
            if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL))
                return FALSE;
            if (!(fds[i].revents & fds[i].events))
                continue;

            fds[i].fd = -1;
            ready++;
        }

        if (!ready)
            return FALSE;
        pending -= ready;
    }

    return TRUE;
}

static enum soft2d_access_mode
soft2d_active_mode(const struct soft2d_access_buffer *buffer)
{
    for (const struct soft2d_access *access = active_access; access;
         access = access->previous) {
        for (unsigned i = 0; i < access->count; i++) {
            const struct soft2d_access_buffer *entry = &access->buffers[i];

            if (entry->started && soft2d_same_buffer(entry->priv, buffer->priv))
                return entry->mode;
        }
    }

    return 0;
}

Bool
soft2d_begin_access(struct soft2d_access *access)
{
    if (access->denied)
        return FALSE;

    if (access->count)
    {
        struct pollfd fds[SOFT2D_MAX_ACCESS_BUFFERS];
        struct soft2d_access_buffer *buffers[SOFT2D_MAX_ACCESS_BUFFERS];
        unsigned count = 0;

        for (unsigned i = 0; i < access->count; i++) {
            struct soft2d_access_buffer *buffer = &access->buffers[i];
            enum soft2d_access_mode active_mode = soft2d_active_mode(buffer);

            if (active_mode) {
                if ((active_mode & buffer->mode) != buffer->mode)
                    return FALSE;
                continue;
            }

            fds[count] = (struct pollfd) {
                .fd = buffer->priv->dma_buf_fd,
                .events = (buffer->mode & SOFT2D_WRITE) ? POLLOUT : POLLIN,
            };
            buffers[count++] = buffer;
        }

        if (!soft2d_wait_buffers(fds, count))
            return FALSE;

        access->previous = active_access;
        active_access = access;
        for (unsigned i = 0; i < count; i++) {
            struct soft2d_access_buffer *buffer = buffers[i];

            if (soft2d_sync_buffer(buffer, FALSE) != 0) {
                soft2d_end_access(access);
                return FALSE;
            }
            buffer->started = TRUE;
        }
    }
    return TRUE;
}

Bool
soft2d_end_access(struct soft2d_access *access)
{
    Bool success = TRUE;

    if (!access->count)
        return TRUE;

    assert(active_access == access);
    for (unsigned i = access->count; i > 0; i--) {
        struct soft2d_access_buffer *buffer = &access->buffers[i - 1];

        if (!buffer->started)
            continue;
        if (soft2d_sync_buffer(buffer, TRUE) < 0)
            success = FALSE;
        buffer->started = FALSE;
    }
    active_access = access->previous;
    return success;
}
