#include "knot/audio.h"

#include "knot/capture.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/translate.h"
#include "voice/chat.h"
#include "voice/ear.h"

#include "audio/ring.h"
#include "audio/rate.h"
#include "knot/audio_mem.h"

#include "tools/fstool.h"

#include "knot/card.h"
#include "knot/config.h"
#include "card/store_route.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/session.h"
#include "knot/speaker.h"
#include "knot/time.h"
#include "knot/tool.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>

/* The task's own stack: its deepest path is one FatFs read, the same order as
 * the recorder's, and the same reason it is not the loop's. */
/* The play path runs with flash and TLS work on the other core; 2,560 B was
 * enough until the camera stream started before the player and the worst path
 * hit the canary. One page more is cheaper than a reboot. */
#define PLAY_STACK 4096u
#define PRIME_MS KNOT_SPEECH_PRIME_MS

/* What a dry read pads with: ten milliseconds at the rate the speech plays, so
 * the gap a listener hears is the same length whatever the rate is spelled as.
 * Short on purpose - the DMA clock keeps moving without turning one empty read
 * into a long audible hole. */
#define SILENCE_MS 10u
#define SILENCE_SAMPLES (KNOT_SPEECH_RATE / 1000u * SILENCE_MS)

/* A path is the mount point, `/voice/...`, a day and an hour. `full` also holds
 * the name a bare request resolves to inside `/voice/play`. */
#define PLAY_PATH_MAX 96u

/* Transitions waiting for the loop: one for the file that started and one for
 * the file that ended. Nothing else is news here. */
#define PLAY_EVENTS 2u

/* The canonical header a take is written with, and the only one this reads. */
#define WAV_HEADER 44u

/* The speech service's rate, named once in the core's config. A live stream is
 * played at that rate. A WAV of that rate on the card is still brought down to
 * 16 kHz here, because the file player hands the speaker the core's rate. */
#define WAV_RATE_24K KNOT_SPEECH_RATE

/* The name a live stream carries in the view instead of a path. It is how a
 * reader tells the speech path's ring from a file with no second state. */
#define LIVE_STREAM_NAME "a live stream"

/* One cycle of a sine, sixty-four points, at a quarter of full scale (8192). A
 * table and not `sinf`: the core may not link libm, and a tone is walked one
 * point at a time out of this.
 *
 * The amplitude is chosen against both listeners. A quarter of full scale is
 * -12 dBFS, which no VAD tuned for a room can miss, and it is a diagnostic
 * rather than a shout in a room where somebody may be sitting. */
static const int16_t SINE[64] = {
        0,   803,  1598,  2378,  3135,  3862,  4551,  5197,
     5793,  6333,  6811,  7225,  7568,  7839,  8035,  8153,
     8192,  8153,  8035,  7839,  7568,  7225,  6811,  6333,
     5793,  5197,  4551,  3862,  3135,  2378,  1598,   803,
        0,  -803, -1598, -2378, -3135, -3862, -4551, -5197,
    -5793, -6333, -6811, -7225, -7568, -7839, -8035, -8153,
    -8192, -8153, -8035, -7839, -7568, -7225, -6811, -6333,
    -5793, -5197, -4551, -3862, -3135, -2378, -1598,  -803,
};

/* One note of a ringtone: a frequency for a length. A frequency of zero is a
 * rest, so a tune's gaps are notes too and a melody is one flat list. The
 * boundaries of a sounding note are shaped by the attack and release below, so
 * the first and last samples reach zero and the ear hears a note, not a click. */
typedef struct {
    uint16_t hz;
    uint16_t ms;
} ring_note_t;

/* The attack and release in samples at the core's rate: a few milliseconds up
 * and a longer decay down, the same shape a struck bell's tail has. */
#define RING_ATTACK_SAMPLES (KNOT_AUDIO_RATE / 1000u * 3u)
#define RING_RELEASE_SAMPLES (KNOT_AUDIO_RATE / 1000u * 35u)

/* The five ringtones, one event each. The notes were composed beside
 * `tester/audio/gen_rings.py`, so the WAVs a person previews and the tunes the
 * board makes out of its own sine table are the same melodies; the board's
 * version has no overtones, which is the price of no file to read. */
static const ring_note_t RING_ALARM[] = {
    { 880, 180 }, { 0, 70 }, { 880, 180 }, { 0, 70 }, { 880, 180 }, { 0, 260 },
    { 880, 180 }, { 0, 70 }, { 880, 180 }, { 0, 70 }, { 880, 180 }, { 0, 260 },
};
static const ring_note_t RING_REMIND[] = {
    { 1047, 700 },
};
static const ring_note_t RING_NOTIFY[] = {
    { 784, 220 }, { 659, 520 },
};
static const ring_note_t RING_WARN[] = {
    { 400, 200 }, { 0, 90 }, { 400, 200 }, { 0, 90 }, { 330, 320 },
};
static const ring_note_t RING_CALL[] = {
    { 659, 180 }, { 0, 70 }, { 659, 180 }, { 0, 280 },
    { 659, 180 }, { 0, 70 }, { 659, 180 }, { 0, 280 },
};

/* A name and the notes it stands for. The name is the one the voice tool's
 * `ring` verb takes and the one a reminder's schedule row carries. */
typedef struct {
    const char *name;
    const ring_note_t *notes;
    uint8_t count;
} ring_def_t;

