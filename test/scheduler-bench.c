/* SPDX-License-Identifier: MIT */

/*
 * Manual scheduler benchmark, driven via simple-xinit against Xvfb.
 *
 * Caveats: the probe thread shares this process with the worker
 * threads, so probe wake-up latency includes local OS scheduling
 * contention on top of server queueing.  The measurement window is
 * fixed (duration_ms), so the elapsed time meson records for the
 * benchmark entries carries no scheduler signal; the printed
 * percentiles, fill rate, and fairness values are the measurement.
 * Probe slots skipped during a stall are reported both as measured
 * samples and as a slot-based p95 that counts each missed slot at
 * one probe interval (a lower bound for those slots).
 */

#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xcb/xcb.h>

enum {
    worker_count = 4,
    batch_size = 128,
    probe_batch_size = 8,
    duration_ms = 3000,
    burst_ms = 40,
    probe_interval_ms = 20,
    sample_count = duration_ms / probe_interval_ms,
    ns_per_ms = 1000000,
    ns_per_second = 1000000000,
    pixmap_size = 256,
};

struct worker {
    xcb_connection_t *connection;
    xcb_pixmap_t pixmap;
    xcb_gcontext_t gc;
    uint64_t start;
    uint64_t completed;
    int index;
    bool bursty;
    bool failed;
};

static uint64_t
now_ns(void)
{
    struct timespec time;

    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t) time.tv_sec * ns_per_second + time.tv_nsec;
}

static void
wait_until(uint64_t deadline)
{
    uint64_t now = now_ns();

    while (now < deadline) {
        uint64_t delay = deadline - now;
        struct timespec time = {
            .tv_sec = delay / ns_per_second,
            .tv_nsec = delay % ns_per_second,
        };

        nanosleep(&time, NULL);
        now = now_ns();
    }
}

static bool
round_trip(xcb_connection_t *connection)
{
    xcb_get_input_focus_reply_t *reply = xcb_get_input_focus_reply(
        connection, xcb_get_input_focus(connection), NULL);

    if (!reply)
        return false;
    free(reply);
    return true;
}

static bool
check_request(xcb_connection_t *connection, xcb_void_cookie_t cookie)
{
    xcb_generic_error_t *error = xcb_request_check(connection, cookie);

    if (!error)
        return !xcb_connection_has_error(connection);
    fprintf(stderr, "X request failed with error %u\n", error->error_code);
    free(error);
    return false;
}

static bool
init_worker(struct worker *worker)
{
    int screen_number;
    worker->connection = xcb_connect(NULL, &screen_number);
    if (!worker->connection || xcb_connection_has_error(worker->connection))
        return false;

    xcb_screen_iterator_t screen =
        xcb_setup_roots_iterator(xcb_get_setup(worker->connection));
    for (int i = 0; i < screen_number; i++)
        xcb_screen_next(&screen);

    worker->pixmap = xcb_generate_id(worker->connection);
    worker->gc = xcb_generate_id(worker->connection);
    return check_request(worker->connection, xcb_create_pixmap_checked(
               worker->connection, screen.data->root_depth, worker->pixmap,
               screen.data->root, pixmap_size, pixmap_size)) &&
           check_request(worker->connection, xcb_create_gc_checked(
               worker->connection, worker->gc, worker->pixmap, 0, NULL));
}

static void *
run_worker(void *arg)
{
    struct worker *worker = arg;
    const xcb_rectangle_t rectangle = { 0, 0, pixmap_size, pixmap_size };
    uint64_t end = worker->start + (uint64_t) duration_ms * ns_per_ms;

    wait_until(worker->start);
    for (uint64_t now = now_ns(); now < end; now = now_ns()) {
        if (worker->bursty) {
            uint64_t burst = (uint64_t) burst_ms * ns_per_ms;
            /* Offset each worker by a share of the burst length so the
             * workers do not all burst in the same phase. */
            uint64_t offset = (uint64_t) worker->index * burst / worker_count;
            uint64_t phase = (now - worker->start + offset) % (2 * burst);

            if (phase >= burst) {
                uint64_t next = now + 2 * burst - phase;

                wait_until(next < end ? next : end);
                continue;
            }
        }
        for (int i = 0; i < batch_size; i++)
            xcb_poly_fill_rectangle(worker->connection, worker->pixmap,
                                    worker->gc, 1, &rectangle);
        if (!round_trip(worker->connection)) {
            worker->failed = true;
            break;
        }
        /* Count every batch that started inside the window, even if
         * its round trip finishes just past the end. */
        worker->completed += batch_size;
    }
    return NULL;
}

