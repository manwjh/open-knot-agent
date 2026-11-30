#ifndef KNOT_AUDIO_H
#define KNOT_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the microphone is doing, as one copy of it: the recorder task writes the
 * block and the prompt and the `mic` tool read it. Three states, because only
 * three things differ in what a person can observe: whether the microphone is
 * open, whether a file is growing, and neither.
 *
 * These are the recorder's device states, not the user semantics: the panel
 * speaks of "listening" (speech being turned into text), and the microphone
 * itself stays warm unless a mutually exclusive page takes it. The cable's
 * `mic` row reports these three; the navigation row's icon reports listening. */
enum {
    KNOT_MIC_OFF,        /* the microphone is closed and nothing is captured */
    KNOT_MIC_LISTENING,  /* capturing; the next frame opens the take */
    KNOT_MIC_RECORDING   /* every frame goes into the open file until capture
                          * stops; the storage ceiling only splits the file */
};

/* A card-relative path, `/voice/rec/20261031/231205.wav`: the one line the prompt and
 * the tool both show, so neither has to know where the card is mounted. */
#define KNOT_MIC_FILE_MAX 48u

typedef struct {
    uint8_t  state;                    /* one of the KNOT_MIC_* states */
    bool     card;                     /* a volume to record onto was opened */
    int16_t  thr0_db;                  /* a frame under this ends a take */
    int16_t  thr1_db;                  /* a frame over this starts one */
    uint32_t t0_ms;                    /* how long under thr0 before it ends */
    uint32_t t1_ms;                    /* how long over thr1 before it starts */
    int16_t  level_db;                 /* the last frame, dBFS */
    int16_t  floor_db;                 /* the room the VAD has tracked */
    uint32_t take_ms;                  /* length of the take in progress */
    uint32_t takes;                    /* files finished since boot */
    char     file[KNOT_MIC_FILE_MAX];  /* the take in progress, empty when none */
    /* The take that closed last, because the prompt line only describes the one
     * in progress: without this, a take that ends is a name nobody can ask for
     * again, and "play that back" has nothing to name. */
    char     last[KNOT_MIC_FILE_MAX];
    uint32_t last_ms;
} knot_mic_view_t;

/* A transition the loop may speak on the cable: which state was entered, and
 * the take it belongs to when one is open. The microphone's and the speaker's
 * rows are the same two fields, so they are one type and the ring that carries
 * them is written once. */
typedef struct {
    uint8_t state;
    char    file[KNOT_MIC_FILE_MAX];
} knot_audio_event_t;

typedef knot_audio_event_t knot_mic_event_t;

/* What the speaker is doing. Two states, because a file being spoken is either
 * growing a position or over: there is no partial state a person could observe
 * in between, and no "paused" for a board with no way to ask it to pause. */
enum {
    KNOT_PLAY_IDLE,      /* nothing is being spoken */
    KNOT_PLAY_PLAYING    /* a file is open and its samples are streaming out */
};

/* The playback half, one copy of it under the same lock the microphone's uses:
 * the reader and the speaker's own bookkeeping never see a mixture of two
 * moments. The position is measured in samples read, not in samples played, so
 * it is the pipeline's clock and not the DAC's. */
typedef struct {
    uint8_t  state;                    /* one of the KNOT_PLAY_* states */
    uint32_t pos_ms;                   /* how far into the file the reader is */
    uint32_t dur_ms;                   /* the file's own length */
    uint32_t plays;                    /* files finished since boot */
    char     file[KNOT_MIC_FILE_MAX];  /* the file being spoken, empty when none */
} knot_play_view_t;

/* A playback transition, queued for the loop for the same reason the
 * microphone's is: a task that wrote a frame from under the card lock would
 * race the loop for the link. */
typedef knot_audio_event_t knot_play_event_t;

/* A copy under the lock. False when this build has no microphone, which is the
 * same fact that keeps the row out of the tool table: a board that cannot hear
 * does not say "not listening", it says nothing. */
bool knot_mic_view(knot_mic_view_t *out);

/* Whether speech is being turned into text right now - the one user-visible
 * fact the navigation row's first icon and the board's user LED both report.
 * It is true while the recorder is listening or recording, and false while it
 * is off; the microphone itself stays warm either way, so "not listening" does
 * not mean "microphone switched off". */
bool knot_listening(void);

/* The speaker's mirror of `knot_listening`: true while a file or a stream is
 * actually sounding. It is the one user-visible "speaking" fact, distinct from
 * `knot_voice_busy` (the transport is still fetching, which is true before the
 * first sample) and from `knot_play_answering` (the answer specifically, for
 * echo suppression). */
bool knot_speaking(void);