static const ring_def_t RINGS[] = {
    { "alarm",  RING_ALARM,  sizeof RING_ALARM  / sizeof RING_ALARM[0] },
    { "remind", RING_REMIND, sizeof RING_REMIND / sizeof RING_REMIND[0] },
    { "notify", RING_NOTIFY, sizeof RING_NOTIFY / sizeof RING_NOTIFY[0] },
    { "warn",   RING_WARN,   sizeof RING_WARN   / sizeof RING_WARN[0] },
    { "call",   RING_CALL,   sizeof RING_CALL   / sizeof RING_CALL[0] },
};

/* What the loop asked the task for, one request at a time. */
enum {
    WANT_NONE = 0,
    WANT_FILE = 1,
    WANT_TONE = 2,
    WANT_RING = 3,
};

/* A piece of sound, wherever it comes from. The player asks for samples and
 * hands them to the speaker. A card file, a generated tone and a live stream
 * are the three sources; the speaker never learns which one it is saying. */
typedef struct {
    size_t (*read)(int16_t *out, size_t frames);  /* 0 when it is spent */
    void (*close)(void);
} source_t;

static struct {
    bool card;                   /* this side was given the voice volume */
    bool answer;             /* this playback is an answer */
    int16_t *stream;          /* stream_cap samples, allocated at prepare */
    uint32_t stream_cap;      /* one slot stays empty, so full and empty differ */
    uint32_t stream_head, stream_tail; /* the loop publishes, the play task drains */
    uint32_t prime;           /* samples queued before the task may drain */
    uint32_t buffer;          /* live samples that may wait for the speaker */
    bool primed;              /* the cushion was met, or the body has finished */
    bool stream_open;
    bool stream_tx;           /* the speaker was opened for this stream */
    uint32_t stream_first_ms; /* when the first real sample reached the speaker */
    uint32_t underruns;
    uint32_t skipped;         /* stale samples passed over to keep up */
    uint32_t silence_samples;
    uint32_t silence_run;
    uint32_t max_gap_ms;
    uint32_t first_underrun_ms;
    uint32_t last_underrun_ms;
    uint32_t checksum;
    uint32_t max_delta;
    int16_t last_sample;
    bool have_last_sample;
    volatile uint8_t want;     /* one of the WANT_* above */
    volatile uint8_t stop;     /* the loop asked for the sound to end */
    char asked[KNOT_MIC_FILE_MAX];
    uint16_t want_hz;          /* a tone: what, and for how long */
    uint32_t want_ms;
    char want_ring[16];        /* a ring: which named tune */

    const source_t *src;
    FILE *f;
    uint32_t file_rate;        /* the file's own rate; 24 kHz is converted here */
    uint32_t play_rate;        /* samples handed to the speaker, per second */
    int16_t *chunk;           /* KNOT_PLAY_CHUNK / 2 samples, at prepare */
    uint32_t samples;          /* samples already handed to the speaker */
    uint32_t plays;

    uint32_t tone_left;        /* samples the tone still has to make */
    uint32_t tone_step;        /* phase advance per sample, 2^32 a cycle */
    uint32_t tone_phase;

    const ring_note_t *melody_notes; /* the tune being played, or NULL */
    uint32_t melody_count;     /* notes in the tune */
    uint32_t melody_idx;       /* the note in hand */
    uint32_t melody_left;      /* samples left of the note in hand */
    uint32_t melody_total;     /* the note's own length, for the envelope */
    uint16_t melody_hz;        /* the note in hand; 0 is a rest */

    knot_play_view_t view;
    knot_audio_event_t events[PLAY_EVENTS];
    audio_ring_t event_ring;
} g;

static bool full_path(const char *rel, char *out, size_t cap);

/* The transition as the loop says it, from the loop's own stack: the link
 * belongs to the loop, and the card lock is not taken here. */
void knot_play_announce(void)
{
    knot_play_event_t ev;

    while (audio_ring_take(&g.event_ring, &ev)) {
        char value[KNOT_MIC_FILE_MAX + 16];

        if (ev.state == KNOT_PLAY_PLAYING)
            snprintf(value, sizeof value, "playing %s", ev.file);
        else
            snprintf(value, sizeof value, "stopped");

        knot_session_emit("play", NULL, NULL, value);
        knot_log(KNOT_LOG_INFO, "voice: %s", value);
    }
}

/* ---- the view ---- */

static void publish(void)
{
    uint32_t rate = g.play_rate ? g.play_rate : KNOT_AUDIO_RATE;

    g.view.pos_ms = (uint32_t)((uint64_t)g.samples * 1000u / rate);
    knot_play_publish(&g.view);
}

/* A transition becomes true in one place, so the loop hears about every one of
 * them exactly once. */
static void enter(uint8_t state)
{
    audio_ring_enter(&g.event_ring, &g.view.state, state, g.view.file);
}

/* ---- the sources ---- */

/* A card file, read a piece at a time under the same lock the recorder writes
 * under. A short read is the end: the header's length is the whole of the take,
 * and a reader that asked for more than is left gets what is left. */
