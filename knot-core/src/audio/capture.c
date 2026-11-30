#include "knot/capture.h"

#include "audio/vad.h"

#include "knot/audio_mem.h"
#include "knot/latency.h"
#include "knot/log.h"
#include "knot/tool.h"
#include "knot/mic.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/time.h"

#include <string.h>

#define CAPTURE_RING 8u
#define CAPTURE_STACK 4096u
#define CAPTURE_TIME_MAX_MS 60000u

typedef struct {
    int16_t pcm[KNOT_AUDIO_FRAME];
    knot_capture_vad_t vad;
    int16_t level_db;
    int16_t floor_db;
    uint32_t sequence;
} capture_item_t;

static struct {
    volatile bool want;
    bool active;
    uint16_t errors;
    size_t got;

    capture_item_t *items;
    int16_t *frame;
    uint8_t head;
    uint8_t len;
    uint32_t sequence;
    uint32_t dropped;

    knot_vad_t vad;
    volatile bool cfg_want;
    int16_t want_thr0;
    int16_t want_thr1;
    uint32_t want_t0;
    uint32_t want_t1;
    volatile bool cal_want;
    uint16_t cal_left;
    bool auto_cal_done;        /* the boot's one free calibration was asked for */

    /* A microphone that keeps answering zero is not a quiet room: a dead codec
     * or a stopped clock reads the same way. The ring cannot show it, because
     * there is no frame to count. It is only a warning - the host's feed is
     * allowed to run dry - but it is the line that tells an operator which half
     * of the path is silent. */
    uint32_t no_data_since;
    bool starved;

    knot_capture_frame_fn listen;  /* the fast consumer, under the audio lock */
    bool asked;
    bool task_on;
    bool more;
} g;

static bool buffers(void)
{
    if (g.items && g.frame)
        return true;

    g.items = knot_audio_mem_alloc(CAPTURE_RING * sizeof *g.items);
    g.frame = knot_audio_mem_alloc(KNOT_AUDIO_FRAME * sizeof *g.frame);

    if (!g.items || !g.frame) {
        knot_audio_mem_release(g.items, CAPTURE_RING * sizeof *g.items);
        knot_audio_mem_release(g.frame, KNOT_AUDIO_FRAME * sizeof *g.frame);
        g.items = NULL;
        g.frame = NULL;
        knot_log(KNOT_LOG_WARN, "capture: no room for its buffers");
        return false;
    }

    return true;
}

int knot_capture_prepare(void)
{
    if (!buffers() || !knot_mic_probe(KNOT_AUDIO_RATE))
        return -1;

    knot_caps_note(KNOT_CAP_MIC);
    knot_lock_init();
    knot_audio_lock_init();
    knot_vad_init(&g.vad, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);
    g.vad.agc_on = knot_settings_voice_agc();
    g.want_thr0 = KNOT_VAD_THR0_DB;
    g.want_thr1 = KNOT_VAD_THR1_DB;
    g.want_t0 = KNOT_VAD_T0_MS;
    g.want_t1 = KNOT_VAD_T1_MS;
    g.auto_cal_done = false;
    return 0;
}

bool knot_capture_start(void)
{
    if (g.active) {
        knot_audio_lock();
        g.want = true;
        knot_audio_unlock();
        return true;
    }
    if (knot_mic_open(KNOT_AUDIO_RATE) != 0) {
        knot_log(KNOT_LOG_WARN, "capture: the microphone did not open");
        g.want = false;
        return false;
    }

    knot_audio_lock();
    g.head = 0;
    g.len = 0;
    g.got = 0;
    g.errors = 0;
    g.no_data_since = 0;
    g.starved = false;
    g.vad.speech = false;
    g.vad.over = 0;
    g.vad.under = 0;
    g.vad.quiet = 0;
    g.active = true;
    g.want = true;

    /* The boot's one free calibration. The first time the sensor opens, measure
     * the room without asking the person to be quiet. It is asked once and
     * never again: a room that was speaking cancels it and the defaults stand,
     * which is better than thresholds a fan had taught it. */
    if (!g.auto_cal_done) {
        g.auto_cal_done = true;
        g.cal_want = true;
    }
    knot_audio_unlock();

    knot_latency_ts(KNOT_LAT_MIC_ON);
    knot_log(KNOT_LOG_INFO, "capture: on");
    return true;
}

static void close_mic(void)
{
    knot_mic_close();
    knot_audio_lock();
    g.active = false;
    g.got = 0;
    knot_audio_unlock();
    knot_log(KNOT_LOG_INFO, "capture: off");
}

void knot_capture_stop(void)
{
    g.want = false;
}

bool knot_capture_active(void)
{
    knot_audio_lock();
    bool active = g.active;
    knot_audio_unlock();
    return active;
}

