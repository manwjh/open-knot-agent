#include "knot/audio.h"

#include "audio/ring.h"

#include "knot/capture.h"
#include "knot/audio_mem.h"
#include "tools/fstool.h"

#include "knot/card.h"
#include "knot/config.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/mic.h"
#include "knot/rtos.h"
#include "knot/session.h"
#include "knot/store.h"
#include "card/store_route.h"
#include "knot/time.h"
#include "knot/tool.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The task's own stack: its deepest path is one card transaction under FatFs,
 * which is the same order as the file tool's and a third of the loop's. */
#define REC_STACK 4096u

/* A path is the mount point, a date, an hour and a suffix. `full` also has to
 * hold the `.part` sibling that the take grows in before it is named. */
#define REC_PATH_MAX 96u

/* Two takes can be named in the same second when the first was short enough to
 * be discarded; the suffix is the tie-break, and ten of them is enough. */
#define REC_NAMES_MAX 10u

/* A card that just refused a take is not asked again on the next 30 ms frame:
 * a full volume or a pulled card would otherwise put a directory walk and a
 * failure log in every frame of every sentence. The audio is lost either way;
 * this only makes the attempt cheap and the log readable. */
#define REC_OPEN_BACKOFF_MS 5000u

/* The frame clock is the only bound on either VAD time; capture owns the
 * thresholds and the continuously produced frames. */

/* Transitions waiting for the loop. Four is a cable's worth of news: a person
 * turning the switch by hand, and the recorder's own stop and start. */
#define REC_EVENTS 4u

static struct {
    bool card;                     /* this side was given the voice volume */
    bool enabled;
    volatile bool prewarm;         /* the sensor is hot but the recorder is not */
    bool want_on;                  /* an enable asked for, the first frame not yet read */

    knot_mic_view_t view;

    int16_t (*ring)[KNOT_AUDIO_FRAME]; /* KNOT_AUDIO_PREROLL frames, at prepare */
    uint8_t head;
    uint8_t filled;

    FILE *f;
    char rel[KNOT_MIC_FILE_MAX];   /* the take's card-relative name */
    char path[REC_PATH_MAX];       /* its volume path */
    char part[REC_PATH_MAX];       /* the same, while it is being written */
    uint8_t *stage;            /* KNOT_AUDIO_STAGE bytes, at prepare */
    uint32_t stage_n;
    uint32_t take_samples;     /* samples in the take in progress */
    uint32_t takes;
    bool warned;               /* one card warning per run of failures */
    uint32_t open_retry_at;    /* 0, or the next ms a failed open may retry */

    knot_audio_event_t events[REC_EVENTS];
    audio_ring_t event_ring;
} g;

/* The transition as the loop says it: one frame for the app and one log line for
 * whoever is watching the panel with no cable attached. A take names its file,
 * because the file is the thing a person wants when the recording is over. */
void knot_rec_announce(void)
{
    knot_mic_event_t ev;

    while (audio_ring_take(&g.event_ring, &ev)) {
        char value[KNOT_MIC_FILE_MAX + 16];
        const char *word;

        switch (ev.state) {
        case KNOT_MIC_RECORDING:
            word = "recording";
            break;
        case KNOT_MIC_LISTENING:
            word = "listening";
            break;
        default:
            word = "off";
            break;
        }

        if (ev.state == KNOT_MIC_RECORDING)
            snprintf(value, sizeof value, "%s %s", word, ev.file);
        else
            snprintf(value, sizeof value, "%s", word);

        knot_session_emit("mic", NULL, NULL, value);
        knot_log(KNOT_LOG_INFO, "mic: %s", value);
    }
}

/* ---- the view: one copy under the lock, per frame ---- */

/* The take's length in milliseconds, from the samples it holds: the whole point
 * of counting samples is that the file's length is derived, never accumulated
 * from a different unit. */
static uint32_t take_ms(void)
{
    return g.take_samples * 1000u / KNOT_AUDIO_RATE;
}

static void publish(void)
{
    g.view.take_ms = take_ms();
    g.view.takes = g.takes;
    knot_mic_publish(&g.view);
}

/* ---- the take on the card ---- */

/* The card-relative stem, without a suffix: `/voice/rec/20261031/231205`. The
 * hour is local when the board knows one, because the folder is read by a
 * person; a board with no clock names the take by its own uptime instead of
 * pretending it was 1970. */
