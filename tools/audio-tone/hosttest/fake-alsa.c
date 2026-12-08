// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// A simulated sound card for the host test. This file includes ../audio-tone.c built for the
// host (AUDIO_TONE_HOST) with its open, close, ioctl and poll calls sent here (AUDIO_TONE_FAKE),
// so play, record, info and ctl run their whole ioctl sequences without a phone. No device is
// opened: the device folder is the made-up /fake-snd (record's output file is a real file).
//
// Card 0 has PCM device 0 (playback pcmC0D0p and capture pcmC0D0c) and device 1 (capture only,
// listed but not openable) and the controls of `ctls` below. FAKE_ALSA (environment) picks a
// behaviour:
//   ok        (default) accepts the request. Playback takes frames in pieces of at most 700,
//             says EAGAIN on every third write, plays one period per poll or status call.
//             Capture needs an explicit START, says EAGAIN on every third read and otherwise
//             delivers one period of the signal of fake_sample() below
//   nofixed   HW_PARAMS refuses a fixed period size or count, so play's second attempt is used
//             (record, which fixes both and calls HW_PARAMS once, stops)
//   smallbuf  the buffer is at most 1024 frames, so record's first refine attempt fails
//   norate    only 8000 Hz exists
//   underrun  WRITEI fails with EPIPE once 2000 frames are in
//   overrun   READI fails with EPIPE once 2000 frames are out
//   stall     WRITEI never takes a frame; READI never has one
//   short     every fourth read that delivers returns half the frames asked for
//   constant  capture delivers 1234 in the first channel (the second stays 0)
//   busy      opening a PCM fails with EBUSY
// HW_REFINE narrows the request (period 64..8192 frames, 2..8 periods, buffer = period * periods)
// or fails with EINVAL. On the capture stream, as on the DSP's driver, a second HW_PARAMS after
// an open fails (logged as HW_PARAMS_AGAIN), and so does one with a period count other than 2,
// 4, 8 or 16 or a period outside 320..4096 bytes or not a multiple of 32 bytes (HW_PARAMS_BAD).
// A read that asks for more than one period, or for a full period while part of one is still
// due, fails with EINVAL and is logged as READI_BAD.
// FAKE_ALSA_PCM names a file that receives every frame written or delivered; FAKE_ALSA_LOG a
// file that receives one line per open and per PCM or control ioctl.

#define AUDIO_TONE_HOST 1
#define AUDIO_TONE_FAKE 1
#define AUDIO_TONE_SND_DIR "/fake-snd"
#include "../audio-tone.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FD_CTL 100
#define FD_PCM 101
#define FD_CAP 102

static const char *mode(void)
{
    const char *m = getenv("FAKE_ALSA");
    return m ? m : "ok";
}

static void flog(const char *fmt, long a, long b, long r)
{
    const char *path = getenv("FAKE_ALSA_LOG");
    if (!path)
        return;
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    fprintf(f, fmt, a, b);
    fprintf(f, " -> %ld\n", r);
    fclose(f);
}

// ---- controls ----

static const char *const rx_items[] = { "ZERO", "RX1", "RX2", "IIR1" };

struct fake_ctl {
    const char *name;
    u32 index;
    i32 type;
    u32 access;
    u32 count;
    i64 min, max, step;
    const char *const *items;
    u32 nitems;
    i64 val[4];
    int clamp5; // the driver keeps at most 5 and says nothing
};

