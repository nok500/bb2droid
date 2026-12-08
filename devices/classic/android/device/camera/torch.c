// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the torch state of camera.q20 and its report thread. What it does and why: torch.h.
 *
 * One mutex guards the state. q20_torch_set() holds it while it writes the node and waits for the kernel's
 * confirmation (at most Q20_TORCH_CONFIRM_MS), so requests are handled one after the other. The report thread
 * calls the report callback with the mutex released, so a callback that calls back into this unit cannot
 * deadlock, and it reports every state it sees in order (a change that is undone before the thread runs is
 * not reported at all: the framework then never saw it).
 */
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <log/log.h>

#include "torch.h"

struct q20_torch {
    char node[128];
    q20_torch_report_fn report;
    void *ctx;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    int on;          /* the state the kernel last confirmed or read */
    int reported;    /* the state last given to the report callback */
    int read_failed; /* a read of the node failed during the last look (logged once) */
    int stop;
};

static void after_ms(struct timespec *ts, unsigned ms)
{
    clock_gettime(CLOCK_MONOTONIC, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

static int passed(const struct timespec *ts)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec > ts->tv_sec || (now.tv_sec == ts->tv_sec && now.tv_nsec >= ts->tv_nsec);
}

static void sleep_ms(unsigned ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

/* Reads the node until it shows want, at most Q20_TORCH_CONFIRM_MS. Returns the last value read (want when
 * confirmed) or a negative errno. */
static int confirm(const struct q20_torch *torch, int want)
{
    struct timespec end;
    int got;

    after_ms(&end, Q20_TORCH_CONFIRM_MS);
    for (;;) {
        got = q20_torch_node_read(torch->node);
        if (got == want || passed(&end))
            return got;
        sleep_ms(Q20_TORCH_STEP_MS);
    }
}

static void *report_thread(void *arg)
{
    struct q20_torch *torch = arg;

    pthread_mutex_lock(&torch->lock);
    while (!torch->stop) {
        if (torch->reported != torch->on) {
            int on = torch->on;

            torch->reported = on;
            pthread_mutex_unlock(&torch->lock);
            torch->report(torch->ctx, on);
            pthread_mutex_lock(&torch->lock);
            continue;
        }
        if (!torch->on) {
            /* Off: nothing can change but by q20_torch_set(), which wakes this thread. */
            pthread_cond_wait(&torch->wake, &torch->lock);
            continue;
        }
        struct timespec ts;
        after_ms(&ts, Q20_TORCH_WATCH_MS);
        if (pthread_cond_timedwait(&torch->wake, &torch->lock, &ts) != ETIMEDOUT || torch->stop || !torch->on)
            continue;
        int got = q20_torch_node_read(torch->node);
        if (got == 0) {
            torch->on = 0;
            ALOGI("torch: the kernel switched it off (time limit, a failed check, suspend or the chip's timer; "
                  "the kernel log says which)");
        } else if (got < 0 && !torch->read_failed) {
            ALOGE("torch: cannot read %s: %s", torch->node, strerror(-got));
        }
        torch->read_failed = got < 0;
    }
    pthread_mutex_unlock(&torch->lock);
    return NULL;
}

int q20_torch_open(struct q20_torch **out, const char *node, q20_torch_report_fn report, void *ctx)
{
    struct q20_torch *torch;
    pthread_condattr_t attr;
    int got, rc;

    *out = NULL;
    if (strlen(node) >= sizeof(torch->node))
        return -ENAMETOOLONG;
    got = q20_torch_node_read(node);
    if (got < 0)
        return got;
    torch = calloc(1, sizeof(*torch));
    if (torch == NULL)
        return -ENOMEM;
    strcpy(torch->node, node);
    torch->report = report;
    torch->ctx = ctx;
    if (got == 1) {
        /* Lit with nobody to report it (a restart of the camera service while it was on). The framework
         * starts with every torch off, so switch it off. */
        if (q20_torch_node_write(node, 0) == 0)
            got = confirm(torch, 0);
        ALOGW("torch: found on at start; %s", got == 0 ? "switched off" : "could not switch it off");
    }
    torch->on = got == 1;
    torch->reported = 0;
    pthread_mutex_init(&torch->lock, NULL);
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&torch->wake, &attr);
    pthread_condattr_destroy(&attr);
    rc = pthread_create(&torch->thread, NULL, report_thread, torch);
    if (rc != 0) {
        pthread_cond_destroy(&torch->wake);
        pthread_mutex_destroy(&torch->lock);
        free(torch);
        return -rc;
    }
    *out = torch;
    return 0;
}

int q20_torch_set(struct q20_torch *torch, int on)
{
    int rc, got;

    on = on != 0;
    pthread_mutex_lock(&torch->lock);
    rc = q20_torch_node_write(torch->node, on);
    if (rc < 0) {
        ALOGE("torch: cannot write %s: %s", torch->node, strerror(-rc));
        rc = -EUSERS;
        goto out;
    }
    got = confirm(torch, on);
    if (got == on) {
        if (torch->on != on)
            ALOGI("torch: %s", on ? "on" : "off");
        torch->on = on;
        rc = 0;
        goto out;
    }
    rc = -EUSERS;
    if (on) {
        /* Not confirmed: the kernel refused (its log and /proc/q20_torch give the reason) or is late.
         * Withdraw the request so that it cannot come on later unnoticed. */
        q20_torch_node_write(torch->node, 0);
        got = q20_torch_node_read(torch->node);
        ALOGW("torch: the kernel did not switch it on within %d ms (a refusal: battery, temperature or the "
              "chip; see the kernel log)", Q20_TORCH_CONFIRM_MS);
    } else {
        ALOGW("torch: the kernel did not confirm the switch-off within %d ms", Q20_TORCH_CONFIRM_MS);
    }
    /* Keep what the kernel reads; while it reads on, the report thread keeps looking. */
    if (got == 0 || got == 1)
        torch->on = got;
out:
    pthread_cond_signal(&torch->wake);
    pthread_mutex_unlock(&torch->lock);
    return rc;
}

int q20_torch_is_on(struct q20_torch *torch)
{
    int on;

    pthread_mutex_lock(&torch->lock);
    on = torch->on;
    pthread_mutex_unlock(&torch->lock);
    return on;
}

void q20_torch_close(struct q20_torch *torch)
{
    pthread_mutex_lock(&torch->lock);
    torch->stop = 1;
    pthread_cond_signal(&torch->wake);
    pthread_mutex_unlock(&torch->lock);
    pthread_join(torch->thread, NULL);
    pthread_cond_destroy(&torch->wake);
    pthread_mutex_destroy(&torch->lock);
    free(torch);
}