static int
compare_samples(const void *a, const void *b)
{
    uint64_t first = *(const uint64_t *) a;
    uint64_t second = *(const uint64_t *) b;

    return (first > second) - (first < second);
}

int
main(int argc, char **argv)
{
    struct worker workers[worker_count] = {0};
    pthread_t threads[worker_count];
    uint64_t samples[sample_count];
    xcb_connection_t *probe;
    bool bursty = argc == 2 && strcmp(argv[1], "bursty") == 0;
    bool loaded = bursty || (argc == 2 && strcmp(argv[1], "loaded") == 0);
    int count = loaded ? worker_count : 0;
    int started = 0;
    int measured = 0;
    int status = EXIT_FAILURE;
    uint64_t total = 0;
    double sum_squares = 0;

    if (argc != 2 || (!loaded && strcmp(argv[1], "idle") != 0)) {
        fprintf(stderr, "usage: %s idle|loaded|bursty\n", argv[0]);
        return EXIT_FAILURE;
    }
    probe = xcb_connect(NULL, NULL);
    if (!probe || xcb_connection_has_error(probe))
        goto done;
    if (!round_trip(probe))
        goto done;
    for (int i = 0; i < count; i++) {
        if (!init_worker(&workers[i]))
            goto done;
    }

    /* Give all workers a common measurement window. */
    uint64_t start = now_ns() + (uint64_t) probe_interval_ms * ns_per_ms;
    for (int i = 0; i < count; i++) {
        workers[i].start = start;
        workers[i].index = i;
        workers[i].bursty = bursty;
        if (pthread_create(&threads[i], NULL, run_worker, &workers[i]) != 0)
            goto done;
        started++;
    }

    uint64_t interval = (uint64_t) probe_interval_ms * ns_per_ms;
    uint64_t end = start + (uint64_t) duration_ms * ns_per_ms;
    /* Start probing one interval in, excluding worker startup. */
    for (uint64_t deadline = start + interval; deadline < end; deadline += interval) {
        wait_until(deadline);
        for (int i = 1; i < probe_batch_size; i++)
            xcb_no_operation(probe);
        if (!round_trip(probe))
            goto done;
        uint64_t finished = now_ns();
        samples[measured++] = finished - deadline;
        /* Skip elapsed periods so a stalled probe does not queue more work. */
        deadline += ((finished - deadline) / interval) * interval;
    }

    status = EXIT_SUCCESS;
 done:
    for (int i = 0; i < started; i++) {
        pthread_join(threads[i], NULL);
        if (workers[i].failed || workers[i].completed == 0)
            status = EXIT_FAILURE;
        total += workers[i].completed;
        sum_squares += (double) workers[i].completed * workers[i].completed;
    }
    if (status == EXIT_SUCCESS && measured) {
        /* Slots total sample_count - 1 after the warmup interval.  A
         * missed slot took at least one interval, so count it as one
         * interval for a slot-based p95 lower bound.  Percentile
         * indices are nearest-rank. */
        int slots = sample_count - 1;
        int missed = slots - measured;
        uint64_t slot_samples[sample_count];

        qsort(samples, measured, sizeof(samples[0]), compare_samples);
        memcpy(slot_samples, samples, measured * sizeof(samples[0]));
        for (int i = 0; i < missed; i++)
            slot_samples[measured + i] = (uint64_t) probe_interval_ms * ns_per_ms;
        qsort(slot_samples, slots, sizeof(slot_samples[0]), compare_samples);
        printf("%s probes=%d missed=%d p50_ms=%.3f p95_ms=%.3f slot_p95_ms=%.3f max_ms=%.3f\n",
               argv[1], measured, missed,
               samples[(measured + 1) / 2 - 1] / (double) ns_per_ms,
               samples[(95 * measured + 99) / 100 - 1] / (double) ns_per_ms,
               slot_samples[(95 * slots + 99) / 100 - 1] / (double) ns_per_ms,
               samples[measured - 1] / (double) ns_per_ms);
        if (loaded) {
            printf("fill_requests_per_second=%.0f jain_fairness=%.4f worker_requests=",
                   (double) total * 1000 / duration_ms,
                   (double) total * total / (count * sum_squares));
            for (int i = 0; i < count; i++)
                printf("%s%" PRIu64, i ? "," : "", workers[i].completed);
            putchar('\n');
        }
    }
    else {
        fprintf(stderr, "Scheduler benchmark could not complete its workload\n");
    }
    for (int i = 0; i < count; i++)
        if (workers[i].connection)
            xcb_disconnect(workers[i].connection);
    if (probe)
        xcb_disconnect(probe);
    return status;
}