static size_t read_file(int16_t *out, size_t frames)
{
    size_t got;
    size_t want = frames;

    /* A group is three 24 kHz samples in, two 16 kHz samples out. The read size
     * is kept a multiple of three so no group is split between reads. */
    if (g.file_rate != KNOT_AUDIO_RATE) {
        want -= want % 3u;
        if (want == 0)
            want = frames;
    }

    knot_lock();
    got = fread(out, sizeof out[0], want, g.f);
    knot_unlock();

    /* In place. A group is three samples in and two out, so the write never
     * reaches a sample this call has not read yet. */
    if (g.file_rate != KNOT_AUDIO_RATE)
        got = knot_pcm_24_to_16(out, got, out, got);

    return got;
}

static void close_file(void)
{
    if (g.f) {
        knot_lock();
        fclose(g.f);
        knot_unlock();
    }

    g.f = NULL;
    g.file_rate = 0;
}

/* A tone is a phase accumulator walking the table: a frequency is a step, not a
 * division per sample, and the whole of it is three numbers. It ends when its
 * own count runs out, which is the same "short read" a file ends on - so the
 * player has one way of finishing and no special case for silk purses. */
static size_t read_tone(int16_t *out, size_t frames)
{
    size_t n = 0;

    while (n < frames && g.tone_left > 0) {
        out[n++] = SINE[g.tone_phase >> 26];
        g.tone_phase += g.tone_step;
        g.tone_left--;
    }

    return n;
}

/* A melody is a tone that changes note: the same sine table and phase
 * accumulator, but the note in hand advances through a list, and a rest (a zero
 * frequency) writes silence rather than a sine. Each sounding note is shaped so
 * its first and last samples reach zero; a rest is already silent and skips the
 * shape. It ends when the list does, which is the same "short read" a file ends
 * on, so the player has one way of finishing and no special case. */
static size_t read_melody(int16_t *out, size_t frames)
{
    size_t n = 0;

    while (n < frames) {
        if (g.melody_left == 0) {
            if (g.melody_idx >= g.melody_count)
                break;

            const ring_note_t *note = &g.melody_notes[g.melody_idx++];

            g.melody_hz = note->hz;
            g.melody_total = (uint32_t)note->ms * KNOT_AUDIO_RATE / 1000u;
            g.melody_left = g.melody_total;
            g.tone_step = (uint32_t)(((uint64_t)note->hz << 32) / KNOT_AUDIO_RATE);
            g.tone_phase = 0;
        }

        int16_t s = 0;

        if (g.melody_hz != 0) {
            s = SINE[g.tone_phase >> 26];
            g.tone_phase += g.tone_step;

            /* The envelope as 256 fixed point: up at the head, down at the
             * tail. The notes are long enough that the two never meet, so the
             * body of a note is full scale. */
            uint32_t elapsed = g.melody_total - g.melody_left;
            uint32_t shape = 256;

            if (elapsed < RING_ATTACK_SAMPLES)
                shape = shape * elapsed / RING_ATTACK_SAMPLES;
            if (g.melody_left <= RING_RELEASE_SAMPLES)
                shape = shape * g.melody_left / RING_RELEASE_SAMPLES;

            s = (int16_t)((int32_t)s * (int32_t)shape / 256);
        }

        out[n++] = s;
        g.melody_left--;
    }

    return n;
}

/* The loop writes the ring and the play task drains it, on two cores. A release
 * store of the index happens after the sample it publishes, so the other side
 * cannot observe the index and then read a sample that has not landed. */
static uint32_t load_head(void)
{
    return __atomic_load_n(&g.stream_head, __ATOMIC_ACQUIRE);
}

static void store_head(uint32_t head)
{
    __atomic_store_n(&g.stream_head, head, __ATOMIC_RELEASE);
}

static uint32_t load_tail(void)
{
    return __atomic_load_n(&g.stream_tail, __ATOMIC_ACQUIRE);
}

static void store_tail(uint32_t tail)
{
    __atomic_store_n(&g.stream_tail, tail, __ATOMIC_RELEASE);
}

static bool load_open(void)
{
    return __atomic_load_n(&g.stream_open, __ATOMIC_ACQUIRE);
}

static void store_open(bool open)
{
    __atomic_store_n(&g.stream_open, open, __ATOMIC_RELEASE);
}

static bool load_primed(void)
{
    return __atomic_load_n(&g.primed, __ATOMIC_ACQUIRE);
}

static void store_primed(bool primed)
{
    __atomic_store_n(&g.primed, primed, __ATOMIC_RELEASE);
}

/* Empty and still open is an underrun, counted and returned. The play task
 * sleeps a millisecond and tries again; waiting inside this read would hold
 * the task that is supposed to be blocked on the speaker instead.
 *
 * The first samples are not an underrun. The task waits until the cushion
 * is queued, or the body is finished, and only then takes samples.
 * Otherwise the ring stays empty and the DMA plays the gaps. */