static void stamp_base(char *out, size_t cap)
{
    int64_t epoch = 0;
    char iso[32];

    if (knot_time_epoch(&epoch) && epoch > 0) {
        knot_time_iso(epoch, true, knot_local_offset(), iso, sizeof iso);
        snprintf(out, cap, KNOT_VOICE_REC "/%.4s%.2s%.2s/%.2s%.2s%.2s", iso,
                 iso + 5, iso + 8, iso + 11, iso + 14, iso + 17);
        return;
    }

    snprintf(out, cap, KNOT_VOICE_REC "/noclock/%06u",
             (unsigned)((knot_time_mono_ms() / 1000u) % 1000000u));
}

/* The first name in this second that the card does not already hold. Two takes
 * cannot be told apart by their hour alone when the first was discarded and a
 * second started inside the same second. */
static bool name_take(char *rel, size_t rel_cap, char *full, size_t full_cap)
{
    char base[40];

    stamp_base(base, sizeof base);

    for (unsigned n = 0; n < REC_NAMES_MAX; n++) {
        int made = n == 0
                 ? snprintf(rel, rel_cap, "%s.wav", base)
                 : snprintf(rel, rel_cap, "%s-%u.wav", base, n + 1u);

        if (made <= 0 || (size_t)made >= rel_cap)
            return false;
        /* A card-relative path routes `voice/` to the card by rule; a board
         * whose root is the internal volume says so explicitly instead. */
        const char *root = knot_voice_root();

        if (root && root[0] &&
            (!knot_sd_root() || strcmp(root, knot_sd_root()) != 0)) {
            int joined = snprintf(full, full_cap, "%s/%s", root, rel);
            if (joined <= 0 || (size_t)joined >= full_cap)
                return false;
        } else if (!knot_path_abs(rel, full, full_cap)) {
            return false;
        }
        if (access(full, F_OK) != 0)
            return true;
    }

    return false;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* One canonical 44-byte header: mono, 16 bits, little endian. It is written
 * twice, once with the size unknown and once when the take ends, so a reader
 * that gets the file at any moment sees a length it can trust. */
static bool wav_header(FILE *f, uint32_t samples)
{
    uint8_t h[44];
    uint32_t data = samples * KNOT_AUDIO_SAMPLE_BYTES;
    uint32_t rate = KNOT_AUDIO_RATE;

    memcpy(h, "RIFF", 4);
    put32(h + 4, 36u + data);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    put32(h + 16, 16u);
    put16(h + 20, 1u);            /* PCM */
    put16(h + 22, 1u);            /* one channel */
    put32(h + 24, rate);
    put32(h + 28, rate * KNOT_AUDIO_SAMPLE_BYTES);   /* bytes a second */
    put16(h + 32, KNOT_AUDIO_SAMPLE_BYTES);          /* bytes a frame */
    put16(h + 34, 16u);           /* bits a sample */
    memcpy(h + 36, "data", 4);
    put32(h + 40, data);

    return fwrite(h, 1, sizeof h, f) == sizeof h;
}

static void warn_card(const char *why)
{
    if (g.warned)
        return;

    g.warned = true;
    knot_log(KNOT_LOG_WARN, "mic: %s: the take is not on the card", why);
}

static void ring_reset(void)
{
    g.head = 0;
    g.filled = 0;
}

static void ring_push(const int16_t *pcm)
{
    memcpy(g.ring[g.head], pcm, KNOT_AUDIO_BYTES);
    g.head = (uint8_t)((g.head + 1u) % KNOT_AUDIO_PREROLL);
    if (g.filled < KNOT_AUDIO_PREROLL)
        g.filled++;
}

static bool stage_flush(void)
{
    size_t wrote;

    if (!g.f || g.stage_n == 0)
        return true;

    knot_lock();
    wrote = fwrite(g.stage, 1, g.stage_n, g.f);
    knot_unlock();

    if (wrote != g.stage_n)
        return false;

    g.stage_n = 0;
    return true;
}

/* A transition becomes true in one place, so the loop is told about every one of
 * them exactly once: a state written anywhere else would be a change nobody
 * heard about. */
static void enter(uint8_t state)
{
    audio_ring_enter(&g.event_ring, &g.view.state, state, g.view.file);

    /* Publish the state at the moment it changes, not after the first frame's
     * card work. The loop's "go ahead, talk" light reads `knot_listening()`,
     * which is only true once this view is visible; a cold card can hold
     * `take_open` for a while, and the person holding the key must not wait on
     * the file behind it. The level fields are one frame stale here, but the
     * state - the bit the light is about - is current. */
    publish();
}

static void take_fail(void)
{
    if (g.f) {
        knot_lock();
        fclose(g.f);
        remove(g.part);
        knot_unlock();
    }

    g.f = NULL;
    g.stage_n = 0;
    g.take_samples = 0;
    g.view.file[0] = '\0';
    enter(KNOT_MIC_LISTENING);
    warn_card("the card refused the bytes");
}

/* Every captured frame goes into the take. The staging buffer is one FAT
 * sector: the card is touched once per 128 ms, and the panel never waits for
 * more than that. */
static void take_write(const int16_t *pcm, size_t samples)
{
    size_t bytes = samples * sizeof *pcm;

    if (g.stage_n + bytes > KNOT_AUDIO_STAGE && !stage_flush()) {
        take_fail();
        return;
    }

    memcpy(g.stage + g.stage_n, pcm, bytes);
    g.stage_n += (uint32_t)bytes;
    g.take_samples += (uint32_t)samples;
}

static bool take_open(void)
{
    char full[REC_PATH_MAX] = "";

    if (!g.card || !name_take(g.rel, sizeof g.rel, full, sizeof full))
        return false;

    memcpy(g.path, full, sizeof g.path);
    snprintf(g.part, sizeof g.part, "%.*s.part",
             (int)(sizeof g.part - sizeof ".part"), full);

    /* The folder is made on the way in, under the same lock a FAT transaction
     * needs: the panel and the card share the bus. */
    knot_lock();
    const char *root = knot_voice_root();

    bool ok = knot_fs_make_dirs(root ? root : "", full);
    if (ok) {
        g.f = fopen(g.part, "wb");
        ok = g.f && wav_header(g.f, 0);
        if (!ok && g.f) {
            fclose(g.f);
            g.f = NULL;
            remove(g.part);
        }
    }
    knot_unlock();

    if (!ok) {
        g.f = NULL;
        return false;
    }

    memcpy(g.view.file, g.rel, sizeof g.view.file);
    g.view.file[sizeof g.view.file - 1] = '\0';
    g.stage_n = 0;
    g.take_samples = 0;
    g.warned = false;
    g.open_retry_at = 0;
    enter(KNOT_MIC_RECORDING);
    return true;
}

/* Close the take, put its real length in the header, and give it the name a
 * reader expects. The `.part` name makes a power cut harmless: a half-written
 * take never looks like a whole one. */
static void take_close(void)
{
    bool ok = true;
    bool keep = g.take_samples > 0;

    /* File lifetime is separate from the state transition announced by the
     * caller: stopping capture and splitting at the ceiling both close a file. */
    if (!g.f)
        return;

    knot_lock();
    if (g.stage_n && fwrite(g.stage, 1, g.stage_n, g.f) != g.stage_n)
        ok = false;
    g.stage_n = 0;

    if (ok && fseek(g.f, 0, SEEK_SET) != 0)
        ok = false;
    if (ok && !wav_header(g.f, g.take_samples))
        ok = false;
    if (ok && fflush(g.f) != 0)
        ok = false;
    if (fclose(g.f) != 0)
        ok = false;
    g.f = NULL;

    if (ok && keep) {
        if (rename(g.part, g.path) != 0)
            ok = false;
    }
    if (!ok || !keep)
        remove(g.part);
    knot_unlock();

    if (!ok)
        warn_card("the card refused the close");
    else if (keep) {
        g.takes++;

        /* The name survives the take: the prompt describes the one in progress
         * and says nothing about a file that closed, so this is what a caller
         * has to go on when it asks to hear what was just heard. */
        memcpy(g.view.last, g.rel, sizeof g.view.last);
        g.view.last[sizeof g.view.last - 1] = '\0';
        g.view.last_ms = take_ms();
    }

    g.view.file[0] = '\0';
    g.view.take_ms = 0;
    g.take_samples = 0;
}

/* The take reached its ceiling. It is closed with what it holds and a new one
 * opens at once, with no pre-roll: the ring still holds the frames the old file
 * just received, and copying them again would put the pre-roll in both files. The
 * microphone is still recording throughout, so the split is not a transition
 * anybody has to hear about. */
static void take_split(void)
{
    take_close();
    ring_reset();

    if (!take_open()) {
        g.open_retry_at = knot_time_mono_ms() + REC_OPEN_BACKOFF_MS;
        warn_card("the take could not be opened");
        enter(KNOT_MIC_LISTENING);
    }
}

/* ---- consume capture frames: every frame is one continuous take ---- */

static void process_frame(const knot_capture_frame_t *frame)
{
    const int16_t *pcm = frame->pcm;

    knot_capture_status_t capture;

    knot_capture_status(&capture);
    g.view.level_db = frame->level_db;
    g.view.floor_db = frame->floor_db;
    g.view.thr0_db = capture.thr0_db;
    g.view.thr1_db = capture.thr1_db;
    g.view.t0_ms = capture.t0_ms;
    g.view.t1_ms = capture.t1_ms;

    ring_push(pcm);

    if (g.view.state == KNOT_MIC_LISTENING) {
        uint32_t now = knot_time_mono_ms();
        bool retry = g.open_retry_at == 0 ||
                     (int32_t)(now - g.open_retry_at) >= 0;

        if (!retry) {
            /* The card refused a take a moment ago. The frame is dropped,
             * but the next attempt is one per backoff instead of one per
             * frame. */
        } else if (!take_open()) {
            g.open_retry_at = now + REC_OPEN_BACKOFF_MS;
            warn_card("the take could not be opened");
        } else {
            for (uint8_t i = 0; i < g.filled && g.f; i++) {
                uint8_t at = (uint8_t)((g.head + KNOT_AUDIO_PREROLL - g.filled + i)
                                       % KNOT_AUDIO_PREROLL);
                take_write(g.ring[at], KNOT_AUDIO_FRAME);
                if (g.view.state != KNOT_MIC_RECORDING)
                    break;
            }
        }
    } else if (g.view.state == KNOT_MIC_RECORDING) {
        take_write(pcm, KNOT_AUDIO_FRAME);
    }

    /* The ceiling is a storage boundary, not an utterance boundary: a long
     * take splits there and a new one opens at once, still one continuous
     * recording. */
    if (g.view.state == KNOT_MIC_RECORDING && take_ms() >= KNOT_AUDIO_MAX_MS)
        take_split();

    publish();
}

static bool knot_rec_step(void)
{
    if (!knot_capture_active() && knot_capture_pending() == 0) {
        if (g.enabled) {
            /* Announce OFF before the card flush: the loop's "go ahead, talk"
             * light reads `knot_listening()`, and the person closing the ear
             * must not wait on the FAT write behind the state. The close is
             * the slow half; the transition it describes is already current. */
            g.enabled = false;
            g.view.file[0] = '\0';
            g.view.take_ms = 0;
            enter(KNOT_MIC_OFF);
            take_close();
            /* The state is already current; the take's name and count are not,
             * and a reader asking what was just heard reads them from here. */
            publish();
        }
        /* The sensor went down before the enabled recorder read its first
         * frame: the enable can no longer land, so the warm is free to claim
         * the sensor again. */
        g.want_on = false;
        return false;
    }

    /* Warm: the sensor is running and the ring is filling, but the recorder
     * must not consume. Reading a frame here would open a take nobody asked
     * for. A pending enable (`want_on`) is not warm: it asked the recorder to
     * listen, so the first frame is read rather than refused. */
    if (g.prewarm && !g.enabled && !g.want_on)
        return false;

    knot_capture_frame_t frame;

    if (!knot_capture_read(&frame))
        return false;

    if (!g.enabled) {
        ring_reset();
        g.enabled = true;
        g.want_on = false;
        g.view.file[0] = '\0';
        g.view.take_ms = 0;
        enter(KNOT_MIC_LISTENING);
    }

    process_frame(&frame);
    return true;
}

static void rec_task(void *arg)
{
    (void)arg;

    for (;;) {
        if (!knot_rec_step())
            knot_delay_ms(1);
    }
}

/* ---- the loop's half ---- */

const char *knot_rec_root(void)
{
    return knot_voice_root();
}

void knot_rec_set_root(const char *root)
{
    knot_voice_set_root(root);
    g.card = root != NULL;
    g.view.card = g.card;
}

/* The preroll and WAV staging block live in PSRAM. Capture owns the microphone
 * and the continuously produced frame ring. */
static bool buffers(void)
{
    const size_t ring_bytes = KNOT_AUDIO_PREROLL * KNOT_AUDIO_FRAME *
                              sizeof(int16_t);

    if (g.ring && g.stage)
        return true;

    g.ring = knot_audio_mem_alloc(ring_bytes);
    g.stage = knot_audio_mem_alloc(KNOT_AUDIO_STAGE);

    if (!g.ring || !g.stage) {
        knot_log(KNOT_LOG_WARN, "recorder: no room for its buffers");
        knot_audio_mem_release(g.ring, ring_bytes);
        knot_audio_mem_release(g.stage, KNOT_AUDIO_STAGE);
        g.ring = NULL;
        g.stage = NULL;
        return false;
    }

    return true;
}

int knot_rec_prepare(void)
{
    if (!buffers() || knot_capture_prepare() != 0)
        return -1;

    audio_ring_set(&g.event_ring, g.events, REC_EVENTS);

    g.want_on = false;
    g.open_retry_at = 0;
    g.view.state = KNOT_MIC_OFF;
    g.view.thr0_db = KNOT_VAD_THR0_DB;
    g.view.thr1_db = KNOT_VAD_THR1_DB;
    g.view.t0_ms = KNOT_VAD_T0_MS;
    g.view.t1_ms = KNOT_VAD_T1_MS;
    g.view.card = g.card;
    publish();

    return 0;
}

bool knot_rec_pump(void)
{
    bool produced = knot_capture_task_on() ? false : knot_capture_pump();
    bool consumed = knot_rec_step();

    return produced || consumed;
}

int knot_rec_start_task(void)
{
    if (knot_capture_start_task() != 0)
        return -1;
    if (knot_task_start("audio", rec_task, NULL, REC_STACK, KNOT_TASK_CORE) != 0)
        return -1;

    return 0;
}

bool knot_rec_enable(bool on)
{
    if (!on) {
        /* Warm is a sensor that is hot but not recording: a stray "turn the
         * microphone off" while it is warm is a no-op, not a cold stop, so the
         * agent or meeting page's idle warm survives intake's own release. */
        if (g.prewarm)
            return true;

        /* An enable that never reached its first frame is abandoned with the
         * microphone, so a later warm can claim the sensor again. */
        g.want_on = false;
        knot_capture_stop();
        return true;
    }

    if (!g.card) {
        knot_log(KNOT_LOG_WARN, "mic: no volume, nothing to record onto");
        return false;
    }

    /* A person asking for the microphone is a reason to try the card again
     * now, not to wait out a backoff from a failure they did not see. It also
     * ends the warm: the recorder is about to consume what the sensor has. */
    g.prewarm = false;
    g.open_retry_at = 0;

    if (!knot_capture_start())
        return false;

    /* The recorder does not enter listening until its next step reads a frame.
     * The page poll warms the sensor again on that same step, and a warm that
     * ran before the frame would push the recorder straight back to OFF, so the
     * microphone would never open. `want_on` holds the enable across that gap:
     * the warm is refused until the first frame is consumed. */
    g.want_on = true;
    return true;
}

void knot_rec_prewarm(bool on)
{
    if (on) {
        /* The recorder that is already consuming owns the sensor; warm is the
         * idle state below it, never a second claim on it. Only a fully idle
         * recorder takes the warm, and an enable that is still waiting on its
         * first frame is not idle: warming it would drop the enable. */
        if (g.prewarm || g.enabled || g.want_on)
            return;

        g.prewarm = true;
        /* The sensor, not the recorder: no card is needed, because nothing is
         * written. The recorder stays OFF and the ring simply fills. */
        (void)knot_capture_start();
    } else {
        if (!g.prewarm)
            return;

        g.prewarm = false;
        /* Nothing is recording, so the warm had the sensor to itself. */
        if (!g.enabled)
            knot_capture_stop();
    }
}

bool knot_rec_config(int thr0_db, int thr1_db, uint32_t t0_ms, uint32_t t1_ms)
{
    return knot_capture_config(thr0_db, thr1_db, t0_ms, t1_ms);
}

void knot_rec_calibrate(void)
{
    knot_capture_calibrate();
}