#define RW (CTL_ACCESS_READ | CTL_ACCESS_WRITE)
static struct fake_ctl ctls[] = {
    { "Speaker Volume", 0, CTL_TYPE_INTEGER, RW, 2, 0, 124, 0, 0, 0, { 50, 50 }, 0 },
    { "Speaker Switch", 0, CTL_TYPE_BOOLEAN, RW, 1, 0, 1, 0, 0, 0, { 0 }, 0 },
    { "RX1 MIX1 INP1", 0, CTL_TYPE_ENUMERATED, RW, 1, 0, 0, 0, rx_items, 4, { 0 }, 0 },
    { "Dup Name", 0, CTL_TYPE_INTEGER, RW, 1, 0, 1, 0, 0, 0, { 0 }, 0 },
    { "Dup Name", 1, CTL_TYPE_INTEGER, RW, 1, 0, 1, 0, 0, 0, { 0 }, 0 },
    { "Read Only", 0, CTL_TYPE_INTEGER, CTL_ACCESS_READ, 1, 0, 10, 0, 0, 0, { 7 }, 0 },
    { "Big Gain", 0, CTL_TYPE_INTEGER64, RW, 1, -1000000000000ll, 1000000000000ll, 0, 0, 0, { -5000000000ll }, 0 },
    { "Stepped", 0, CTL_TYPE_INTEGER, RW, 1, -84, 40, 4, 0, 0, { 0 }, 0 },
    { "Clamping", 0, CTL_TYPE_INTEGER, RW, 1, 0, 10, 0, 0, 0, { 0 }, 1 },
    { "Data", 0, CTL_TYPE_BYTES, RW, 4, 0, 0, 0, 0, 0, { 0xde, 0xad, 0xbe, 0xef }, 0 },
    { "Odd 'name", 0, CTL_TYPE_BOOLEAN, RW | CTL_ACCESS_INACTIVE | CTL_ACCESS_VOLATILE, 1, 0, 1, 0, 0, 0, { 1 }, 0 },
};

static void fill_id(struct k_elem_id *id, u32 numid)
{
    const struct fake_ctl *c = &ctls[numid - 1];
    memset(id, 0, sizeof(*id));
    id->numid = numid;
    id->iface = 2; // MIXER
    id->index = c->index;
    strncpy((char *)id->name, c->name, sizeof(id->name) - 1);
}

static long ctl_ioctl(u32 req, void *arg)
{
    if (req == CTL_IOCTL_PVERSION) {
        *(int *)arg = 0x20007;
        return 0;
    }
    if (req == CTL_IOCTL_CARD_INFO) {
        struct k_ctl_card_info *ci = arg;
        memset(ci, 0, sizeof(*ci));
        strcpy((char *)ci->id, "fake");
        strcpy((char *)ci->driver, "fake");
        strcpy((char *)ci->name, "Fake card");
        strcpy((char *)ci->longname, "Fake card for the host test");
        strcpy((char *)ci->mixername, "fake mixer");
        return 0;
    }
    if (req == CTL_IOCTL_ELEM_LIST) {
        struct k_elem_list *l = arg;
        u32 n = (u32)COUNT(ctls), used = 0;
        for (u32 i = l->offset; i < n && used < l->space; i++)
            fill_id(&l->pids[used++], i + 1);
        l->used = used;
        l->count = n;
        return 0;
    }
    if (req == CTL_IOCTL_ELEM_INFO) {
        struct k_elem_info *in = arg;
        u32 numid = in->id.numid, item = in->value.enumerated.item;
        if (!numid || numid > COUNT(ctls))
            return -ENOENT;
        const struct fake_ctl *c = &ctls[numid - 1];
        memset(in, 0, sizeof(*in));
        fill_id(&in->id, numid);
        in->type = c->type;
        in->access = c->access;
        in->count = c->count;
        if (c->type == CTL_TYPE_INTEGER64) {
            in->value.integer64.min = c->min;
            in->value.integer64.max = c->max;
            in->value.integer64.step = c->step;
        } else if (c->type == CTL_TYPE_ENUMERATED) {
            in->value.enumerated.items = c->nitems;
            if (item >= c->nitems)
                item = c->nitems - 1;
            in->value.enumerated.item = item;
            strncpy(in->value.enumerated.name, c->items[item], sizeof(in->value.enumerated.name) - 1);
        } else if (c->type != CTL_TYPE_BYTES) {
            in->value.integer.min = (long)c->min;
            in->value.integer.max = (long)c->max;
            in->value.integer.step = (long)c->step;
        }
        return 0;
    }
    if (req == CTL_IOCTL_ELEM_READ || req == CTL_IOCTL_ELEM_WRITE) {
        struct k_elem_value *v = arg;
        u32 numid = v->id.numid;
        if (!numid || numid > COUNT(ctls))
            return -ENOENT;
        struct fake_ctl *c = &ctls[numid - 1];
        if (req == CTL_IOCTL_ELEM_READ) {
            if (!(c->access & CTL_ACCESS_READ))
                return -EPERM;
            for (u32 i = 0; i < c->count; i++) {
                if (c->type == CTL_TYPE_INTEGER64)
                    v->value.integer64[i] = c->val[i];
                else if (c->type == CTL_TYPE_ENUMERATED)
                    v->value.enumerated[i] = (u32)c->val[i];
                else if (c->type == CTL_TYPE_BYTES)
                    v->value.bytes[i] = (u8)c->val[i];
                else
                    v->value.integer[i] = (long)c->val[i];
            }
            return 0;
        }
        if (!(c->access & CTL_ACCESS_WRITE))
            return -EPERM;
        for (u32 i = 0; i < c->count; i++) {
            i64 x = c->type == CTL_TYPE_INTEGER64 ? v->value.integer64[i]
                    : c->type == CTL_TYPE_ENUMERATED ? (i64)v->value.enumerated[i]
                                                      : (i64)v->value.integer[i];
            c->val[i] = c->clamp5 && x > 5 ? 5 : x;
        }
        flog("WRITE numid=%ld value0=%ld", (long)numid, (long)c->val[0], 0);
        return 0;
    }
    if (req == CTL_IOCTL_PCM_NEXT_DEVICE) {
        int *d = arg;
        *d = *d < 0 ? 0 : *d == 0 ? 1 : -1;
        return 0;
    }
    if (req == CTL_IOCTL_PCM_INFO) {
        struct k_pcm_info *pi = arg;
        u32 dev = pi->device;
        i32 stream = pi->stream;
        if (dev > 1)
            return -ENXIO;
        if (dev == 1 && stream != 1)
            return -ENOENT;
        memset(pi, 0, sizeof(*pi));
        pi->device = dev;
        pi->stream = stream;
        strcpy((char *)pi->id, dev ? "MultiMedia2" : "MultiMedia1");
        strcpy((char *)pi->name, stream ? "fake capture" : "fake playback");
        pi->subdevices_count = 1;
        pi->subdevices_avail = 1;
        return 0;
    }
    return -ENOTTY;
}

