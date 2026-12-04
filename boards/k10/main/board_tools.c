#include "board_tools.h"

#include "aht20.h"

#include "knot/args.h"
#include "knot/audio.h"
#include "knot/card.h"
#include "knot/beat.h"
#include "knot/board.h"
#include "knot/board_config.h"
#include "knot/prompt.h"
#include "knot/rtos.h"
#include "knot/seeds.h"
#include "knot/knot.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/view.h"
#include "knot/vision.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_vfs_fat.h"

/* An answer is assembled by adding lines, and the room left can reach zero while
 * it is being filled: every addition is bounded, so a long reading shortens the
 * answer instead of writing past it. */
typedef struct {
    char *text;
    size_t cap;
    size_t n;
} text_t;

static void addf(text_t *t, const char *fmt, ...)
{
    size_t room = t->cap - t->n;
    va_list ap;

    if (room == 0)
        return;

    va_start(ap, fmt);
    int n = vsnprintf(t->text + t->n, room, fmt, ap);
    va_end(ap);

    if (n < 0)
        return;

    /* A line that does not fit is left out whole: an answer cut mid-number
     * reads as a different number. */
    if ((size_t)n >= room)
        return;

    t->n += (size_t)n;
}

/* The clock is the one thing a board knows that a model does not: it has an SNTP
 * fix, so it can say what day it is where the person is standing.
 *
 * The hour is the board's local hour - the same offset the agent and the
 * schedule read. With no zone set it still reads local (the board's default),
 * with a hint, so the person knows to check the zone. */
static void put_clock(text_t *t)
{
    int64_t epoch;
    char when[40];

    if (!knot_time_epoch(&epoch)) {
        addf(t, "no clock fix yet\n");
        return;
    }

    const bool known = knot_local_offset_known();

    knot_time_iso(epoch, true, knot_local_offset(), when, sizeof when);
    addf(t, "%s%s\n", when, known ? "" : " (zone not set)");
}

static knot_tool_rc_t read_clock(void)
{
    char text[72];
    text_t t = { text, sizeof text, 0 };

    put_clock(&t);
    knot_tool_emit(text, t.n);
    return KNOT_TOOL_DONE;
}

/* A journal's size in tenths of a MiB, so the answer is already divided: a bare
 * eight-digit byte count invites the reader to divide it wrong, and an order of
 * magnitude is lost that way. */
static void format_mib(uint32_t bytes, char *out, size_t cap)
{
    unsigned long long tenths = (unsigned long long)bytes * 10u / (1024u * 1024u);

    snprintf(out, cap, "%llu.%llu MiB", tenths / 10u, tenths % 10u);
}

static void put_volume(text_t *t, const char *label, uint32_t used, uint32_t total)
{
    char u[24], w[24];

    format_mib(used, u, sizeof u);
    format_mib(total, w, sizeof w);
    addf(t, "%s%s of %s writable\n", label, u, w);
}

#define GIB (1024ull * 1024ull * 1024ull)

/* The card in GiB, because that is the size a card is sold in and a tenth of a
 * MiB is not a unit anyone reads a thirty-two gigabyte card in. */
static void put_card(text_t *t)
{
    uint64_t total = 0, left = 0;

    if (!knot_sd_ready()) {
        addf(t, "card: not mounted\n");
        return;
    }

    /* Free space is a walk of the card's FAT, and the card shares its bus with
     * the panel: read under the same lock a band is presented under. */
    knot_lock();
    esp_err_t rc = esp_vfs_fat_info(knot_sd_root(), &total, &left);
    knot_unlock();

    if (rc != ESP_OK) {
        addf(t, "card: no figures\n");
        return;
    }

    addf(t, "card: %llu.%llu GiB free of %llu.%llu GiB\n",
         left / GIB, (left % GIB) * 10u / GIB, total / GIB,
         (total % GIB) * 10u / GIB);
}

/* What the board is holding: the journal it can still write, and how much of the
 * volume is left. A person can then be told why memory stops at some point.
 *
 * The card is the other half of that answer. A board that draws and speaks still
 * stops when a recording fills the card, and "the journal is fine" says nothing
 * about the medium the voice and the answers are written to. */