static size_t read_stream(int16_t *out, size_t frames)
{
    size_t n = 0;
    uint32_t tail = load_tail();
    uint32_t head = load_head();
    uint32_t queued = head >= tail ? head - tail : g.stream_cap - tail + head;
    bool open = load_open();

    if (!load_primed()) {
        if (open && queued < g.prime)
            return 0;
        store_primed(true);
    }

    /* Late audio is passed over, not played. The service sends each slice once
     * and never waits, so whatever a step could not read is already stale by
     * the time it lands; playing it would put the speaker that much further
     * behind for the rest of the answer and never catch up. The tail jumps to
     * the live edge less the budget and the samples it passed are counted -
     * a jump is a fact the cable should be able to read, not a silence to be
     * inferred from a seam in the speech. */
    if (queued > g.buffer) {
        /* Past the budget, and a frame further back than the budget: trimming
         * to the line itself leaves the ring sitting on it, so every arrival
         * of jitter clips a few milliseconds and the answer crackles. The
         * frame of headroom is what keeps a trim a rare event. */
        uint32_t frame = g.play_rate * KNOT_SPEECH_SLICE_MS / 1000u;
        uint32_t skip = queued - g.buffer + frame;

        tail = (tail + skip) % g.stream_cap;
        store_tail(tail);
        g.skipped += skip;
        queued = g.buffer;
        head = load_head();
    }

    while (n < frames && tail != head) {
        out[n++] = g.stream[tail];
        tail = (tail + 1u) % g.stream_cap;
        head = load_head();
    }

    if (n > 0)
        store_tail(tail);

    if (n == 0 && open)
        g.underruns++;

    return n;
}

static void close_stream(void)
{
    store_open(false);
}

static const source_t FILE_SOURCE = { read_file, close_file };
static const source_t TONE_SOURCE = { read_tone, NULL };
static const source_t MELODY_SOURCE = { read_melody, NULL };
static const source_t STREAM_SOURCE = { read_stream, close_stream };

/* Nothing is spoken twice: whatever the source is, giving it up is one call and
 * one reset of the position, so the next piece starts at the beginning. */
static void close_source(void)
{
    if (g.src && g.src->close)
        g.src->close();

    g.src = NULL;
    g.samples = 0;
}

/* The chat key, a meeting, a translation, or a call (the ear named "agent")
 * still wants the microphone when the speaker goes quiet. */
static bool room_wants_mic(void)
{
    const char *who = knot_ear_who();

    if (knot_chat_on() || knot_meeting_on() || knot_translate_listening())
        return true;
    return who && strcmp(who, "agent") == 0;
}

static void enter_idle(void)
{
    close_source();
    if (g.silence_run > 0 && g.play_rate > 0) {
        uint32_t gap_ms = g.silence_run * 1000u / g.play_rate;

        if (gap_ms > g.max_gap_ms)
            g.max_gap_ms = gap_ms;
        g.silence_run = 0;
    }
    if (g.underruns) {
        knot_log(KNOT_LOG_WARN, "player: the stream ran dry %u times",
                 (unsigned)g.underruns);
    }
    /* How long the audio took against how long it says it is. A ratio under
     * one is the I2S clock playing slower than the rate the samples were made
     * at - heard as a flat voice and seen as a ring that keeps filling. */
    if (g.stream_tx && g.samples && g.play_rate && g.stream_first_ms) {
        uint32_t audio = g.samples * 1000u / g.play_rate;
        uint32_t wall = knot_time_mono_ms() - g.stream_first_ms;

        knot_log(KNOT_LOG_INFO, "player: %u ms of audio in %u ms, ratio %u",
                 (unsigned)audio, (unsigned)wall,
                 (unsigned)(wall ? audio * 1000u / wall : 0u));
    }
    if (g.skipped) {
        knot_log(KNOT_LOG_INFO,
                 "player: the stream passed over %u samples to keep up",
                 (unsigned)g.skipped);
    }
    g.view.file[0] = '\0';
    enter(KNOT_PLAY_IDLE);
    publish();

    if (!knot_capture_active() && room_wants_mic())
        (void)knot_capture_start();
}

/* A request while something is being spoken replaces it rather than queueing
 * behind it: someone who asks for sound wants it now, and the old one is closed
 * first so the cable hears where it stopped. */
static void replace(void)
{
    if (g.view.state == KNOT_PLAY_PLAYING)
        enter_idle();
}

/* ---- the path ---- */

static bool is_wav(const char *name)
{
    size_t n = strlen(name);

    return n > 4 && strcmp(name + n - 4, ".wav") == 0;
}

/* The oldest file waiting: the smallest name in `/voice/play`, which for this
 * board's naming is the earliest one put there. The directory is opened one
 * level deep and never recursed, so a tree copied onto the card costs this scan
 * nothing. */
static bool oldest_in_play(char *rel, size_t cap)
{
    char dir[PLAY_PATH_MAX];
    DIR *d;

    if (!full_path(KNOT_VOICE_PLAY, dir, sizeof dir))
        return false;

    d = opendir(dir);
    if (!d)
        return false;

    char best[KNOT_MIC_FILE_MAX] = "";

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        size_t n = strlen(e->d_name);

        if (!is_wav(e->d_name))
            continue;
        /* A name that cannot be addressed on the card is not a file to speak:
         * the path built from it would be longer than a take's own. */
        if (n >= sizeof best)
            continue;
        if (best[0] && strcmp(e->d_name, best) >= 0)
            continue;
        memcpy(best, e->d_name, n + 1);
    }

    closedir(d);

    if (!best[0])
        return false;

    int n = snprintf(rel, cap, KNOT_VOICE_PLAY "/%s", best);
    return n > 0 && (size_t)n < cap;
}

/* A request names a file. A bare name is a file waiting to be spoken; a path
 * that starts at the root is taken as it is, which is how a take recorded here
 * can be played back to the room it was recorded in. */