// ---- PCM streams ----

struct fake_pcm {
    int capture;
    int state;
    u32 rate, channels, period, periods, buffer;
    u32 start_threshold;
    u32 appl, hw;
    u32 calls;     // writes or reads that got as far as the data; every third says EAGAIN
    u32 due;       // capture: frames still due of the current period
    u32 delivered; // capture: reads that delivered frames
    u32 hw_params; // HW_PARAMS calls since the open
};

static u32 u32_min(u32 a, u32 b) { return a < b ? a : b; }
static u32 u32_max(u32 a, u32 b) { return a > b ? a : b; }
static struct fake_pcm pcm, cap; // playback pcmC0D0p, capture pcmC0D0c

static void consume(void)
{
    if (pcm.state != PCM_STATE_RUNNING && pcm.state != PCM_STATE_DRAINING)
        return;
    pcm.hw += pcm.period;
    if (pcm.hw >= pcm.appl) {
        pcm.hw = pcm.appl;
        if (pcm.state == PCM_STATE_DRAINING)
            pcm.state = PCM_STATE_SETUP;
    }
}

static void save_frames(const void *buf, u32 channels, u32 n)
{
    const char *path = getenv("FAKE_ALSA_PCM");
    if (!path)
        return;
    FILE *f = fopen(path, "ab");
    if (f) {
        fwrite(buf, 2u * channels, n, f);
        fclose(f);
    }
}

// The capture signal, frame i, channel c. First channel: 1000 Hz around a DC offset of 300, at
// a peak of 8000 in 100 ms blocks 1, 4, 7, ... and of 400 in the others, with frames 1000 to
// 1002 clipped (32767, -32768, 32767); in mode constant, 1234 throughout. Second channel: 0.
static i32 fake_sample(u32 i, u32 c, u32 rate)
{
    if (c)
        return 0;
    if (!strcmp(mode(), "constant"))
        return 1234;
    if (i == 1000 || i == 1002)
        return 32767;
    if (i == 1001)
        return -32768;
    u32 inc = (u32)((((u64)1000 << 32) + rate / 2) / rate);
    i64 amp = (i / (rate / 10)) % 3 == 1 ? 8000 : 400;
    return (i32)((amp * sine_q16(i * inc) + 32768) >> 16) + 300;
}

