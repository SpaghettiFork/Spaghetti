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

#include <linux/dma-buf.h>
#include <stdarg.h>

enum {
    SOURCE_FD = 10,
    ALIAS_FD,
    DESTINATION_FD,
    FIRST_OVERFLOW_FD = 20,
    FENCE_WAIT_MS = 1000,
};

struct poll_call {
    struct pollfd fds[2];
    nfds_t count;
    int timeout;
    int result;
    int error;
    CARD32 elapsed;
};

struct sync_call {
    int fd;
    uint64_t flags;
    int error;
};

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s failed at line %d\n", #condition, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

DevPrivateKeyRec soft2d_pixmap_private_key = { .initialized = TRUE };

static const struct poll_call *poll_calls;
static unsigned polls_left;
static const struct sync_call *sync_calls;
static unsigned syncs_left;
static CARD32 now;

int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout);
int __wrap_ioctl(int fd, unsigned long request, ...);

int
__wrap_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    REQUIRE(polls_left > 0);
    REQUIRE(count == poll_calls->count);
    REQUIRE(timeout == poll_calls->timeout);
    for (nfds_t i = 0; i < count; i++) {
        REQUIRE(fds[i].fd == poll_calls->fds[i].fd);
        REQUIRE(fds[i].events == poll_calls->fds[i].events);
        fds[i].revents = poll_calls->fds[i].revents;
    }
    now += poll_calls->elapsed;
    errno = poll_calls->error;
    polls_left--;
    return (poll_calls++)->result;
}

int
__wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    struct dma_buf_sync *sync;

    REQUIRE(syncs_left > 0);
    REQUIRE(request == DMA_BUF_IOCTL_SYNC);
    REQUIRE(fd == sync_calls->fd);
    va_start(args, request);
    sync = va_arg(args, struct dma_buf_sync *);
    va_end(args);
    REQUIRE(sync->flags == sync_calls->flags);
    errno = (sync_calls++)->error;
    syncs_left--;
    return errno ? -1 : 0;
}

CARD32
GetTimeInMillis(void)
{
    return now++;
}

static unsigned errorf_calls;

void
ErrorF(const char *format, ...)
{
    (void) format;
    errorf_calls++;
}

static struct soft2d_pixmap_priv source_priv = {
    .bo_map_size = 4096,
    .dma_buf_dev = 1,
    .dma_buf_ino = 1,
    .dma_buf_fd = SOURCE_FD,
};
static struct soft2d_pixmap_priv alias_priv = {
    .bo_map_size = 4096,
    .dma_buf_dev = 1,
    .dma_buf_ino = 1,
    .dma_buf_fd = ALIAS_FD,
};
static struct soft2d_pixmap_priv destination_priv = {
    .bo_map_size = 4096,
    .dma_buf_dev = 1,
    .dma_buf_ino = 2,
    .dma_buf_fd = DESTINATION_FD,
};
static PixmapRec source = {
    .drawable.type = DRAWABLE_PIXMAP,
    .devPrivates = (PrivatePtr) &source_priv,
};
static PixmapRec alias = {
    .drawable.type = DRAWABLE_PIXMAP,
    .devPrivates = (PrivatePtr) &alias_priv,
};
static PixmapRec destination = {
    .drawable.type = DRAWABLE_PIXMAP,
    .devPrivates = (PrivatePtr) &destination_priv,
};

static PixmapPtr
test_get_window_pixmap(WindowPtr window)
{
    (void) window;
    return &destination;
}

static ScreenRec test_screen = {
    .GetWindowPixmap = test_get_window_pixmap,
};

static WindowRec test_window = {
    .drawable = {
        .type = DRAWABLE_WINDOW,
        .pScreen = &test_screen,
    },
};

static struct soft2d_pixmap_priv overflow_privs[SOFT2D_MAX_ACCESS_BUFFERS + 1];
static PixmapRec overflow_pixmaps[SOFT2D_MAX_ACCESS_BUFFERS + 1];

static void
use_script(const struct poll_call *polls, size_t num_polls,
           const struct sync_call *syncs, size_t num_syncs)
{
    poll_calls = polls;
    polls_left = num_polls;
    sync_calls = syncs;
    syncs_left = num_syncs;
    errorf_calls = 0;
}