static bool resolve(const char *asked, char *rel, size_t cap)
{
    int n;

    if (!asked || !asked[0])
        return oldest_in_play(rel, cap);

    if (asked[0] == '/')
        n = snprintf(rel, cap, "%s", asked);
    else
        n = snprintf(rel, cap, KNOT_VOICE_PLAY "/%s", asked);

    return n > 0 && (size_t)n < cap;
}

/* ---- the file ---- */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* The one header this board writes is the one it reads: mono, 16 bits, the
 * recorder's rate. Anything else is refused rather than resampled, because a
 * rate the speaker was not opened at would play at the wrong speed and sound
 * like a fault in the board rather than a mismatch in the file. */
static bool header_ok(const uint8_t *h, uint32_t *rate, uint32_t *samples)
{
    if (memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0)
        return false;
    if (le16(h + 20) != 1 || le16(h + 22) != 1 || le16(h + 34) != 16)
        return false;

    uint32_t r = le32(h + 24);

    if (r != KNOT_AUDIO_RATE && r != WAV_RATE_24K)
        return false;

    *rate = r;
    *samples = le32(h + 40) / KNOT_AUDIO_SAMPLE_BYTES;
    return true;
}

/* The speaker is opened for the file and closed when it ends, rather than held
 * open for the life of the board: a DAC left enabled and fed silence is a pin
 * driving nothing, and the microphone's own path never has to think about it. */
static bool open_file(const char *rel)
{
    char full[PLAY_PATH_MAX];
    uint8_t h[WAV_HEADER];
    uint32_t rate = 0;
    uint32_t samples = 0;

    if (!full_path(rel, full, sizeof full))
        return false;

    replace();

    if (knot_speaker_open(KNOT_AUDIO_RATE) != 0)
        return false;

    g.play_rate = KNOT_AUDIO_RATE;

    knot_lock();
    g.f = fopen(full, "rb");
    bool ok = g.f && fread(h, 1, sizeof h, g.f) == sizeof h &&
              header_ok(h, &rate, &samples);
    knot_unlock();

    if (!ok) {
        knot_log(KNOT_LOG_WARN, "voice: %s is not a take this board reads", rel);
        close_file();
        knot_speaker_close();
        return false;
    }

    g.src = &FILE_SOURCE;
    g.file_rate = rate;
    snprintf(g.view.file, sizeof g.view.file, "%s", rel);
    g.samples = 0;
    g.view.dur_ms = samples * 1000u / rate;
    enter(KNOT_PLAY_PLAYING);
    publish();
    return true;
}

/* A tone needs no card and no file: it is the one sound this board can make out
 * of its own devices, which is what makes it usable as a check of the speaker
 * on a board whose card is empty, and as the thing a microphone in an empty
 * room can be given to hear. */
static bool open_tone(unsigned hz, unsigned ms)
{
    replace();

    if (knot_speaker_open(KNOT_AUDIO_RATE) != 0)
        return false;

    g.play_rate = KNOT_AUDIO_RATE;
    g.tone_left = (uint32_t)((uint64_t)ms * KNOT_AUDIO_RATE / 1000u);
    g.tone_step = (uint32_t)(((uint64_t)hz << 32) / KNOT_AUDIO_RATE);
    g.tone_phase = 0;

    g.src = &TONE_SOURCE;
    g.samples = 0;
    snprintf(g.view.file, sizeof g.view.file, "a %u Hz tone", hz);
    g.view.dur_ms = ms;
    enter(KNOT_PLAY_PLAYING);
    publish();
    return true;
}

/* A named ring is a tune the board already knows, out of the same sine table a
 * tone uses: no card, no file, no bytes to read. It is what an alarm sounds on
 * a board whose card is empty. The name was checked by `knot_play_ring` before
 * the request landed; finding it again here is the same lookup the caller did,
 * and it cannot miss. */
static bool open_ring(const char *name)
{
    const ring_def_t *def = NULL;

    for (size_t i = 0; i < sizeof RINGS / sizeof RINGS[0]; i++) {
        if (strcmp(RINGS[i].name, name) == 0) {
            def = &RINGS[i];
            break;
        }
    }

    if (!def)
        return false;

    replace();

    if (knot_speaker_open(KNOT_AUDIO_RATE) != 0)
        return false;

    g.play_rate = KNOT_AUDIO_RATE;
    g.melody_notes = def->notes;
    g.melody_count = def->count;
    g.melody_idx = 0;
    g.melody_left = 0;
    g.melody_total = 0;
    g.melody_hz = 0;
    g.tone_phase = 0;
    g.tone_step = 0;

    g.src = &MELODY_SOURCE;
    g.samples = 0;

    uint32_t dur = 0;

    for (uint8_t i = 0; i < def->count; i++)
        dur += def->notes[i].ms;

    snprintf(g.view.file, sizeof g.view.file, "the %s ring", name);
    g.view.dur_ms = dur;
    enter(KNOT_PLAY_PLAYING);
    publish();
    return true;
}

/* ---- the step ---- */