static long readi(struct fake_pcm *s, struct k_xferi *x)
{
    if (s->state == PCM_STATE_XRUN)
        return -EPIPE;
    if (s->state != PCM_STATE_RUNNING)
        return -EBADFD; // the program starts the stream itself
    if ((u32)x->frames != s->due) {
        flog("READI_BAD frames=%ld due=%ld", (long)x->frames, (long)s->due, -EINVAL);
        return -EINVAL;
    }
    if (!strcmp(mode(), "stall") || ++s->calls % 3 == 0)
        return -EAGAIN;
    if (!strcmp(mode(), "overrun") && s->appl >= 2000) {
        s->state = PCM_STATE_XRUN;
        return -EPIPE;
    }
    u32 n = s->due;
    if (!strcmp(mode(), "short") && ++s->delivered % 4 == 0 && n > 1)
        n /= 2;
    i16 *out = x->buf;
    for (u32 i = 0; i < n; i++)
        for (u32 c = 0; c < s->channels; c++)
            *out++ = (i16)fake_sample(s->appl + i, c, s->rate);
    save_frames(x->buf, s->channels, n);
    s->appl += n;
    s->hw = s->appl;
    s->due -= n;
    if (!s->due)
        s->due = s->period;
    x->result = (long)n;
    return 0;
}

static int iv_fixed(struct k_hw_params *p, int param) { return hw_iv(p, param)->min == hw_iv(p, param)->max; }

static void iv_put(struct k_hw_params *p, int param, u32 lo, u32 hi)
{
    struct k_interval *iv = hw_iv(p, param);
    iv->min = lo;
    iv->max = hi;
    iv->flags = IV_INTEGER;
}


