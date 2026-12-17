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
#ifndef VBLANK_QUEUE_H
#define VBLANK_QUEUE_H

#include "driver.h"

enum vblank_queue_result {
    VBLANK_QUEUED,
    VBLANK_ALLOC_FAILED,
    VBLANK_QUEUE_FAILED,
};

struct vblank_queue_ops {
    uint32_t (*alloc)(void *data, xf86CrtcPtr crtc, void *event,
                      ms_drm_handler_proc handler,
                      ms_drm_abort_proc abort);
    Bool (*queue)(void *data, xf86CrtcPtr crtc, ms_queue_flag flags,
                  uint64_t msc, uint64_t *queued, uint32_t seq);
    void *data;
};

static inline enum vblank_queue_result
vblank_queue_event(const struct vblank_queue_ops *ops, xf86CrtcPtr crtc,
                   void *event, ms_drm_handler_proc handler,
                   ms_drm_abort_proc abort, ms_queue_flag flags,
                   uint64_t msc, uint64_t *queued)
{
    uint32_t seq = ops->alloc(ops->data, crtc, event, handler, abort);

    if (!seq)
        return VBLANK_ALLOC_FAILED;
    if (!ops->queue(ops->data, crtc, flags, msc, queued, seq))
        return VBLANK_QUEUE_FAILED;
    return VBLANK_QUEUED;
}

#endif