static void apply_want(void)
{
    uint8_t want;
    char asked[KNOT_MIC_FILE_MAX];
    char ring[16];
    unsigned hz, ms;

    if (g.stop) {
        g.stop = 0;
        if (g.view.state == KNOT_PLAY_PLAYING)
            enter_idle();
        return;
    }

    /* The request and the values that came with it are taken together, so a
     * second request landing mid-copy is a next step's business and not a
     * mixture of two. */
    knot_lock();
    want = g.want;
    g.want = WANT_NONE;
    memcpy(asked, g.asked, sizeof asked);
    memcpy(ring, g.want_ring, sizeof ring);
    hz = g.want_hz;
    ms = g.want_ms;
    knot_unlock();

    if (want == WANT_NONE)
        return;

    if (want == WANT_TONE) {
        open_tone(hz, ms);
        return;
    }

    if (want == WANT_RING) {
        open_ring(ring);
        return;
    }

    char resolved[KNOT_MIC_FILE_MAX];

    if (resolve(asked, resolved, sizeof resolved) && open_file(resolved))
        return;

    knot_log(KNOT_LOG_WARN, "voice: nothing to play");
    enter_idle();
}

static void checksum_real_samples(const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        g.checksum ^= (uint16_t)pcm[i];
        g.checksum *= UINT32_C(16777619);
    }
}

static void note_output_samples(const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int32_t delta = g.have_last_sample ? (int32_t)pcm[i] - g.last_sample : 0;

        if (delta < 0)
            delta = -delta;
        if ((uint32_t)delta > g.max_delta)
            g.max_delta = (uint32_t)delta;
        g.last_sample = pcm[i];
        g.have_last_sample = true;
    }
}

/* The speaker's digital gain, from `voice.volume`: 0 mutes, 100 is unity. The
 * one place every source passes through - a file, a tone and a live stream all
 * hand their samples to the device through `stream_chunk` - so this is the
 * single point a volume can scale without a backend learning the number. */
static void apply_volume(int16_t *pcm, size_t n)
{
    unsigned scale = knot_settings_voice_volume();

    if (scale >= 100u)
        return;

    for (size_t i = 0; i < n; i++)
        pcm[i] = (int16_t)((int32_t)pcm[i] * (int32_t)scale / 100);
}

/* One piece of the source, handed to the device. The write blocks, so this is
 * where the reader is held to the speed of the speaker - the whole of the
 * pacing, and the reason nothing here keeps a file in memory. */
static bool stream_chunk(void)
{
    size_t want = KNOT_PLAY_CHUNK / 2u;
    size_t got = g.src->read(g.chunk, want);

    if (got == 0) {
        /* Short silence keeps the DMA clock moving without turning one empty
         * read into a long audible gap. */
        if (g.src == &STREAM_SOURCE && g.stream_tx && load_open() &&
            load_primed()) {
            if (g.first_underrun_ms == 0)
                g.first_underrun_ms = knot_time_mono_ms();
            g.last_underrun_ms = knot_time_mono_ms();
            if ((g.underruns & 7u) == 1u) {
                knot_log(KNOT_LOG_DEBUG,
                         "player: underrun %u at %u ms, %u real samples",
                         (unsigned)g.underruns, (unsigned)knot_time_mono_ms(),
                         (unsigned)g.samples);
            }
            for (size_t i = 0; i < SILENCE_SAMPLES; i++) {
                g.chunk[i] = (int16_t)((int32_t)g.last_sample *
                                       (int32_t)(SILENCE_SAMPLES - i) /
                                       (int32_t)SILENCE_SAMPLES);
            }
            if (knot_speaker_write(g.chunk, SILENCE_SAMPLES) < 0) {
                knot_log(KNOT_LOG_ERROR, "voice: the speaker stopped answering");
                knot_speaker_close();
                enter_idle();
                return false;
            }
            note_output_samples(g.chunk, SILENCE_SAMPLES);
            g.silence_samples += SILENCE_SAMPLES;
            g.silence_run += SILENCE_SAMPLES;
            return true;
        }
        return false;
    }

    /* The digital gain, the one volume the whole path shares. Applied here
     * rather than in a backend so every source - file, tone, stream - is
     * scaled the same and the speaker port never has to know the number.
     * Unity (100) passes through untouched. */
    apply_volume(g.chunk, got);

    size_t fade = g.silence_run > 0 ? got : 0;

    if (fade > SILENCE_SAMPLES)
        fade = SILENCE_SAMPLES;
    checksum_real_samples(g.chunk, got);
    if (g.silence_run > 0) {
        uint32_t gap_ms = g.silence_run * 1000u / g.play_rate;

        if (gap_ms > g.max_gap_ms)
            g.max_gap_ms = gap_ms;
        g.silence_run = 0;
    }
    for (size_t i = 0; i < fade; i++) {
        g.chunk[i] = (int16_t)((int32_t)g.chunk[i] * (int32_t)(i + 1u) /
                               (int32_t)fade);
    }

    /* The live stream waits for its cushion before this read returns, so the
     * speaker is opened on the first of those samples, and not while the ring
     * is still filling. Later chunks find it already open. */
    if (g.src == &STREAM_SOURCE && !g.stream_tx) {
        if (knot_speaker_open(g.play_rate) != 0) {
            knot_log(KNOT_LOG_ERROR, "voice: the speaker stopped answering");
            knot_speaker_close();
            enter_idle();
            return false;
        }
        g.stream_tx = true;
        g.stream_first_ms = knot_time_mono_ms();
    }

    if (knot_speaker_write(g.chunk, got) < 0) {
        knot_log(KNOT_LOG_ERROR, "voice: the speaker stopped answering");
        knot_speaker_close();
        enter_idle();
        return false;
    }

    note_output_samples(g.chunk, got);
    g.samples += (uint32_t)got;
    publish();
    return true;
}