static long pcm_ioctl(struct fake_pcm *s, u32 req, void *arg)
{
    int norate = !strcmp(mode(), "norate");
    if (req == PCM_IOCTL_PVERSION) {
        *(int *)arg = 0x2000a;
        return 0;
    }
    if (req == PCM_IOCTL_INFO) {
        struct k_pcm_info *pi = arg;
        memset(pi, 0, sizeof(*pi));
        pi->stream = s->capture;
        strcpy((char *)pi->id, "MultiMedia1");
        strcpy((char *)pi->name, s->capture ? "fake capture" : "fake playback");
        pi->subdevices_count = 1;
        return 0;
    }
    if (req == PCM_IOCTL_HW_REFINE || req == PCM_IOCTL_HW_PARAMS) {
        struct k_hw_params *p = arg;
        u32 rmin = norate ? 8000 : 8000, rmax = norate ? 8000 : 48000;
        if (!(p->masks[HW_ACCESS].bits[0] & (1u << PCM_ACCESS_RW_INTERLEAVED)) ||
            !(p->masks[HW_FORMAT].bits[0] & (1u << PCM_FORMAT_S16_LE)))
            return -EINVAL;
        struct k_interval *r = hw_iv(p, HW_RATE), *c = hw_iv(p, HW_CHANNELS);
        if (r->max < rmin || r->min > rmax || c->max < 1 || c->min > 2)
            return -EINVAL;
        u32 bufmax = !strcmp(mode(), "smallbuf") ? 1024 : 65536;
        if (req == PCM_IOCTL_HW_REFINE) {
            // Period 64..8192 frames, 2..8 periods, buffer 128..bufmax frames, buffer = period *
            // periods: the request narrowed to that, or EINVAL when nothing is left.
            struct k_interval *ps = hw_iv(p, HW_PERIOD_SIZE), *pc = hw_iv(p, HW_PERIODS), *bs = hw_iv(p, HW_BUFFER_SIZE);
            u32 plo = u32_max(ps->min, 64), phi = u32_min(ps->max, 8192);
            u32 clo = u32_max(pc->min, 2), chi = u32_min(pc->max, 8);
            u32 blo = u32_max(bs->min, 128), bhi = u32_min(bs->max, bufmax);
            phi = u32_min(phi, bhi / clo);
            chi = u32_min(chi, bhi / plo);
            blo = u32_max(blo, plo * clo);
            bhi = u32_min(bhi, phi * chi);
            if (plo > phi || clo > chi || blo > bhi) {
                flog("HW_REFINE period=%ld periods=%ld", (long)ps->min, (long)pc->min, -EINVAL);
                return -EINVAL;
            }
            iv_put(p, HW_RATE, r->min > rmin ? r->min : rmin, r->max < rmax ? r->max : rmax);
            iv_put(p, HW_CHANNELS, c->min > 1 ? c->min : 1, c->max < 2 ? c->max : 2);
            iv_put(p, HW_PERIOD_SIZE, plo, phi);
            iv_put(p, HW_PERIODS, clo, chi);
            iv_put(p, HW_BUFFER_SIZE, blo, bhi);
            p->masks[HW_ACCESS].bits[0] &= 1u << PCM_ACCESS_RW_INTERLEAVED;
            p->masks[HW_FORMAT].bits[0] &= 1u << PCM_FORMAT_S16_LE;
            flog("HW_REFINE rate=%ld..%ld", (long)r->min, (long)r->max, 0);
            return 0;
        }
        // The DSP's capture driver opens the DSP's read stream in every HW_PARAMS and loses it
        // when that fails: a second call on one open device is a failure of the program.
        if (s->capture && s->hw_params++) {
            flog("HW_PARAMS_AGAIN calls=%ld state=%ld", (long)s->hw_params, (long)s->state, -EINVAL);
            return -EINVAL;
        }
        if (!iv_fixed(p, HW_RATE) || !iv_fixed(p, HW_CHANNELS))
            return -EINVAL;
        int fixed = iv_fixed(p, HW_PERIOD_SIZE) || iv_fixed(p, HW_PERIODS);
        if (fixed && !strcmp(mode(), "nofixed")) {
            flog("HW_PARAMS period=%ld periods=%ld", (long)hw_iv(p, HW_PERIOD_SIZE)->min, (long)hw_iv(p, HW_PERIODS)->min, -EINVAL);
            return -EINVAL;
        }
        s->rate = r->min;
        s->channels = c->min;
        s->period = iv_fixed(p, HW_PERIOD_SIZE) ? hw_iv(p, HW_PERIOD_SIZE)->min : 480;
        s->periods = iv_fixed(p, HW_PERIODS) ? hw_iv(p, HW_PERIODS)->min : 4;
        s->buffer = s->period * s->periods;
        u32 bytes = s->period * 2u * s->channels;
        if (s->buffer > bufmax || (s->capture && ((s->periods & (s->periods - 1)) || s->periods < 2 || s->periods > 16 ||
                                                  bytes % 32 || bytes < 320 || bytes > 4096))) {
            flog("HW_PARAMS_BAD period=%ld periods=%ld", (long)s->period, (long)s->periods, -EINVAL);
            return -EINVAL; // what the DSP refuses: 2, 4, 8 or 16 periods of 320..4096 bytes, in steps of 32
        }
        iv_put(p, HW_PERIOD_SIZE, s->period, s->period);
        iv_put(p, HW_PERIODS, s->periods, s->periods);
        iv_put(p, HW_BUFFER_SIZE, s->buffer, s->buffer);
        iv_put(p, HW_SAMPLE_BITS, 16, 16);
        iv_put(p, HW_FRAME_BITS, 16 * s->channels, 16 * s->channels);
        p->masks[HW_ACCESS].bits[0] = 1u << PCM_ACCESS_RW_INTERLEAVED;
        p->masks[HW_FORMAT].bits[0] = 1u << PCM_FORMAT_S16_LE;
        p->info = 0x101; // MMAP | INTERLEAVED
        p->msbits = 16;
        p->rate_num = s->rate;
        p->rate_den = 1;
        s->state = PCM_STATE_SETUP;
        flog("HW_PARAMS period=%ld periods=%ld", (long)s->period, (long)s->periods, 0);
        return 0;
    }
    if (req == PCM_IOCTL_SW_PARAMS) {
        struct k_sw_params *sw = arg;
        if (s->state != PCM_STATE_SETUP || !sw->avail_min)
            return -EBADFD;
        s->start_threshold = (u32)sw->start_threshold;
        sw->boundary = (unsigned long)s->buffer << 16;
        flog("SW_PARAMS start=%ld stop=%ld", (long)sw->start_threshold, (long)sw->stop_threshold, 0);
        return 0;
    }
    if (req == PCM_IOCTL_PREPARE) {
        if (s->state < PCM_STATE_SETUP)
            return -EBADFD;
        s->state = PCM_STATE_PREPARED;
        s->appl = s->hw = 0;
        s->due = s->period;
        flog("PREPARE rate=%ld channels=%ld", (long)s->rate, (long)s->channels, 0);
        return 0;
    }
    if (req == PCM_IOCTL_START) {
        long r = s->state == PCM_STATE_PREPARED ? 0 : -EBADFD;
        if (!r)
            s->state = PCM_STATE_RUNNING;
        flog("START appl=%ld hw=%ld", (long)s->appl, (long)s->hw, r);
        return r;
    }
    if (req == PCM_IOCTL_WRITEI_FRAMES) {
        struct k_xferi *x = arg;
        if (s->capture)
            return -EBADFD;
        if (s->state == PCM_STATE_XRUN)
            return -EPIPE;
        if (s->state != PCM_STATE_PREPARED && s->state != PCM_STATE_RUNNING)
            return -EBADFD;
        if (!strcmp(mode(), "stall") || ++s->calls % 3 == 0)
            return -EAGAIN;
        if (!strcmp(mode(), "underrun") && s->appl >= 2000) {
            s->state = PCM_STATE_XRUN;
            return -EPIPE;
        }
        u32 room = s->buffer - (s->appl - s->hw);
        u32 n = (u32)x->frames;
        if (n > room)
            n = room;
        if (n > 700)
            n = 700;
        if (!n)
            return -EAGAIN;
        save_frames(x->buf, s->channels, n);
        s->appl += n;
        x->result = (long)n;
        if (s->state == PCM_STATE_PREPARED && s->appl - s->hw >= s->start_threshold)
            s->state = PCM_STATE_RUNNING;
        return 0;
    }
    if (req == PCM_IOCTL_READI_FRAMES) {
        struct k_xferi *x = arg;
        if (!s->capture)
            return -EBADFD;
        u32 appl = s->appl;
        long r = readi(s, x);
        flog("READI frames=%ld appl=%ld", (long)x->frames, (long)appl, r);
        return r;
    }
    if (req == PCM_IOCTL_DRAIN) {
        if (s->state == PCM_STATE_PREPARED || s->state == PCM_STATE_RUNNING)
            s->state = PCM_STATE_DRAINING;
        flog("DRAIN appl=%ld hw=%ld", (long)s->appl, (long)s->hw, -EAGAIN);
        return -EAGAIN;
    }
    if (req == PCM_IOCTL_DROP) {
        s->state = PCM_STATE_SETUP;
        flog("DROP appl=%ld hw=%ld", (long)s->appl, (long)s->hw, 0);
        return 0;
    }
    if (req == PCM_IOCTL_STATUS) {
        struct k_pcm_status *st = arg;
        if (!s->capture)
            consume();
        memset(st, 0, sizeof(*st));
        st->state = s->state;
        st->appl_ptr = s->appl;
        st->hw_ptr = s->hw;
        st->avail = s->capture ? s->hw - s->appl : s->buffer - (s->appl - s->hw);
        st->delay = (long)(s->capture ? s->hw - s->appl : s->appl - s->hw);
        return 0;
    }
    return -ENOTTY;
}