/* One step of a quiet-room measurement. Returns 0 for nothing to report, 1
 * when speech cancelled it, 2 when thresholds were set (through `thr0`/`thr1`).
 * The caller logs after releasing the audio lock: logging takes the core lock,
 * which the card may hold, and the microphone does not wait behind a FAT
 * write. */
static int calibrate_frame(bool speech, int *thr0, int *thr1)
{
    if (g.cal_left == 0)
        return 0;

    /* A frame over the attack threshold is already speech before the hysteresis
     * has called it that. Letting it train the floor and still finish the
     * measurement places both thresholds on a room the speaker just made
     * louder. */
    if (speech || g.vad.level_db >= g.vad.thr1_db) {
        g.cal_left = 0;
        return 1;
    }

    if (--g.cal_left > 0)
        return 0;

    /* `knot_vad_place` holds the floor to its trusted band and puts both
     * thresholds above it (see vad.c): the release just above the room, the
     * attack further out, so a quiet room reads quiet and the gate never
     * latches into speech. */
    knot_vad_place(g.vad.floor_db, thr0, thr1);

    knot_vad_tune(&g.vad, *thr0, *thr1, g.want_t0, g.want_t1);
    return 2;
}

static void push_frame(void)
{
    /* The judgement and the view it feeds are one snapshot: a status reader
     * under the lock never sees a level from one frame and a speech flag from
     * the frame before it. The filter itself is a few hundred samples. */
    bool measuring = false;
    int thr0 = 0, thr1 = 0;

    knot_audio_lock();
    bool speech = knot_vad_frame(&g.vad, g.frame, KNOT_AUDIO_FRAME);

    if (g.cal_want) {
        g.cal_want = false;
        g.cal_left = (uint16_t)(KNOT_VAD_CAL_MS / KNOT_AUDIO_FRAME_MS);
        measuring = true;
    }
    int calibrated = calibrate_frame(speech, &thr0, &thr1);
    knot_capture_frame_fn listen = g.listen;
    knot_audio_unlock();

    if (measuring)
        knot_log(KNOT_LOG_INFO, "capture: measuring the room for %u ms",
                 (unsigned)KNOT_VAD_CAL_MS);
    if (calibrated == 1)
        knot_log(KNOT_LOG_WARN,
                 "capture: calibration dropped, the room was not quiet");
    else if (calibrated == 2)
        knot_log(KNOT_LOG_INFO, "capture: calibrated thr0 %d / thr1 %d dBFS",
                 thr0, thr1);

    /* The speech socket's copy happens here, on the fast side of the card:
     * the recorder can be behind a FAT write without the uplink noticing. */
    if (listen)
        listen(g.frame, KNOT_AUDIO_FRAME);

    knot_audio_lock();

    if (g.len == CAPTURE_RING) {
        g.head = (uint8_t)((g.head + 1u) % CAPTURE_RING);
        g.len--;
        g.dropped++;
    }

    uint8_t at = (uint8_t)((g.head + g.len) % CAPTURE_RING);
    capture_item_t *item = &g.items[at];

    memcpy(item->pcm, g.frame, KNOT_AUDIO_BYTES);
    item->vad = speech ? KNOT_CAPTURE_SPEECH : KNOT_CAPTURE_QUIET;
    item->level_db = g.vad.level_db;
    item->floor_db = g.vad.floor_db;
    item->sequence = ++g.sequence;
    g.len++;

    knot_audio_unlock();
}

static bool capture_step(void)
{
    if (!g.want) {
        if (g.active)
            close_mic();
        g.more = false;
        return false;
    }
    if (!g.active) {
        g.more = false;
        return false;
    }

    knot_audio_lock();
    if (g.cfg_want) {
        g.cfg_want = false;
        knot_vad_tune(&g.vad, g.want_thr0, g.want_thr1, g.want_t0, g.want_t1);
    }
    knot_audio_unlock();

    long n = knot_mic_read(g.frame + g.got, KNOT_AUDIO_FRAME - g.got);

    if (n < 0) {
        if (++g.errors >= 3u) {
            knot_log(KNOT_LOG_ERROR, "capture: the microphone stopped answering");
            g.want = false;
            close_mic();
        }
        g.more = false;
        return false;
    }

    g.errors = 0;
    if (n == 0) {
        uint32_t now = knot_time_mono_ms();

        if (g.no_data_since == 0)
            g.no_data_since = now ? now : 1u;
        else if (!g.starved && now - g.no_data_since > 5000u) {
            g.starved = true;
            knot_log(KNOT_LOG_WARN,
                     "capture: the microphone has produced no frame for 5 s");
        }
        g.more = false;
        return false;
    }

    g.no_data_since = 0;
    g.starved = false;

    g.got += (size_t)n;
    if (g.got < KNOT_AUDIO_FRAME) {
        /* One tick of sleep is longer than a DMA buffer. */
        g.more = true;
        return false;
    }

    g.more = false;
    g.got = 0;
    push_frame();
    return true;
}