static bool knot_play_step(void)
{
    apply_want();

    if (g.view.state != KNOT_PLAY_PLAYING)
        return false;

    if (g.stop) {
        g.stop = 0;
        enter_idle();
        return false;
    }

    if (!stream_chunk()) {
        /* An open stream with an empty ring is waiting on its writer, not
         * finished. Ending it here would cut a sentence off at the first gap.
         * The play task sleeps and tries again; the read itself does not. */
        if (g.src == &STREAM_SOURCE && load_open() &&
            g.view.state == KNOT_PLAY_PLAYING)
            return false;

        /* The source is spent: the speaker is given back and the count moves.
         * There is no distinction here between a file that ended and a tone
         * that did, because there is none to a listener. A speaker that stopped
         * answering has already gone idle above and is not a sound played. */
        if (g.view.state == KNOT_PLAY_PLAYING) {
            if (g.src == &STREAM_SOURCE)
                knot_log(KNOT_LOG_INFO,
                         "player: the stream handed the speaker %u samples",
                         (unsigned)g.samples);
            g.plays++;
            g.view.plays = g.plays;
            enter_idle();
        }
        return false;
    }

    return true;
}

static void play_task(void *arg)
{
    (void)arg;

    for (;;) {
        if (!knot_play_step())
            knot_delay_ms(1);
    }
}

/* ---- the stream ---- */

bool knot_play_stream_open(uint32_t rate)
{
    if (rate != KNOT_AUDIO_RATE && rate != WAV_RATE_24K)
        return false;

    g.answer = false;
    replace();
    g.stop = 0;

    g.play_rate = rate;

    /* A bounded jitter cushion, or half the ring when it is shorter. Short
     * responses still start as soon as the caller commits them. */
    g.prime = rate * PRIME_MS / 1000u;
    if (g.stream_cap > 2u && g.prime > g.stream_cap / 2u)
        g.prime = g.stream_cap / 2u;
    if (g.prime < 1u)
        g.prime = 1u;

    /* The jitter budget, in samples at the rate this stream plays. A ring
     * shorter than the budget is its own answer, and the cushion is never the
     * whole of it. */
    g.buffer = rate * KNOT_SPEECH_BUFFER_MS / 1000u;
    if (g.stream_cap > 2u && g.buffer > g.stream_cap / 2u)
        g.buffer = g.stream_cap / 2u;
    if (g.buffer < g.prime)
        g.buffer = g.prime;

    store_head(0);
    store_tail(0);
    g.underruns = 0;
    g.skipped = 0;
    g.silence_samples = 0;
    g.silence_run = 0;
    g.max_gap_ms = 0;
    g.first_underrun_ms = 0;
    g.last_underrun_ms = 0;
    g.checksum = UINT32_C(2166136261);
    g.max_delta = 0;
    g.last_sample = 0;
    g.have_last_sample = false;
    g.stream_tx = false;
    g.stream_first_ms = 0;
    store_primed(false);
    store_open(true);

    g.src = &STREAM_SOURCE;
    g.samples = 0;
    snprintf(g.view.file, sizeof g.view.file, "%s", LIVE_STREAM_NAME);
    g.view.dur_ms = 0;
    enter(KNOT_PLAY_PLAYING);
    publish();
    return true;
}

void knot_play_stream_defer(void)
{
    /* Queued audio never reaches a prime of the whole ring: one slot stays
     * empty so full and empty differ. The speaker therefore waits for commit. */
    if (g.stream_cap > 1u)
        g.prime = g.stream_cap;
}

void knot_play_stream_commit(void)
{
    store_primed(true);
}

long knot_play_stream_write(const int16_t *pcm, size_t samples)
{
    size_t done = 0;

    if (!load_open() || !pcm)
        return -1;

    while (done < samples) {
        uint32_t head = load_head();
        uint32_t next = (head + 1u) % g.stream_cap;

        if (next == load_tail())
            break;

        g.stream[head] = pcm[done++];
        store_head(next);
    }

    return (long)done;
}

void knot_play_stream_close(void)
{
    if (!load_open())
        return;

    store_open(false);
}

uint32_t knot_play_stream_underruns(void)
{
    return g.underruns;
}

uint32_t knot_play_stream_played_ms(void)
{
    if (!g.play_rate)
        return 0;
    return g.samples * 1000u / g.play_rate;
}

uint32_t knot_play_stream_wall_ms(void)
{
    if (!g.stream_first_ms)
        return 0;
    return knot_time_mono_ms() - g.stream_first_ms;
}

uint32_t knot_play_stream_skipped(void)
{
    return g.skipped;
}

uint32_t knot_play_stream_silence(void)
{
    return g.silence_samples;
}

uint32_t knot_play_stream_max_gap_ms(void)
{
    return g.max_gap_ms;
}

uint32_t knot_play_stream_first_underrun_ms(void)
{
    return g.first_underrun_ms;
}

uint32_t knot_play_stream_last_underrun_ms(void)
{
    return g.last_underrun_ms;
}

uint32_t knot_play_stream_checksum(void)
{
    return g.checksum;
}

uint32_t knot_play_stream_max_delta(void)
{
    return g.max_delta;
}

uint32_t knot_play_stream_queued(void)
{
    uint32_t tail;
    uint32_t head;

    if (!load_open() || g.stream_cap == 0)
        return 0;

    tail = load_tail();
    head = load_head();
    return head >= tail ? head - tail : g.stream_cap - tail + head;
}