static long fake_open(const char *path, int flags)
{
    struct fake_pcm *s = 0;
    long fd = -ENOENT;
    if (!strcmp(path, "/fake-snd/controlC0"))
        fd = FD_CTL;
    else if (!strcmp(path, "/fake-snd/pcmC0D0p"))
        s = &pcm, fd = FD_PCM;
    else if (!strcmp(path, "/fake-snd/pcmC0D0c"))
        s = &cap, fd = FD_CAP;
    if (s) {
        if (!(flags & O_NONBLOCK)) {
            fd = -EINVAL; // the program must never block in open
        } else if (!strcmp(mode(), "busy")) {
            fd = -EBUSY;
        } else {
            memset(s, 0, sizeof(*s));
            s->capture = s == &cap;
        }
    }
    const char *log = getenv("FAKE_ALSA_LOG");
    FILE *f = log ? fopen(log, "a") : 0;
    if (f) {
        fprintf(f, "OPEN %s -> %ld\n", path, fd);
        fclose(f);
    }
    return fd;
}

static long fake_close(long fd) { return fd == FD_CTL || fd == FD_PCM || fd == FD_CAP ? 0 : -EBADF; }

static long fake_ioctl(long fd, u32 request, void *arg)
{
    if (fd == FD_CTL)
        return ctl_ioctl(request, arg);
    if (fd == FD_PCM)
        return pcm_ioctl(&pcm, request, arg);
    if (fd == FD_CAP)
        return pcm_ioctl(&cap, request, arg);
    return -EBADF;
}

static long fake_poll(long fd, u32 ms)
{
    (void)ms;
    if (fd != FD_PCM)
        return -EBADF;
    consume();
    if (!strcmp(mode(), "stall"))
        usleep(2000);
    return 0;
}