/* The voice path's direction, as one three-valued fact the app layer reads
 * instead of assembling device states. Half duplex: the three are exclusive,
 * and SPEAKING is checked first, so a board still sounding its answer is not
 * "listening" even though the microphone stays warm. */
typedef enum {
    KNOT_VOICE_IDLE = 0,    /* neither hearing nor sounding */
    KNOT_VOICE_LISTENING,   /* speech is being turned into text */
    KNOT_VOICE_SPEAKING     /* speech is being sounded */
} knot_voice_dir_t;

knot_voice_dir_t knot_voice_dir(void);

/* The last block's left/right peaks, for a board whose second slot is not
 * wired to a microphone. */
void knot_mic_channel_peaks(int left, int right);
void knot_mic_last_peaks(int *left, int *right);

/* The recorder's half, called from its task after every frame. */
void knot_mic_publish(const knot_mic_view_t *v);

/* The speaker's half. The two views are separate copies written by separate
 * tasks, so a take can grow while a file is being spoken: they are two paths
 * that never share a buffer. */
bool knot_play_view(knot_play_view_t *out);
void knot_play_publish(const knot_play_view_t *v);

/* ---- The microphone's recording path ---- */

/* `capture.c` owns the microphone and continuously buffers PCM plus VAD state;
 * this recorder is one consumer. Every frame while the microphone is open
 * belongs to one take; only the switch closes it, and the card's four-second
 * ceiling is a storage split rather than an utterance boundary. VAD remains
 * metadata for the app's own confirmation policy. Everything that opens the
 * card happens on the recorder task, so control calls state an intention and
 * return.
 *
 * Where recordings land: the one voice volume. NULL means the volume has no
 * files, and no take can be started. `knot_play_set_root` names the same
 * directory; the last path written is the one every reader sees. */
void knot_voice_set_root(const char *root);
const char *knot_voice_root(void);

/* Arm the recorder against that volume. */
void knot_rec_set_root(const char *root);

/* The voice volume, or NULL when it has not been named. */
const char *knot_rec_root(void);

/* Probe the microphone and note the capability. 0 when a microphone answered;
 * run before `knot_init`. The task is started later by `knot_rec_start_task`,
 * after the loop task has its stack. */
int knot_rec_prepare(void);
int knot_rec_start_task(void);

/* Drive capture and the recorder from the caller's task on a single-thread port.
 * `knot_rec_start_task` starts both tasks on the target; do not also pump there. */
bool knot_rec_pump(void);

/* The outer switch: OFF closes the microphone, ON opens it. `on` is refused at
 * once when there is no card to record onto; every other transition lands on
 * the audio task within one frame. The take opens with the first frame and
 * closes with the switch (or the storage ceiling): the VAD never gates a take;
 * it only reports the room to the app layer. */
bool knot_rec_enable(bool on);

/* Warm the microphone sensor without recording: the codec is powered and the
 * capture ring is fed, but the recorder stays OFF and consumes no frame, so a
 * room's voice opens no take. The agent and meeting pages hold this while they
 * are idle, so the key that starts a conversation or a meeting does not wait out
 * the codec's cold start. The start's `knot_rec_enable(true)` ends the warm and
 * begins consuming at once. Idempotent. `knot_rec_enable(false)` while warm
 * keeps the sensor up; leaving the page or any real `enable(true)` takes the
 * warm down. */
void knot_rec_prewarm(bool on);

/* The thresholds in dBFS and the times in milliseconds. Refused as a whole when
 * the pair cannot work: `thr0` must be below `thr1`, the release must not be
 * quicker than the attack, and neither time may be shorter than one frame. */
bool knot_rec_config(int thr0_db, int thr1_db, uint32_t t0_ms, uint32_t t1_ms);

/* Measure the room and place the thresholds either side of it. Returns at once;
 * `status` reports the result when the measurement is done. */
void knot_rec_calibrate(void);

/* A transition the loop task should speak on the cable, as one frame and one log
 * line. The recorder never emits from its own stack: the link belongs to the
 * loop, and a task that wrote a frame from under the card lock would race it.
 * Called from the loop task, every step. */
void knot_rec_announce(void);

/* ---- The speaker's playback path ---- */

/* One task takes sound from a source a piece at a time and hands the pieces to
 * `knot/speaker.h`, which paces them. The source is either a WAV on the card or
 * a tone this board makes itself, and the task below the choice does not know
 * which one it is reading. It shares nothing with the recorder but the card and
 * the lock around it: its own task, its own buffers, its own state, so a take
 * can grow while a file is being spoken.
 *
 * Where files are read from: the same voice volume. NULL means nothing can
 * be played. */
void knot_play_set_root(const char *root);

/* Probe the speaker and note the capability. 0 when a speaker answered; run
 * before `knot_init`. The task is started later by `knot_play_start_task`. */
int knot_play_prepare(void);
int knot_play_start_task(void);