/* The card, asked for on demand: mount it now and say what the attempt answered.
 * A board mounts once at boot, so a card put in afterwards is invisible until a
 * reset; this is the verb that makes it visible, and the sentence it returns is
 * the difference between "no card" and "a card this board cannot read". */
static knot_tool_rc_t read_card(const char *args, size_t len)
{
    static uint8_t sector[512];
    char q[12] = "";
    char text[192];
    text_t t = { text, sizeof text, 0 };

    (void)knot_arg_text(args, len, "q", q, sizeof q);

    if (strcmp(q, "hold") == 0) {
        /* The medium as a block device: what a USB drive borrows. */
        if (knot_sd_hold())
            addf(&t, "card: held, %u kHz, %u sectors of %u B\n",
                 knot_sd_khz(), knot_sd_sectors(), knot_sd_sector_size());
        else
            addf(&t, "card: not held (%s)\n", knot_sd_note());

        knot_tool_emit(text, t.n);
        return KNOT_TOOL_DONE;
    }

    if (strcmp(q, "release") == 0) {
        knot_sd_release();
        addf(&t, "card: released\n");
        knot_tool_emit(text, t.n);
        return KNOT_TOOL_DONE;
    }

    if (strcmp(q, "sector") == 0) {
        /* One sector through the block interface, so a held card is proven to
         * carry bytes rather than to exist. An MBR or a FAT boot sector both end
         * in 0x55 0xAA; anything else is a medium this board does not read. */
        if (knot_sd_read(0, sector, 1) != 1)
            addf(&t, "card: sector 0 unreadable (%s)\n", knot_sd_note());
        else
            addf(&t, "card: sector 0 ends %02x %02x\n",
                 sector[510], sector[511]);

        knot_tool_emit(text, t.n);
        return KNOT_TOOL_DONE;
    }

    if (knot_sd_mount())
        addf(&t, "card: mounted at %s, %u kHz\n", knot_sd_root(),
             knot_sd_khz());
    else
        addf(&t, "card: %s\n", knot_sd_note());

    knot_tool_emit(text, t.n);
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t read_storage(void)
{
    char text[192];
    text_t t = { text, sizeof text, 0 };
    knot_store_t *flash = knot_store_open();
    uint32_t used = 0, total = 0;

    if (flash && knot_store_stats(flash, &used, &total) == 0)
        put_volume(&t, "flash: journal ", used, total);
    else
        addf(&t, "flash: no journal\n");

    put_card(&t);

    knot_tool_emit(text, t.n);
    return KNOT_TOOL_DONE;
}

/* What the board has left. Every number here is measured at call time, because
 * the number is the answer: a cached one would describe a board that no longer
 * exists. "Minimum" is the low-water mark since boot, which is the number that
 * says whether a turn has ever come close to failing. */
static knot_tool_rc_t read_resources(void)
{
    char text[256];
    text_t t = { text, sizeof text, 0 };
    multi_heap_info_t internal;

    heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL);

    /* The loop's own stack, and this tool runs on it: if the reading is small,
     * this is the task that would have overflowed while assembling a prompt.
     * Bytes rather than KB for the same reason `ram.status` reports bytes - the
     * floor is 2 KB of 8, and a rounded figure cannot say how near that is. */
    uint32_t stack_b = (uint32_t)uxTaskGetStackHighWaterMark(NULL)
                       * sizeof(StackType_t);

    addf(&t, "heap %u B free, %u B largest, %u B low\n",
         (unsigned)esp_get_free_heap_size(),
         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
         (unsigned)esp_get_minimum_free_heap_size());
    addf(&t, "internal %u B free, %u B largest, %u allocs\n",
         (unsigned)internal.total_free_bytes,
         (unsigned)internal.largest_free_block,
         (unsigned)internal.allocated_blocks);
    addf(&t, "loop stack %u B left\n", (unsigned)stack_b);
    addf(&t, "uptime %u min\n", (unsigned)(knot_time_mono_ms() / 60000u));
    addf(&t, "boot %s\n", knot_board_reset_text());

    knot_tool_emit(text, t.n);
    return KNOT_TOOL_DONE;
}

/* The board's place is the owner's city: the one location a person wrote down,
 * and there is no network lookup to second-guess it. Empty is "unknown". */