static void capture_task(void *arg)
{
    (void)arg;

    /* The host's start returns without running this, and its pump keeps the mic. */
    g.task_on = true;
    for (;;) {
        if (!capture_step() && !g.more)
            knot_delay_ms(1);
    }
}

int knot_capture_start_task(void)
{
    if (g.asked)
        return 0;
    g.asked = true;
    if (knot_task_start("capture", capture_task, NULL, CAPTURE_STACK,
                        KNOT_TASK_ABOVE_CORE) != 0) {
        g.asked = false;
        return -1;
    }
    return 0;
}

bool knot_capture_task_on(void)
{
    return g.task_on;
}

bool knot_capture_pump(void)
{
    return capture_step();
}

bool knot_capture_read(knot_capture_frame_t *out)
{
    if (!out)
        return false;

    knot_audio_lock();

    if (g.len == 0) {
        knot_audio_unlock();
        return false;
    }

    capture_item_t *item = &g.items[g.head];

    out->pcm = item->pcm;
    out->samples = KNOT_AUDIO_FRAME;
    out->vad = item->vad;
    out->level_db = item->level_db;
    out->floor_db = item->floor_db;
    out->sequence = item->sequence;

    g.head = (uint8_t)((g.head + 1u) % CAPTURE_RING);
    g.len--;
    knot_audio_unlock();
    return true;
}

void knot_capture_listen(knot_capture_frame_fn fn)
{
    knot_audio_lock();
    g.listen = fn;
    knot_audio_unlock();
}

size_t knot_capture_pending(void)
{
    knot_audio_lock();
    size_t pending = g.len;
    knot_audio_unlock();
    return pending;
}

void knot_capture_status(knot_capture_status_t *out)
{
    if (!out)
        return;

    knot_audio_lock();
    out->active = g.active;
    out->vad = g.vad.speech ? KNOT_CAPTURE_SPEECH : KNOT_CAPTURE_QUIET;
    out->level_db = g.vad.level_db;
    out->floor_db = g.vad.floor_db;
    out->thr0_db = g.vad.thr0_db;
    out->thr1_db = g.vad.thr1_db;
    /* What the judgement is actually counting in, not what was last asked for:
     * a configuration is applied on the next captured frame, and a view that
     * reported the request would describe a rule not yet in force. */
    out->t0_ms = (uint32_t)g.vad.t0 * KNOT_AUDIO_FRAME_MS;
    out->t1_ms = (uint32_t)g.vad.t1 * KNOT_AUDIO_FRAME_MS;
    out->quiet_ms = (uint32_t)g.vad.quiet * KNOT_AUDIO_FRAME_MS;
    out->pending = g.len;
    out->sequence = g.sequence;
    out->dropped = g.dropped;
    knot_audio_unlock();
}

bool knot_capture_config(int thr0_db, int thr1_db, uint32_t t0_ms, uint32_t t1_ms)
{
    if (thr0_db < -96 || thr1_db > 0 || thr0_db >= thr1_db)
        return false;
    if (t0_ms < KNOT_AUDIO_FRAME_MS || t1_ms < KNOT_AUDIO_FRAME_MS)
        return false;
    if (t0_ms < t1_ms || t0_ms > CAPTURE_TIME_MAX_MS)
        return false;

    knot_audio_lock();
    g.want_thr0 = (int16_t)thr0_db;
    g.want_thr1 = (int16_t)thr1_db;
    g.want_t0 = t0_ms;
    g.want_t1 = t1_ms;
    g.cfg_want = true;
    knot_audio_unlock();
    return true;
}

void knot_capture_calibrate(void)
{
    knot_audio_lock();
    g.cal_want = true;
    knot_audio_unlock();
}

void knot_capture_reset_vad(void)
{
    knot_audio_lock();
    g.vad.speech = false;
    g.vad.over = 0;
    g.vad.under = 0;
    g.vad.quiet = 0;
    knot_audio_unlock();
}

/* The AGC switch: the judgement reads `agc_on` on every frame, so this takes
 * effect on the next one rather than on the next boot. Turning it off also
 * drops the gain to unity, so a later on starts from a clean ramp instead of a
 * stale step. */
void knot_capture_agc(bool on)
{
    knot_audio_lock();
    g.vad.agc_on = on;
    if (!on)
        g.vad.agc_gain_db = 0;
    knot_audio_unlock();
}