static void
require_script_consumed(void)
{
    REQUIRE(!polls_left && !syncs_left);
}

static void
test_aliases_and_nested_access(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { SOURCE_FD, POLLOUT, POLLOUT } },
            .count = 1,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 1,
        },
    };
    const struct sync_call syncs[] = {
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, EAGAIN },
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, 0 },
    };
    struct soft2d_access outer = { 0 }, nested = { 0 }, empty = { 0 };

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&outer, &source.drawable, SOFT2D_READ);
    soft2d_add_access(&outer, &alias.drawable, SOFT2D_READ_WRITE);
    REQUIRE(soft2d_begin_access(&outer));
    REQUIRE(soft2d_begin_access(&empty));
    REQUIRE(!empty.previous);
    soft2d_add_access(&nested, &alias.drawable, SOFT2D_READ);
    REQUIRE(soft2d_begin_access(&nested));
    REQUIRE(soft2d_end_access(&nested));
    REQUIRE(soft2d_end_access(&empty));
    REQUIRE(soft2d_end_access(&outer));
    require_script_consumed();
}

static void
test_partial_readiness_and_timeout(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { SOURCE_FD, POLLIN, 0 }, { DESTINATION_FD, POLLOUT, 0 } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = -1,
            .error = EINTR,
        },
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { DESTINATION_FD, POLLOUT, 0 } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 2,
            .result = 1,
            .elapsed = FENCE_WAIT_MS,
        },
        {
            .fds = { { -1, POLLIN, 0 }, { DESTINATION_FD, POLLOUT, 0 } },
            .count = 2,
            .timeout = 0,
            .result = 0,
        },
        {
            .fds = { { SOURCE_FD, POLLIN, 0 }, { DESTINATION_FD, POLLOUT, POLLOUT } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 1,
            .elapsed = FENCE_WAIT_MS,
        },
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { -1, POLLOUT, 0 } },
            .count = 2,
            .timeout = 0,
            .result = 1,
        },
    };
    const struct sync_call syncs[] = {
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, 0 },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, 0 },
    };
    struct soft2d_access access = { 0 };

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&access, &source.drawable, SOFT2D_READ);
    soft2d_add_access(&access, &destination.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&access));
    REQUIRE(syncs_left == ARRAY_SIZE(syncs));
#ifdef DEBUG
    REQUIRE(errorf_calls == 1);
#else
    REQUIRE(errorf_calls == 0);
#endif

    REQUIRE(soft2d_begin_access(&access));
    REQUIRE(soft2d_end_access(&access));
    require_script_consumed();
}

static void
test_hard_errors(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { DESTINATION_FD, POLLOUT, POLLERR } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 2,
        },
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { DESTINATION_FD, POLLOUT, POLLOUT } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 2,
        },
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { DESTINATION_FD, POLLOUT, POLLOUT } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 2,
        },
    };
    const struct sync_call syncs[] = {
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, EIO },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, 0 },
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, EIO },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, 0 },
    };
    struct soft2d_access access = { 0 };

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&access, &source.drawable, SOFT2D_READ);
    soft2d_add_access(&access, &destination.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&access));
    REQUIRE(!soft2d_begin_access(&access));
    REQUIRE(soft2d_begin_access(&access));
    REQUIRE(!soft2d_end_access(&access));
    require_script_consumed();
}

static void
test_nested_mode_upgrade_denied(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN } },
            .count = 1,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 1,
        },
    };
    const struct sync_call syncs[] = {
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, 0 },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, 0 },
    };
    struct soft2d_access outer = { 0 }, nested = { 0 };

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&outer, &source.drawable, SOFT2D_READ);
    REQUIRE(soft2d_begin_access(&outer));

    soft2d_add_access(&nested, &source.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&nested));
    REQUIRE(syncs_left == 1);

    REQUIRE(soft2d_end_access(&outer));
    require_script_consumed();
}