static void put_place(text_t *t)
{
    const char *city = knot_settings_owner_city();

    if (city && city[0])
        addf(t, "place %s\n", city);
    else
        addf(t, "place unknown\n");
}

/* Either half of the voice path, when this build has one. A build without a
 * microphone prints nothing: "mic off" on a board that cannot hear invites a call
 * that cannot work. */
static void put_voice(text_t *t)
{
    knot_mic_view_t mic;
    knot_play_view_t play;

    if (knot_mic_view(&mic)) {
        switch (mic.state) {
        case KNOT_MIC_RECORDING:
            addf(t, "mic recording %u.%u s, level %d dBFS\n",
                 (unsigned)(mic.take_ms / 1000u),
                 (unsigned)((mic.take_ms % 1000u) / 100u), (int)mic.level_db);
            break;
        case KNOT_MIC_LISTENING:
            addf(t, "mic listening\n");
            break;
        default:
            addf(t, "mic off\n");
            break;
        }
    }

    if (knot_play_view(&play)) {
        if (play.state == KNOT_PLAY_PLAYING)
            addf(t, "speaker playing\n");
        else
            addf(t, "speaker idle, %u played\n", (unsigned)play.plays);
    }
}

/* Static identity: the first line of the environment block, which is the board's
 * own seed. The prompt and this answer are one set of bytes, so they cannot
 * drift apart; there is no second copy of the sentence to keep in step. */
static knot_tool_rc_t read_profile(void)
{
    const char *env = knot_embed_env();
    size_t len = knot_embed_env_len();
    const char *end = memchr(env, '\n', len);

    if (end)
        len = (size_t)(end - env);

    knot_tool_emit(env, len);
    knot_tool_emit("\n", 1);

    /* The board's own facts, on demand: pins, the sound path, the camera and
     * what each op does. They used to fill the prompt every turn; a question
     * about the hardware pays one call instead. */
    static const char FACTS[] =
        "panel 240x320 portrait, USB-C at the top; backlight on XL9535 P00; "
        "two keys on the expander: A is the ear key (a press opens or closes "
        "the page's voice input; on the meeting page it starts or resumes a "
        "take and pauses an open one; a double press takes a photo on the "
        "agent page), B is the page key (a short press controls the page, a "
        "long press stops it)\n"
        "sound ES7243E mic ADC and NS4168 amplifier on one I2S; the amplifier "
        "has no software mute, so the board speaks or listens\n"
        "camera GC2145, 2 MP, 80 degrees, above the panel; `look` takes a QVGA "
        "photo to the TF card under photos/ and classifies it; `vision on|off` "
        "is the switch\n"
        "`photos q=<words>` searches the card's photographs by their "
        "description and answers the path\n"
        "card TF on SPI3 beside the font chip, mounted at /sdcard, no "
        "card-detect line\n"
        "ops profile, clock, state, storage, card, resources, sensor, photos, "
        "recall, reload or seal\n";

    knot_tool_emit(FACTS, sizeof FACTS - 1u);
    return KNOT_TOOL_DONE;
}

/* How the board stands this moment: the build it is running, then the time, the
 * place, the face and the voice path in one answer, because a question about the
 * board rarely turns on only one of them and each separate op costs another round
 * trip on a link a person is waiting behind.
 *
 * The version comes first because it is the one reading that explains the others:
 * "is this the build I just flashed" is asked before anything else when the
 * answer to a question looks wrong. */
static knot_tool_rc_t read_state(void)
{
    char text[384];
    char showing[64];
    text_t t = { text, sizeof text, 0 };

    addf(&t, "version %s\n", esp_app_get_description()->version);

    put_clock(&t);
    put_place(&t);

    /* One line for what the glass is doing, the same line `screen mode` answers
     * with: a face, and whether a picture is waiting behind it. Two facts on two
     * lines is a reader combining readings, and that is how a picture covering
     * the panel went unmentioned. */
    knot_view_describe(showing, sizeof showing);
    addf(&t, "panel %s\n", showing);
    addf(&t, "cell %d\n", knot_view_scale());
    put_voice(&t);

    knot_tool_emit(text, t.n);
    return KNOT_TOOL_DONE;
}