/* The TTS websocket/HTTP drain. It runs on its own task so a camera or a card
 * transaction on the loop cannot stop the PCM from reaching the player. */
int knot_tts_start_task(void);

/* Drive the player from the caller's task instead of its own. Each call moves
 * at most one chunk and returns. A board that started `knot_play_start_task`
 * does not also call this: two drains of one ring would split the sentence. */
bool knot_play_pump(void);

/* Ask for a file. `rel` is either a path inside the card (`/voice/rec/...`) or
 * a bare name, which means `/voice/play/<name>`; an empty one takes the oldest
 * file waiting in `/voice/play`. Refused at once when there is no card to read
 * from, because a request into a path that cannot work is a request that would
 * only become a log line. */
bool knot_play_file(const char *rel);

/* Whether what is being asked to play is an answer. The voice module sets
 * this after it has queued the answer; a tone or a file a person asked to
 * hear leaves it off. */
void knot_play_answer(bool on);

/* True while an answer is the thing the speaker is playing. The microphone
 * stays open under it; the recorder does not make that sound a take. */
bool knot_play_answering(void);

/* Ask for a tone: `hz` for `ms`. Nothing is read from the card, so this answers
 * on a board with a speaker and no volume at all - it is how the speaker is
 * checked, and how a microphone in an empty room is given something to hear.
 * The answer is "asked", the same as a file: the task makes it a frame later. */
void knot_play_tone(unsigned hz, unsigned ms);

/* Ask for a named ringtone: one short tune the board already knows, out of the
 * same sine table a tone uses, so it needs no card and no file - it is how an
 * alarm sounds on a board whose volume is empty. The names are the five the
 * voice tool's `ring` verb takes: alarm, remind, notify, warn and call. False
 * when the name is none of them. */
bool knot_play_ring(const char *name);

/* Stop the file being spoken. The speaker drops what it holds, so this is news
 * the moment it lands rather than at the end of a buffer. */
void knot_play_stop(void);

/* A live stream instead of a file: the caller opens it at 16 kHz or 24 kHz,
 * writes mono samples at that rate as they arrive, and closes it at the end.
 * `write` accepts what the ring has room for and returns that count; the
 * caller keeps the rest. The player does not drain the ring until 400 ms
 * of audio is queued, or the caller closes it, whichever comes first.
 * That cushion is the wait from the first decoded sample to the first one
 * played. `defer` holds the speaker until `commit` instead. Later writes
 * keep filling the same ring while it plays. An empty ring while the stream
 * is still open waits; it does not end the sentence. Close lets the samples
 * already queued finish. */
bool knot_play_stream_open(uint32_t rate);
long knot_play_stream_write(const int16_t *pcm, size_t samples);
void knot_play_stream_defer(void);
void knot_play_stream_commit(void);
void knot_play_stream_close(void);

/* How many times the player wanted a sample and the ring was empty while the
 * stream was still open. The wait before the cushion is not counted. A clean
 * stream is zero. */
uint32_t knot_play_stream_underruns(void);

/* How much audio has reached the speaker, and how long it has been playing.
 * The two read together are the clock the whole path is measured against: a
 * played figure short of the wall one is an I2S slower than the rate the
 * samples were made at, which is heard as a flat voice and is not a network
 * fault. Zero before the first sample and after the stream ends. */
uint32_t knot_play_stream_played_ms(void);
uint32_t knot_play_stream_wall_ms(void);

/* Samples the player passed over because they were already stale: the budget
 * was full and the stream is played live rather than replayed. A skippy answer
 * is this number and not a fault in the speaker. Reset when a stream opens. */
uint32_t knot_play_stream_skipped(void);

/* Silence inserted to keep the DMA clock running, and the longest contiguous
 * silence run in milliseconds. Both reset when a new stream opens. */
uint32_t knot_play_stream_silence(void);
uint32_t knot_play_stream_max_gap_ms(void);
uint32_t knot_play_stream_first_underrun_ms(void);
uint32_t knot_play_stream_last_underrun_ms(void);

/* FNV-1a over real samples handed to the speaker, excluding inserted silence,
 * and the largest adjacent-sample delta including silence transitions. */
uint32_t knot_play_stream_checksum(void);
uint32_t knot_play_stream_max_delta(void);

/* Samples waiting in the ring, not yet taken by the speaker. Zero when no
 * stream is open. The speech path reads this as its water line. */
uint32_t knot_play_stream_queued(void);

/* Whether a live stream is still playing: open and taking samples, or closed
 * with samples still in the ring. A file has a path; this is the one state no
 * path names. */
bool knot_play_stream_live(void);

/* A transition the loop task should speak on the cable, as one frame and one
 * log line - the player never writes to the link from its own stack. */
void knot_play_announce(void);

#endif