bool knot_play_stream_live(void)
{
    knot_play_view_t v;

    return knot_play_view(&v) && v.state == KNOT_PLAY_PLAYING &&
           strcmp(v.file, LIVE_STREAM_NAME) == 0;
}

/* ---- the loop's half ---- */

void knot_play_set_root(const char *root)
{
    knot_voice_set_root(root);
    g.card = root != NULL && root[0] != '\0';
}

/* The card's own name when there is one, the board's flash when there is not:
 * `rel` always starts at `/`, so the root and the relative name join without a
 * second separator. */
static bool full_path(const char *rel, char *out, size_t cap)
{
    const char *root = knot_voice_root();

    if (g.card && root && root[0]) {
        int n = snprintf(out, cap, "%s%s", root, rel);
        return n > 0 && (size_t)n < cap;
    }

    return knot_path_abs(rel, out, cap);
}

/* One allocation for the life of the board. The platform names the ring: half
 * a second where the arena is internal RAM, and thirty seconds at 24 kHz
 * where the buffers sit in PSRAM. The speaker is already playing while the
 * ring is still being filled. A block that cannot be had whole refuses the
 * prepare: a half ring would clip the answer and say nothing. */
static bool buffers(void)
{
    if (g.stream && g.chunk)
        return true;

    size_t samples = knot_audio_stream_samples();

    if (samples < 2)
        return false;

    g.stream = knot_audio_mem_alloc(samples * sizeof *g.stream);
    g.chunk = knot_audio_mem_alloc((KNOT_PLAY_CHUNK / 2u) * sizeof *g.chunk);

    if (!g.stream || !g.chunk) {
        knot_log(KNOT_LOG_WARN, "player: no room for its buffers");
        knot_audio_mem_release(g.stream, samples * sizeof *g.stream);
        knot_audio_mem_release(g.chunk,
                               (KNOT_PLAY_CHUNK / 2u) * sizeof *g.chunk);
        g.stream = NULL;
        g.chunk = NULL;
        return false;
    }

    g.stream_cap = (uint32_t)samples;
    knot_log(KNOT_LOG_INFO, "player: the stream ring holds %u samples",
             (unsigned)g.stream_cap);
    return true;
}

int knot_play_prepare(void)
{
    if (!buffers())
        return -1;

    /* Asked for and closed again: what the boot needs to know is whether the
     * device answers at all, and a speaker says that by opening. */
    if (knot_speaker_open(KNOT_AUDIO_RATE) != 0)
        return -1;

    knot_caps_note(KNOT_CAP_SPEAKER);
    knot_speaker_close();

    /* The lock is normally made by the view, before the core exists; the
     * recorder and the player are the writers that need one on a build with no
     * panel. Both calls are idempotent. */
    knot_lock_init();

    /* `play/` is made at boot rather than at the first request: it is the one
     * half of the tree a person writes into with the card in a reader, and a
     * directory that does not exist is a directory nobody puts a file in. The
     * trailing slash is what asks for the leaf as well as its parents. */
    char dir[PLAY_PATH_MAX];

    if (g.card && full_path(KNOT_VOICE_PLAY "/", dir, sizeof dir)) {
        knot_lock();
        knot_fs_make_dirs(knot_voice_root() ? knot_voice_root() : "", dir);
        knot_unlock();
    }

    audio_ring_set(&g.event_ring, g.events, PLAY_EVENTS);

    g.view.state = KNOT_PLAY_IDLE;
    publish();

    return 0;
}

bool knot_play_pump(void)
{
    return knot_play_step();
}

int knot_play_start_task(void)
{
    if (knot_task_start("play", play_task, NULL, PLAY_STACK, KNOT_TASK_CORE) != 0)
        return -1;

    return 0;
}

bool knot_play_file(const char *rel)
{
    g.answer = false;

    if (!g.card) {
        knot_log(KNOT_LOG_WARN, "voice: no volume, nothing to play from");
        return false;
    }

    knot_lock();
    g.asked[0] = '\0';
    if (rel)
        snprintf(g.asked, sizeof g.asked, "%s", rel);
    g.want = WANT_FILE;
    knot_unlock();

    return true;
}

void knot_play_tone(unsigned hz, unsigned ms)
{
    g.answer = false;

    knot_lock();
    g.want_hz = (uint16_t)hz;
    g.want_ms = (uint32_t)ms;
    g.want = WANT_TONE;
    knot_unlock();
}

bool knot_play_ring(const char *name)
{
    if (!name || !name[0])
        return false;

    /* The name is checked here, in the caller's context, so the caller can say
     * "no ring is called that" at once; the player looks the name up again when
     * it opens the tune. A name that is none of the five never lands. */
    for (size_t i = 0; i < sizeof RINGS / sizeof RINGS[0]; i++) {
        if (strcmp(RINGS[i].name, name) != 0)
            continue;

        g.answer = false;

        knot_lock();
        snprintf(g.want_ring, sizeof g.want_ring, "%s", name);
        g.want = WANT_RING;
        knot_unlock();

        return true;
    }

    return false;
}

void knot_play_answer(bool on)
{
    g.answer = on;
}

bool knot_play_answering(void)
{
    return g.answer && g.view.state == KNOT_PLAY_PLAYING;
}

void knot_play_stop(void)
{
    g.stop = 1;
}