/* The op names as the model reads them: one word per reading it can ask for. */
#define BOARD_OPS "profile, clock, state, storage, card, resources, sensor, recall, photos, reload or seal"

/* A refusal is words before it is a failure: a failed call that says nothing
 * reads as success to a model. The names a caller may say are short, so one
 * bounded buffer covers every refusal this row has. */
static knot_tool_rc_t refuse(const char *fmt, ...)
{
    char text[96];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);

    if (n > 0)
        knot_tool_emit(text, (size_t)n < sizeof text ? (size_t)n : sizeof text - 1);
    return KNOT_TOOL_FAILED;
}

/* What a question of the model's own named. The prompt's lookup can only search
 * with the words the person typed, so a question that says "that thing" searches
 * for nothing; the model knows what it meant and this is how it says so. The
 * turns come back as text because the model reads them, not the prompt. */
/* The K10's AHT20: one reading, both numbers, because a question about the
 * room asks for both and a second round trip on a cable a person is waiting
 * behind buys nothing. */
static knot_tool_rc_t read_sensor(void)
{
    char text[96];
    float c = 0.0f, h = 0.0f;

    if (aht20_read(&c, &h) != 0)
        return refuse("sensor: no answer from the AHT20\n");

    int n = snprintf(text, sizeof text, "temperature %.1f C\nhumidity %.1f %%\n",
                     (double)c, (double)h);

    if (n > 0)
        knot_tool_emit(text, (size_t)n < sizeof text ? (size_t)n : sizeof text - 1);
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t read_recall(const char *json, size_t len)
{
    char q[96];
    char text[KNOT_RESULT_MAX];
    size_t got;

    switch (knot_arg_text(json, len, "q", q, sizeof q)) {
    case KNOT_ARG_ABSENT:
        return refuse("recall needs q: the words to look for\n");
    case KNOT_ARG_LONG:
        return refuse("q is over %u bytes; say the words that matter\n",
                      (unsigned)sizeof q - 1);
    case KNOT_ARG_OK:
        break;
    }

    got = knot_memory_recall(q, strlen(q), text, sizeof text, KNOT_HITS_MAX,
                             knot_settings_mem_scan(), KNOT_MEM_MS_RECALL);

    /* An empty answer and a refusal are different facts: one says the journal
     * holds nothing under those words, the other that the call was wrong. */
    if (got == 0) {
        static const char none[] = "nothing under those words\n";

        knot_tool_emit(none, sizeof none - 1);
        return KNOT_TOOL_DONE;
    }

    knot_tool_emit(text, got);
    return KNOT_TOOL_DONE;
}

/* The photographs on the card, by what the board said about them. This is the
 * other half of the photo key: the picture is a row in the conversation while
 * the person is there, and this is how a later turn finds the original file -
 * the description the vision model gave it, and the path a tool can open. */
static knot_tool_rc_t read_photos(const char *json, size_t len)
{
    char q[96] = "";
    char text[KNOT_RESULT_MAX];

    switch (knot_arg_text(json, len, "q", q, sizeof q)) {
    case KNOT_ARG_LONG:
        return refuse("q is over %u bytes; say the words that matter\n",
                      (unsigned)sizeof q - 1);
    case KNOT_ARG_ABSENT:
    case KNOT_ARG_OK:
        break;
    }

    size_t got = knot_vision_photo_find(q[0] ? q : NULL, text, sizeof text);

    if (got == (size_t)-1)
        return refuse("photos: no TF card; the photographs are on the card\n");

    if (got == 0) {
        static const char none[] = "no photographs under those words\n";

        knot_tool_emit(none, sizeof none - 1u);
        return KNOT_TOOL_DONE;
    }

    knot_tool_emit(text, got);
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t read_reload(void)
{
    char text[96];
    int n;

    /* The three derived parts are written when what they should say changes, so a
     * skill added this turn is not in the message until something settles them
     * again. This is that settle: the next round is assembled from what the
     * volume holds now. */
    (void)knot_parts_settle();
    (void)knot_prompt_audit();

    n = knot_prompt_status_format(text, sizeof text);
    if (n > 0 && (size_t)n < sizeof text)
        text[n++] = '\n';
    if (n > 0)
        knot_tool_emit(text, (size_t)n < sizeof text ? (size_t)n : sizeof text - 1);

    /* The schedule is read at boot, so an edit to `/beat/schedule.txt` would
     * otherwise wait for a reset while the caller believed it had taken. This is
     * the same reload, extended to the one file whose reader runs by itself. */
    int rows = knot_beat_reload();

    if (rows < 0) {
        static const char running[] = "beat: a row is running; reload when idle\n";

        knot_tool_emit(running, sizeof running - 1u);
        return KNOT_TOOL_DONE;
    }

    n = snprintf(text, sizeof text, "beat: %d row%s scheduled\n", rows,
                 rows == 1 ? "" : "s");
    if (n > 0 && (size_t)n < sizeof text)
        knot_tool_emit(text, (size_t)n);

    /* A row the read refused is the difference between "nothing is scheduled"
     * and "what you wrote was not a row", and the caller cannot tell them apart
     * from a count. */
    const char *refused = knot_beat_refused();

    if (refused[0] != '\0') {
        n = snprintf(text, sizeof text, "beat: %s\n", refused);
        if (n > 0 && (size_t)n < sizeof text)
            knot_tool_emit(text, (size_t)n);
    }
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t board_start(const knot_args_t *args, void *ctx)
{
    char op[16] = "";
    const char *json = args ? args->json : NULL;
    size_t len = args ? args->len : 0;

    (void)ctx;

    switch (knot_arg_text(json, len, "op", op, sizeof op)) {
    case KNOT_ARG_ABSENT:
        return refuse("no op: say " BOARD_OPS "\n");
    case KNOT_ARG_LONG:
        return refuse("no op is called that: say " BOARD_OPS "\n");
    case KNOT_ARG_OK:
        break;
    }

    if (strcmp(op, "profile") == 0)
        return read_profile();
    if (strcmp(op, "clock") == 0)
        return read_clock();
    if (strcmp(op, "state") == 0)
        return read_state();
    if (strcmp(op, "storage") == 0)
        return read_storage();
    if (strcmp(op, "card") == 0)
        return read_card(json, len);
    if (strcmp(op, "resources") == 0)
        return read_resources();
    if (strcmp(op, "sensor") == 0)
        return read_sensor();
    if (strcmp(op, "recall") == 0)
        return read_recall(json, len);
    if (strcmp(op, "photos") == 0)
        return read_photos(json, len);
    if (strcmp(op, "reload") == 0)
        return read_reload();
    if (strcmp(op, "seal") == 0) {
        /* Not sealed inside the call: a tool runs inside a turn, and the
         * boundary belongs after the answer this call is part of. What the model
         * is told is what will happen, not what has. */
        if (!knot_seal_after_turn())
            return refuse("this band will not be sealed: the last seal failed, "
                          "or nothing is being answered\n");

        static const char asked[] =
            "this band will be sealed after this answer\n";

        knot_tool_emit(asked, sizeof asked - 1);
        return KNOT_TOOL_DONE;
    }

    return refuse("no op '%s': say " BOARD_OPS "\n", op);
}

static const knot_tool_t TOOLS[] = {
    {
        .name = "board",
        /* The row is paid on every request, so the summary names the ops and
         * nothing else: what each one answers is in the board's prompt, which
         * is paid once as a cached preface rather than beside every schema. */
        .summary = "This device: profile, clock, state, storage, card, "
                   "resources, sensor, recall, photos, reload "
                   "or seal.",
        .schema = "{\"type\":\"object\",\"properties\":{\"op\":{\"type\":\"string\","
                  "\"enum\":[\"profile\",\"clock\",\"state\",\"storage\","
                  "\"card\",\"resources\",\"sensor\",\"recall\",\"photos\","
                  "\"reload\",\"seal\"]},"
                  "\"q\":{\"type\":\"string\"},"
                  "\"path\":{\"type\":\"string\"}},"
                  "\"required\":[\"op\"]}",
        .start = board_start,
    },
};

const knot_tool_t *knot_board_tools(size_t *count)
{
    if (count)
        *count = sizeof TOOLS / sizeof TOOLS[0];
    return TOOLS;
}