static void
test_window_drawable_access(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { DESTINATION_FD, POLLOUT, POLLOUT } },
            .count = 1,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 1,
        },
    };
    const struct sync_call syncs[] = {
        { DESTINATION_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, 0 },
    };
    struct soft2d_access access = { 0 };

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&access, &test_window.drawable, SOFT2D_READ_WRITE);
    REQUIRE(soft2d_begin_access(&access));
    REQUIRE(soft2d_end_access(&access));
    require_script_consumed();
}

static void
test_oversized_access_denied(void)
{
    const struct poll_call polls[] = {
        { .fds = { { -1, 0, 0 }, { -1, 0, 0 } } },
    };
    const struct sync_call syncs[] = { { 0 } };
    struct soft2d_access access = { 0 };

    for (unsigned i = 0; i < ARRAY_SIZE(overflow_privs); i++) {
        overflow_privs[i] = (struct soft2d_pixmap_priv) {
            .bo_map_size = 4096,
            .dma_buf_dev = 100,
            .dma_buf_ino = 200 + i,
            .dma_buf_fd = FIRST_OVERFLOW_FD + i,
        };
        overflow_pixmaps[i].drawable.type = DRAWABLE_PIXMAP;
        overflow_pixmaps[i].devPrivates = (PrivatePtr) &overflow_privs[i];
    }

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    for (unsigned i = 0; i < ARRAY_SIZE(overflow_pixmaps); i++)
        soft2d_add_access(&access, &overflow_pixmaps[i].drawable, SOFT2D_READ);

    REQUIRE(!soft2d_begin_access(&access));
    REQUIRE(polls_left == ARRAY_SIZE(polls));
    REQUIRE(syncs_left == ARRAY_SIZE(syncs));
}

static void
test_read_only_mapping(void)
{
    const struct poll_call polls[] = {
        {
            .fds = { { SOURCE_FD, POLLIN, POLLIN }, { DESTINATION_FD, POLLOUT, POLLOUT } },
            .count = 2,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 2,
        },
        {
            .fds = { { ALIAS_FD, POLLOUT, POLLOUT } },
            .count = 1,
            .timeout = FENCE_WAIT_MS - 1,
            .result = 1,
        },
    };
    const struct sync_call syncs[] = {
        { SOURCE_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { DESTINATION_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, 0 },
        { SOURCE_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, 0 },
        { ALIAS_FD, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW, 0 },
        { ALIAS_FD, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW, 0 },
    };
    struct soft2d_access direct = { 0 }, same_scope = { 0 }, nested = { 0 };
    struct soft2d_access copy = { 0 }, aliases = { 0 };

    source_priv.read_only = TRUE;

    soft2d_add_access(&direct, &source.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&direct));

    soft2d_add_access(&same_scope, &alias.drawable, SOFT2D_READ_WRITE);
    soft2d_add_access(&same_scope, &source.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&same_scope));

    use_script(polls, ARRAY_SIZE(polls), syncs, ARRAY_SIZE(syncs));

    soft2d_add_access(&copy, &source.drawable, SOFT2D_READ);
    soft2d_add_access(&copy, &destination.drawable, SOFT2D_READ_WRITE);
    REQUIRE(soft2d_begin_access(&copy));
    REQUIRE(soft2d_end_access(&copy));

    /* A read through one mapping can share a scope with a write through
     * another, using the writable FD for synchronization. */
    soft2d_add_access(&aliases, &source.drawable, SOFT2D_READ);
    soft2d_add_access(&aliases, &alias.drawable, SOFT2D_READ_WRITE);
    REQUIRE(soft2d_begin_access(&aliases));

    soft2d_add_access(&nested, &source.drawable, SOFT2D_READ_WRITE);
    REQUIRE(!soft2d_begin_access(&nested));
    REQUIRE(soft2d_end_access(&aliases));
    require_script_consumed();
    source_priv.read_only = FALSE;
}

int
main(void)
{
    test_aliases_and_nested_access();
    test_partial_readiness_and_timeout();
    test_hard_errors();
    test_nested_mode_upgrade_denied();
    test_window_drawable_access();
    test_oversized_access_denied();
    test_read_only_mapping();
    return EXIT_SUCCESS;
}
