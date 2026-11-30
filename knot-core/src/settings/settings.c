#include "knot/settings.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/knot.h"
#include "knot/net.h"
#include "knot/prompt.h"
#include "schema.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The greeting the agent says when the board comes up. It is the agent's own
 * sentence, not the boot picture's tagline, and the first question clears it. */

#include <stdio.h>
#include <string.h>

/* The vendor default is a starting point, not a preference: an OpenAI-compatible
 * endpoint and a non-reasoning model answer in one round trip, which is what a
 * board waiting on a 200 ms network wants. */
#define DEFAULT_LLM_BASE "https://api.deepseek.com/chat/completions"
#define DEFAULT_MODEL    "deepseek-flash"

/* The XKnot /v1/tools facade. Both speech directions derive their URL from this
 * one base and carry the one provisioned Bearer key; the wire formats are PCM in
 * both directions. A base is a scheme, a host and a port - no path - so the
 * derived rows below are the one place a capability's path is spelled. */
#define DEFAULT_TOOLS_BASE "https://llmworld.net"
#define DEFAULT_TTS_VOICE  "vivian"

/* The mailbox the board ships pointed at: llmworld.net's AgentMail endpoints.
 * SMTP submission on 587 (STARTTLS) and IMAP on 993, both on the one host the
 * integration guide names. A board needs only its account and key to send. */
#define DEFAULT_AGENTMAIL_HOST      "mail.llmworld.net"
#define DEFAULT_AGENTMAIL_IMAP_HOST "mail.llmworld.net"

/* The paths the speech rows hang off the tools base. The ASR one switches the
 * scheme to ws/wss, because a realtime transcription session is a socket, not a
 * request. */
#define TOOLS_TTS_PATH "/v1/tools/tts"
#define TOOLS_ASR_PATH "/v1/tools/asr?format=pcm&rate=16000"

/* `Bearer ` and the key, and the terminator. */
#define AUTH_CAP (KNOT_KEY_MAX + sizeof "Bearer ")

typedef enum {
    K_TEXT,      /* text that must not be empty */
    K_OPT_TEXT,  /* text that may be empty: empty is the honest "not set" */
    K_SECRET,
    K_URL,       /* a URL that must be present */
    K_BASE,      /* a scheme, host and port: what the tools rows hang off */
    K_LEVEL,
    K_OFFSET,    /* empty, or a zone offset the clock arithmetic can use */
    K_BYTES,     /* empty, or a byte count the window budget will honour */
    K_MINUTES,   /* minutes of silence that close a session, one decimal */
    K_HITS,      /* retrieved turns one prompt may carry */
    K_SCAN,      /* index entries one lookup may read */
    K_ROUNDS,    /* tool rounds one turn may take */
    K_WAIT,      /* seconds the wire waits for a model's first byte */
    K_CODEC,     /* pcm: the only body the speech socket speaks */
    K_SWITCH,    /* one word from a closed list: what may be turned on or off */
    K_PERCENT,   /* a percentage the speaker's gain reads: 0..100 */
    K_PORT       /* a TCP port: digits, from one to 65535 */
} kind_t;

static struct {
    char ssid[KNOT_SSID_MAX + 1];
    char pass[KNOT_PASS_MAX + 1];
    char url[KNOT_URL_MAX + 1];
    char model[KNOT_MODEL_MAX + 1];
    char key[KNOT_KEY_MAX + 1];
    char auth[AUTH_CAP];
    char level[KNOT_LEVEL_MAX + 1];
    char utc_offset[KNOT_OFFSET_MAX + 1];
    char budget[KNOT_BYTES_MAX + 1];
    char idle[KNOT_MINUTES_MAX + 1];
    char hits[KNOT_HITS_DIGITS + 1];
    char scan[KNOT_SCAN_DIGITS + 1];
    char rounds[KNOT_ROUNDS_DIGITS + 1];
    char wait[KNOT_WAIT_DIGITS + 1];
    char skill_author[KNOT_SWITCH_MAX + 1];
    char tools_base[KNOT_URL_MAX + 1];
    char tools_key[KNOT_KEY_MAX + 1];
    char tts_auth[AUTH_CAP];
    char tts_url[KNOT_URL_MAX + 1];
    char tts_voice[KNOT_VOICE_MAX + 1];
    char tts_enable[KNOT_SWITCH_MAX + 1];
    char tts_speak[KNOT_SWITCH_MAX + 1];
    char tts_save[KNOT_SWITCH_MAX + 1];
    char tts_agc[KNOT_SWITCH_MAX + 1];
    char tts_format[KNOT_CODEC_MAX + 1];
    char volume[KNOT_VOLUME_DIGITS + 1];
    char asr_auth[AUTH_CAP];
    char asr_url[KNOT_URL_MAX + 1];
    char asr_format[KNOT_CODEC_MAX + 1];
    char asr_enable[KNOT_SWITCH_MAX + 1];
    char asr_on[KNOT_SWITCH_MAX + 1];
    char owner_name[KNOT_OWNER_NAME_MAX + 1];
    char owner_email[KNOT_OWNER_EMAIL_MAX + 1];
    char owner_city[KNOT_OWNER_CITY_MAX + 1];
    char owner_lang[KNOT_LANG_MAX + 1];
    char owner_note[KNOT_OWNER_NOTE_MAX + 1];
    char agentmail_host[KNOT_AGENTMAIL_HOST_MAX + 1];
    char agentmail_port[KNOT_AGENTMAIL_PORT_MAX + 1];
    char agentmail_imap_host[KNOT_AGENTMAIL_HOST_MAX + 1];
    char agentmail_user[KNOT_AGENTMAIL_USER_MAX + 1];
    char agentmail_pass[KNOT_AGENTMAIL_PASS_MAX + 1];
#if KNOT_CAMERA
    /* A build without the camera does not carry this switch: a board that
     * cannot look has no use for it. The key is unknown there, which is the
     * honest answer rather than a row that stores a value nothing reads. The
     * switch is a build shape (`KNOT_CAMERA`), not a board name. */
    char vision_on[KNOT_SWITCH_MAX + 1];
#endif
} g_v KNOT_EXT_RAM_BSS;

/* The offset as the clock arithmetic wants it: parsed once per write, so a turn
 * never reads a string, and a value that could not be parsed stops governing
 * the clock the moment it is replaced. */
static struct {
    bool set;
    int minutes;
} g_off;

/* KNOT_LOG_ERROR is first, so the index of a name is the level it stands for. */
static const char *const LEVELS[] = { "error", "warn", "info", "debug" };
#define LEVEL_COUNT ((int)(sizeof LEVELS / sizeof LEVELS[0]))

/* A switch is a word, not a number: `1` invites a reader that guesses at which
 * way round it goes, and one guessed wrong turns a guard into a permission. */
static const char *const SWITCHES[] = { "off", "on" };
#define SWITCH_COUNT ((int)(sizeof SWITCHES / sizeof SWITCHES[0]))

static const char *const CODECS[] = { "pcm" };
#define CODEC_COUNT ((int)(sizeof CODECS / sizeof CODECS[0]))

typedef struct {
    const char *key;
    kind_t kind;
    size_t max;
    const char *def;
    char *slot;
} entry_t;

/* One table. A key exists here or it does not exist, and the bounds are the
 * bounds the value is held to both when written and when read back at boot.
 * Every row has a slot, because a row is a value that is stored. */
static const entry_t TABLE[] = {
    { "wifi.ssid",        K_TEXT,     KNOT_SSID_MAX,          "",              g_v.ssid },
    { "wifi.pass",        K_SECRET,   KNOT_PASS_MAX,          "",              g_v.pass },
    { "llm.base",         K_URL,      KNOT_URL_MAX,           DEFAULT_LLM_BASE, g_v.url },
    { "llm.model",        K_TEXT,     KNOT_MODEL_MAX,         DEFAULT_MODEL,   g_v.model },
    { "llm.key",          K_SECRET,   KNOT_KEY_MAX,           "",              g_v.key },
    { "agent.budget",     K_BYTES,    KNOT_BYTES_MAX,         "",              g_v.budget },
    /* The factory takes the whole cap: a board nobody provisioned works as hard
     * as the shape allows. `the_round_cap_is_a_setting` holds the two together,
     * so widening the cap without this row is a failing test, not a quiet
     * default of fewer rounds than the board allows. */
    { "agent.rounds",     K_ROUNDS,   KNOT_ROUNDS_DIGITS,     "16",            g_v.rounds },
    /* The default is the shipped patience, and the bounds are the same pair the
     * turn's own deadline is built from: a wait at the top of its range still
     * leaves the turn a tool step to end in. */
    { "llm.wait",         K_WAIT,     KNOT_WAIT_DIGITS,       "240",           g_v.wait },
    /* A turn that answers without reading is a turn describing a glass it last
     * saw: measured over a tool-coverage bank, `auto` answered ten to twelve of
     * eighteen questions from memory, and a few of those said the board had drawn
     * or deleted something it never touched. `required` costs one more request on
     * a turn that would have called nothing and is what the board ships with; a
     * conversation that wants the extra round trip back says `auto`. */
    /* The voice that reads the answer, its PCM format, voice_id and language.
     * The endpoint and key are the tools account's, derived from tools.base /
     * tools.key rather than stored twice. */
    /* The capability switch, not a behaviour of one page: off means this board
     * has no speech synthesis at all - no answer is read, no call queues a
     * block, and every caller is told the reason. A service the deployment does
     * not provide is a board that answers in text, never one that tries and
     * fails. It is independent of asr.enable: a board may hear without
     * speaking, or speak without hearing. */
    { "tts.enable",       K_SWITCH,   KNOT_SWITCH_MAX,        "on",            g_v.tts_enable },
    { "voice.speak",      K_SWITCH,   KNOT_SWITCH_MAX,        "on",            g_v.tts_speak },
    { "voice.save",       K_SWITCH,   KNOT_SWITCH_MAX,        "off",           g_v.tts_save },
    /* The microphone's automatic gain. Off is the factory: the samples leave
     * the front-end untouched. On climbs toward "floor + boost" while speech is
     * held and eases back to unity while quiet. */
    { "voice.agc",        K_SWITCH,   KNOT_SWITCH_MAX,        "off",           g_v.tts_agc },
    /* The speaker's own level, software digital gain: 0 mutes, 100 is unity.
     * The amplifier's gain is fixed at the schematic, so this is the one knob
     * the board has, and it scales the samples rather than the device. */
    { "voice.volume",     K_PERCENT,  KNOT_VOLUME_DIGITS,     "100",           g_v.volume },
    { "voice.format",     K_CODEC,    KNOT_CODEC_MAX,         "pcm",           g_v.tts_format },
    { "voice.voice",      K_TEXT,     KNOT_VOICE_MAX,         DEFAULT_TTS_VOICE, g_v.tts_voice },
    /* The XKnot /v1/tools account: one base and one key serve both speech
     * directions. The derived rows (the speech URLs and Bearer headers in RAM)
     * hang the capability paths off this base; a person writes one pair, not
     * four rows. */
    { "tools.base",       K_BASE,     KNOT_URL_MAX,           DEFAULT_TOOLS_BASE, g_v.tools_base },
    { "tools.key",        K_SECRET,   KNOT_KEY_MAX,           "",              g_v.tools_key },
    /* Whether this board has speech recognition at all. Off is a board a
     * deployment without the service runs: the microphone never opens for a
     * take, no session is opened for a file, a meeting, a translation or a
     * tool, and the pages that are speech first say why. It is independent of
     * tts.enable. */
    { "asr.enable",       K_SWITCH,   KNOT_SWITCH_MAX,        "on",            g_v.asr_enable },
    /* A finished take becomes a question only when this switch is on, and only
     * while asr.enable is on: this is the always-listening policy, not the
     * service. */
    { "asr.on",           K_SWITCH,   KNOT_SWITCH_MAX,        "off",           g_v.asr_on },
    { "asr.format",       K_CODEC,    KNOT_CODEC_MAX,         "pcm",           g_v.asr_format },
    /* The person this board belongs to. Empty is the honest "not set": a board
     * nobody told still answers as it always did. These are the person's own
     * facts, read only into the prompt; the model never writes them - it asks. */
    { "owner.name",       K_OPT_TEXT, KNOT_OWNER_NAME_MAX,    "",                   g_v.owner_name },
    { "owner.email",      K_OPT_TEXT, KNOT_OWNER_EMAIL_MAX,   "",                   g_v.owner_email },
    { "owner.city",       K_OPT_TEXT, KNOT_OWNER_CITY_MAX,    "",                   g_v.owner_city },
    { "owner.lang",       K_OPT_TEXT, KNOT_LANG_MAX,          "",                   g_v.owner_lang },
    { "owner.note",       K_OPT_TEXT, KNOT_OWNER_NOTE_MAX,    "",                   g_v.owner_note },
#if KNOT_CAMERA
    /* The camera. The switch is the person's, not the model's: off is a board
     * that still has the row but refuses every look with the reason, and on is
     * the board a camera build ships as. Where the picture is described is the
     * llm account - its base, model and key - never a separate vision row. */
    { "vision.on",        K_SWITCH,   KNOT_SWITCH_MAX,        "on",            g_v.vision_on },
#endif
    /* The mailbox the board speaks for, as the AgentMail standard spells it:
     * one host per protocol, the account (an inbox address) and its key. The
     * hosts ship pointed at llmworld.net, but a board with no account is still
     * a board that cannot send - that is a refusal at the call, not a default
     * that looks configured. The password is a secret like any other key. */
    { "agentmail.host",  K_TEXT,     KNOT_AGENTMAIL_HOST_MAX, DEFAULT_AGENTMAIL_HOST,      g_v.agentmail_host },
    { "agentmail.port",  K_PORT,     KNOT_AGENTMAIL_PORT_MAX, "587",                      g_v.agentmail_port },
    { "agentmail.imap",  K_TEXT,     KNOT_AGENTMAIL_HOST_MAX, DEFAULT_AGENTMAIL_IMAP_HOST, g_v.agentmail_imap_host },
    { "agentmail.user",  K_TEXT,     KNOT_AGENTMAIL_USER_MAX, "",                         g_v.agentmail_user },
    { "agentmail.pass",  K_SECRET,   KNOT_AGENTMAIL_PASS_MAX, "",                         g_v.agentmail_pass },
    { "skill.author",     K_SWITCH,   KNOT_SWITCH_MAX,        "on",            g_v.skill_author },
    { "session.idle",     K_MINUTES,  KNOT_MINUTES_MAX,       "10",            g_v.idle },
    { "memory.hits",      K_HITS,     KNOT_HITS_DIGITS,       "4",             g_v.hits },
    { "memory.scan",      K_SCAN,     KNOT_SCAN_DIGITS,       "8192",          g_v.scan },
    { "time.utc_offset",  K_OFFSET,   KNOT_OFFSET_MAX,        "",              g_v.utc_offset },
    { "log.level",        K_LEVEL,    KNOT_LEVEL_MAX,         "warn",          g_v.level },
};

/* The names the board answers. They are not in the table above because a reading
 * is not a value: there is nothing to store, nothing to reset, and nothing a
 * write could change. One list, so a name is never half-known - the cable can say
 * "exists, but this build cannot serve it" instead of "no such setting".
 *
 * `clock.now` is the only one the core computes; the rest belong to the platform,
 * which the console asks through the hook the app supplies. */
static const struct {
    const char *key;
    knot_reading_t src;
} READINGS[] = {
    { "wifi.status",  KNOT_READING_BOARD },
    { "wifi.saved",   KNOT_READING_BOARD },
    { "wifi.scan",    KNOT_READING_BOARD },
    { "wifi.ping",    KNOT_READING_BOARD },
    { "clock.status", KNOT_READING_BOARD },
    { "settings.status", KNOT_READING_CORE },
    { "clock.now",    KNOT_READING_CORE },
    { "ram.status",   KNOT_READING_BOARD },
    { "agent.window", KNOT_READING_BOARD },
    { "memory.seen",  KNOT_READING_BOARD },
    { "memory.seed",  KNOT_READING_BOARD },
    { "memory.journal", KNOT_READING_BOARD },
    { "memory.cycle", KNOT_READING_BOARD },
    { "skill.rescan", KNOT_READING_BOARD },
    { "prompt.rescan", KNOT_READING_BOARD },
    { "card.init", KNOT_READING_BOARD },
};

static const knot_kv_t *g_kv;

/* Set when the medium holds a schema this build does not know. Every value is
 * then a guess, so none of them is read and none of them is written. */
static bool g_foreign;

static const entry_t *find(const char *key)
{
    if (!key || !key[0])
        return NULL;

    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        if (strcmp(TABLE[i].key, key) == 0)
            return &TABLE[i];
    }
    return NULL;
}

knot_reading_t knot_settings_reading(const char *key)
{
    if (!key || !key[0])
        return KNOT_READING_NONE;

    for (size_t i = 0; i < sizeof READINGS / sizeof READINGS[0]; i++) {
        if (strcmp(READINGS[i].key, key) == 0)
            return READINGS[i].src;
    }
    return KNOT_READING_NONE;
}

/* A name that is not in the table is either a reading - it exists and cannot be
 * written - or nothing at all. The difference is what a person at the cable needs
 * to hear: "read-only" says look elsewhere, "unknown" says you misspelled it. */
static int unknown_key(const char *key)
{
    return knot_settings_reading(key) != KNOT_READING_NONE ? KNOT_SET_READONLY
                                                           : KNOT_SET_UNKNOWN;
}

static size_t length(const char *s)
{
    return s ? strlen(s) : 0;
}

/* Digits only, no sign, bounded: a stamp this build cannot parse is a stamp it
 * cannot compare, and guessing would defeat the point of having one. */
static bool parse_version(const char *s, unsigned *out)
{
    unsigned v = 0;

    if (!s[0])
        return false;

    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9' || v > 99999u)
            return false;
        v = v * 10u + (unsigned)(*p - '0');
    }

    *out = v;
    return true;
}

/* Read before any value, because a schema this build does not know makes every
 * value below it a guess. The case that matters is a board rolled back after an
 * upgrade: it cannot interpret what the newer firmware wrote, and refusing is
 * the only honest answer. */
static void load_schema(void)
{
    char stamp[8];
    unsigned stored;

    if (!g_kv)
        return;

    int n = g_kv->get(KNOT_SETTINGS_SCHEMA_KEY, stamp, sizeof stamp);

    if (n <= 0)
        return;                     /* nothing has ever been written */

    if (!parse_version(stamp, &stored)) {
        /* A stamp nobody can read is treated as foreign, not as absent: the
         * medium disagreed with itself, and the values under it are suspect. */
        g_foreign = true;
        knot_log(KNOT_LOG_ERROR, "settings: schema stamp unreadable: nothing trusted");
        return;
    }

    if (stored > KNOT_SETTINGS_SCHEMA) {
        g_foreign = true;
        knot_log(KNOT_LOG_ERROR,
                 "settings: schema %u is newer than %u: nothing trusted, reset to recover",
                 stored, (unsigned)KNOT_SETTINGS_SCHEMA);
    }
}

/* Written the first time anything else is, so a factory board carries no stamp
 * and a boot that changes nothing writes nothing at all. */
static void ensure_stamp(void)
{
    char stamp[8];

    if (!g_kv || g_foreign)
        return;

    if (g_kv->get(KNOT_SETTINGS_SCHEMA_KEY, stamp, sizeof stamp) > 0)
        return;

    snprintf(stamp, sizeof stamp, "%u", (unsigned)KNOT_SETTINGS_SCHEMA);

    if (g_kv->set(KNOT_SETTINGS_SCHEMA_KEY, stamp) < 0)
        knot_log(KNOT_LOG_WARN, "settings: schema stamp not written");
}

/* A URL is accepted here only if a transport can carry it: the host and the
 * path have the widths `net.h` names, and a setting that could never become a
 * request is refused at the door instead of failing at 3 a.m. The port number is
 * parsed here for the same reason - the transport refuses a zero one. `ws` and
 * `wss` are here for the realtime speech socket; the address is the same shape,
 * only the scheme and the socket differ. */
static bool url_ok(const char *v)
{
    const char *rest;

    if (strncmp(v, "https://", 8) == 0)
        rest = v + 8;
    else if (strncmp(v, "wss://", 6) == 0)
        rest = v + 6;
    else if (strncmp(v, "http://", 7) == 0)
        rest = v + 7;
    else if (strncmp(v, "ws://", 5) == 0)
        rest = v + 5;
    else
        return false;

    size_t host = strcspn(rest, ":/");
    if (host == 0 || host > KNOT_NET_URL_HOST_MAX)
        return false;

    if (strchr(rest, '#'))
        return false;               /* a fragment is never sent */

    rest += host;

    if (*rest == ':') {
        unsigned port = 0;

        rest++;
        while (*rest >= '0' && *rest <= '9')
            port = port * 10u + (unsigned)(*rest++ - '0');
        /* A TCP port is sixteen bits: anything wider is a typo that would
         * otherwise reach the endpoint as a different number. */
        if (port == 0 || port > KNOT_NET_URL_PORT_MAX)
            return false;
    }

    /* An empty path becomes `/`, which is what the transport writes. A path that
     * is there has to begin with a slash: the transport copies it into the
     * request line unread, so `host:80abc` would become `POST abc HTTP/1.1`. */
    if (*rest && *rest != '/')
        return false;

    size_t path = *rest ? strlen(rest) : 1u;

    return path <= KNOT_NET_URL_PATH_MAX;
}

/* A tools base is a scheme, a host and a port - no path. The speech rows hang
 * their own paths off it, so a base that already carries one would produce a
 * URL with the path twice. `http` and `https` only: the realtime ASR row
 * switches the scheme to ws/wss itself, so a ws base is refused rather than
 * guessed at. */
static bool base_ok(const char *v)
{
    const char *rest;

    if (strncmp(v, "https://", 8) == 0)
        rest = v + 8;
    else if (strncmp(v, "http://", 7) == 0)
        rest = v + 7;
    else
        return false;

    size_t host = strcspn(rest, ":/");
    if (host == 0 || host > KNOT_NET_URL_HOST_MAX)
        return false;

    if (strchr(rest, '#'))
        return false;               /* a fragment is never sent */

    rest += host;

    if (*rest == ':') {
        unsigned port = 0;

        rest++;
        while (*rest >= '0' && *rest <= '9')
            port = port * 10u + (unsigned)(*rest++ - '0');
        if (port == 0 || port > KNOT_NET_URL_PORT_MAX)
            return false;
    }

    /* No path: an empty remainder or a bare slash is the whole base. */
    return *rest == '\0' || (*rest == '/' && rest[1] == '\0');
}

static int level_index(const char *v)
{
    for (int i = 0; i < LEVEL_COUNT; i++) {
        if (strcmp(v, LEVELS[i]) == 0)
            return i;
    }
    return -1;
}

static int switch_index(const char *v)
{
    for (int i = 0; i < SWITCH_COUNT; i++) {
        if (strcmp(v, SWITCHES[i]) == 0)
            return i;
    }
    return -1;
}

static int codec_index(const char *v)
{
    for (int i = 0; i < CODEC_COUNT; i++) {
        if (strcmp(v, CODECS[i]) == 0)
            return i;
    }
    return -1;
}

/* `+08:00` is the whole vocabulary. A shorthand (`+8`), a zone name
 * (`Asia/Shanghai`) and `Z` are all refused: the first invites a reader that
 * guesses, the second needs a table the board does not carry, and the third is
 * already what an empty value means, so accepting it would give one fact two
 * spellings.
 *
 * The bound is 14 hours, and 14 only on the hour: that is the widest offset any
 * place keeps, and a 14-hour zone with minutes in it does not exist. */
static bool parse_offset(const char *v, int *minutes)
{
    if (strlen(v) != KNOT_OFFSET_MAX || v[3] != ':')
        return false;
    if (v[0] != '+' && v[0] != '-')
        return false;

    for (size_t i = 1; i < KNOT_OFFSET_MAX; i++) {
        if (i != 3 && (v[i] < '0' || v[i] > '9'))
            return false;
    }

    int hh = (v[1] - '0') * 10 + (v[2] - '0');
    int mm = (v[4] - '0') * 10 + (v[5] - '0');

    if (hh > 14 || mm > 59 || (hh == 14 && mm != 0))
        return false;

    *minutes = (v[0] == '-' ? -1 : 1) * (hh * 60 + mm);
    return true;
}

/* Decimal digits, and only within the range the core will honour. The bounds are
 * checked here and not left to the clamp at boot for the same reason every other
 * bound is: a value written over the cable is answered for while the person is
 * still there, and a number the core would quietly raise or lower is a number
 * that did not mean what it said. */
static bool parse_bytes(const char *v, uint32_t *bytes)
{
    uint32_t n = 0;

    if (!v[0])
        return false;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        n = n * 10u + (uint32_t)(*p - '0');
    }
    if (n < KNOT_PROMPT_FLOOR || n > KNOT_PROMPT_CEILING)
        return false;

    *bytes = n;
    return true;
}

/* Minutes as a cable write can carry them: "10", "0.5". One decimal place is
 * enough for a boundary a person waits out and a test wants to reach quickly,
 * and holding the result in milliseconds means the loop compares it against a
 * monotonic clock without arithmetic of its own. Zero turns the trigger off. */
static bool parse_minutes(const char *v, uint32_t *ms)
{
    uint32_t whole = 0, tenths = 0;
    const char *p = v;

    if (!*p || *p < '0' || *p > '9')
        return false;
    while (*p >= '0' && *p <= '9') {
        whole = whole * 10u + (uint32_t)(*p - '0');
        if (whole > 1440u)
            return false;
        p++;
    }
    if (*p == '.') {
        if (p[1] < '0' || p[1] > '9' || p[2] != '\0')
            return false;
        tenths = (uint32_t)(p[1] - '0');
        p += 2;
    }
    if (*p)
        return false;

    *ms = whole * 60000u + tenths * 6000u;
    return true;
}

/* A count with no unit, bounded at both ends. The three counted settings differ
 * only in how far they may go, and refusing a value at the cable is what lets a
 * person correct it while they are still there. */
static bool parse_count(const char *v, uint32_t lo, uint32_t hi, uint32_t *n)
{
    uint32_t got = 0;

    if (!v[0])
        return false;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        got = got * 10u + (uint32_t)(*p - '0');
        if (got > hi)
            return false;
    }
    if (got < lo)
        return false;

    *n = got;
    return true;
}

/* The speaker's gain as a percentage. Above unity would clip a sample against
 * the DAC's own width, and a negative one has no meaning here, so both are
 * refused at the door rather than clamped behind a listener's back. */
static bool parse_percent(const char *v, uint32_t *pct)
{
    uint32_t n = 0;

    if (!v[0])
        return false;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        n = n * 10u + (uint32_t)(*p - '0');
        if (n > 100u)
            return false;
    }

    *pct = n;
    return true;
}

static bool value_ok(const entry_t *e, const char *v)
{
    size_t len = length(v);

    if (len > e->max)
        return false;

    switch (e->kind) {
    case K_SECRET:
        return true;                /* empty is how a secret is removed */
    case K_URL:
        return len > 0 && url_ok(v);
    case K_BASE:
        return len > 0 && base_ok(v);
    case K_LEVEL:
        return level_index(v) >= 0;
    case K_SWITCH:
        return switch_index(v) >= 0;
    case K_CODEC:
        return codec_index(v) >= 0;
    case K_OFFSET: {
        int minutes;

        return len == 0 || parse_offset(v, &minutes);
    }
    case K_BYTES: {
        uint32_t bytes;

        return len == 0 || parse_bytes(v, &bytes);
    }
    case K_MINUTES: {
        uint32_t ms;

        return len > 0 && parse_minutes(v, &ms);
    }
    case K_HITS: {
        uint32_t n;

        return parse_count(v, 0, KNOT_HITS_MAX, &n);
    }
    case K_SCAN: {
        uint32_t n;

        return parse_count(v, 0, KNOT_SCAN_MAX, &n);
    }
    case K_ROUNDS: {
        /* One at least: the core reads a zero as "take the default", so a zero
         * here would mean the opposite of what it looks like. */
        uint32_t n;

        return parse_count(v, 1, KNOT_TOOL_ROUNDS, &n);
    }
    case K_WAIT: {
        uint32_t n;

        return parse_count(v, KNOT_LLM_WAIT_MIN_S, KNOT_LLM_WAIT_MAX_S, &n);
    }
    case K_PORT: {
        uint32_t n;

        return parse_count(v, 1u, 65535u, &n);
    }
    case K_PERCENT: {
        uint32_t pct;

        return parse_percent(v, &pct);
    }
    case K_OPT_TEXT:
        return true;                /* empty is how "not set" is spelled */
    default:
        return len > 0;
    }
}

/* The header value is derived once per write, never per request: an
 * Authorization line assembled while a body streams would be read half-built. */
static void derive_one(const char *key, char *out, size_t cap)
{
    if (key[0])
        snprintf(out, cap, "Bearer %s", key);
    else
        out[0] = '\0';
}

/* Both speech directions speak with the tools account's one key. */
static void derive_auth(void)
{
    derive_one(g_v.key, g_v.auth, sizeof g_v.auth);
    derive_one(g_v.tools_key, g_v.tts_auth, sizeof g_v.tts_auth);
    derive_one(g_v.tools_key, g_v.asr_auth, sizeof g_v.asr_auth);
}

/* The speech rows are derived from the tools base: the HTTP synthesis row hangs
 * its path straight off it, and the realtime transcription row switches the
 * scheme to ws/wss first. A base is scheme + host + port only, so the derived
 * value cannot double a path the person already wrote. The part after the
 * scheme is bounded by `base_ok` to a host (KNOT_NET_URL_HOST_MAX) plus a
 * five-digit port; the derive copies it through a slot of exactly that width,
 * because otherwise the compiler reads the base's full URL-width slot and
 * assumes a path could still follow the scheme, which would overflow the
 * derived URL's own slot. */
static void derive_tools_urls(void)
{
    const char *scheme;
    const char *ws_scheme;
    const char *rest;
    char host[KNOT_NET_URL_HOST_MAX + 1u + 1u + 5u + 1u];  /* host : 65535 */
    size_t n;

    if (strncmp(g_v.tools_base, "https://", 8) == 0) {
        scheme = "https://";
        ws_scheme = "wss://";
        rest = g_v.tools_base + 8;
    } else if (strncmp(g_v.tools_base, "http://", 7) == 0) {
        scheme = "http://";
        ws_scheme = "ws://";
        rest = g_v.tools_base + 7;
    } else {
        g_v.tts_url[0] = '\0';
        g_v.asr_url[0] = '\0';
        return;
    }

    n = strlen(rest);
    if (n > sizeof host - 1u)
        n = sizeof host - 1u;
    memcpy(host, rest, n);
    host[n] = '\0';

    snprintf(g_v.tts_url, sizeof g_v.tts_url, "%s%s%s", scheme, host,
             TOOLS_TTS_PATH);
    snprintf(g_v.asr_url, sizeof g_v.asr_url, "%s%s%s", ws_scheme, host,
             TOOLS_ASR_PATH);
}

/* Derived like the header: the same rule that accepts a write is the one that
 * decides what the clock uses, so a value the table refused never reaches the
 * prompt, and clearing one puts the clock back to UTC without a reboot. */
static void derive_offset(void)
{
    g_off.minutes = 0;
    g_off.set = parse_offset(g_v.utc_offset, &g_off.minutes);
}

static void install(const entry_t *e, const char *v)
{
    snprintf(e->slot, e->max + 1, "%s", v);
    if (strcmp(e->key, "llm.key") == 0 || strcmp(e->key, "tools.key") == 0)
        derive_auth();
    if (strcmp(e->key, "tools.base") == 0)
        derive_tools_urls();
    if (strcmp(e->key, "time.utc_offset") == 0)
        derive_offset();
    if (strncmp(e->key, "owner.", 6) == 0)
        knot_prompt_changed();
}

/* The medium may hold a value an older firmware accepted and this one would
 * not, so a read at boot is judged by the same rule as a write. */
static void load(const entry_t *e)
{
    char stored[KNOT_VALUE_MAX + 8];

    install(e, e->def);

    if (!g_kv || g_foreign)
        return;

    int n = g_kv->get(e->key, stored, sizeof stored);

    if (n > 0) {
        if (value_ok(e, stored)) {
            install(e, stored);
        } else {
            knot_log(KNOT_LOG_WARN, "%s: stored value refused, default kept", e->key);
            g_kv->erase(e->key);
        }
    } else if (n < 0) {
        knot_log(KNOT_LOG_WARN, "%s: storage unreadable, default kept", e->key);
    }
}

/* A name wider than the narrowest medium accepts is a setting no board can
 * store, and NVS says so only at the moment someone tries to provision it - in
 * the field, over a cable, with the value refused and no reason given. The table
 * is checked once per boot instead, so the mistake lands on the bench: it is a
 * build mistake, not a field condition, and nothing is loaded under it. */
static bool table_fits(void)
{
    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        if (strlen(TABLE[i].key) > KNOT_KEY_NAME_MAX) {
            knot_log(KNOT_LOG_ERROR, "%s: wider than a key may be (%u bytes)",
                     TABLE[i].key, (unsigned)KNOT_KEY_NAME_MAX);
            return false;
        }
    }
    return true;
}

/* A name is in exactly one list. A reading has no stored value, so a key in both
 * would have its answer shadowed by a factory default the board cannot write.
 * Checked once per boot with the widths, for the same reason: it is a build
 * mistake, and it should land on the bench rather than on a cable. */
static bool lists_are_disjoint(void)
{
    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        if (knot_settings_reading(TABLE[i].key) != KNOT_READING_NONE) {
            knot_log(KNOT_LOG_ERROR, "%s: a reading, not a setting", TABLE[i].key);
            return false;
        }
    }
    return true;
}

int knot_settings_open(const knot_kv_t *kv)
{
    if (!table_fits() || !lists_are_disjoint())
        return -1;

    g_kv = kv;
    g_foreign = false;

    load_schema();

    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++)
        load(&TABLE[i]);

    /* The table's own verdict. Whether there is a network is the link's answer,
     * and the radio has not tried at boot, so asking here would print a refusal
     * that is not yet true: `settings.status` answers it for a reader who asks
     * later, and the board states its address when it has one. */
    knot_log(KNOT_LOG_INFO, "settings: %s", knot_settings_ready_text(
             g_foreign ? KNOT_READY_FOREIGN
                       : g_v.key[0] ? KNOT_READY_OK : KNOT_READY_NO_KEY));
    return 0;
}

knot_ready_t knot_settings_ready(void)
{
    /* Order is the order a turn would fail in: nothing is trusted, then there is
     * nowhere to send it, then the endpoint may refuse it.
     *
     * "Nowhere to send it" is the address, not the ssid: a board joined through
     * its own saved network list is on the wire with the row empty, and a board
     * whose row names a network it could not join is not. The row is what the
     * next boot tries to join, which is a different question from this one. */
    if (g_foreign)
        return KNOT_READY_FOREIGN;
    if (!knot_net_linked())
        return KNOT_READY_NO_NETWORK;
    if (!g_v.key[0])
        return KNOT_READY_NO_KEY;
    return KNOT_READY_OK;
}

const char *knot_settings_ready_text(knot_ready_t ready)
{
    switch (ready) {
    case KNOT_READY_OK:
        return "provisioned";
    case KNOT_READY_NO_NETWORK:
        return "no network: the cable and the journal work";
    case KNOT_READY_NO_KEY:
        return "no llm.key: a keyed endpoint will refuse the request";
    default:
        return "stored by a newer schema: reset to recover";
    }
}

int knot_settings_get(const char *key, char *out, size_t cap)
{
    const entry_t *e = find(key);

    /* A reading exists but has no stored value: read-only is the honest answer,
     * and it is what tells the console to ask whoever owns the name. */
    if (!e)
        return unknown_key(key);
    if (!out || cap == 0)
        return KNOT_SET_INVALID;

    if (e->kind == K_SECRET && e->slot[0])
        snprintf(out, cap, "***");
    else
        snprintf(out, cap, "%s", e->slot);
    return KNOT_SET_OK;
}

unsigned knot_settings_visit(knot_settings_visit_t fn, void *user)
{
    unsigned seen = 0;

    if (!fn)
        return 0;

    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        const entry_t *e = &TABLE[i];
        bool secret = e->kind == K_SECRET;
        const char *value = secret && e->slot[0] ? "***" : e->slot;

        if (!fn(e->key, value, secret, user))
            break;
        seen++;
    }

    return seen;
}

int knot_settings_check(const char *key, const char *value)
{
    const entry_t *e = find(key);

    if (!e)
        return unknown_key(key);
    if (g_foreign)
        return KNOT_SET_FOREIGN;
    if (!value || !value_ok(e, value))
        return KNOT_SET_INVALID;

    return KNOT_SET_OK;
}

static void (*g_watch)(const char *key);

void knot_settings_watch(void (*fn)(const char *key))
{
    g_watch = fn;
}

int knot_settings_set(const char *key, const char *value)
{
    int rc = knot_settings_check(key, value);
    const entry_t *e = find(key);

    if (rc != KNOT_SET_OK)
        return rc;

    /* The medium is written first. If it refuses, nothing in RAM moved, so a
     * setting and its storage never disagree - and no copy of the old value has
     * to be held on a caller's stack that a board may have given 3 KB. */
    if (g_kv && g_kv->set(e->key, value) < 0)
        return KNOT_SET_STORAGE;

    ensure_stamp();
    install(e, value);

    if (g_watch)
        g_watch(e->key);

    return KNOT_SET_OK;
}

int knot_settings_reset(const char *key)
{
    if (key) {
        const entry_t *e = find(key);

        if (!e)
            return unknown_key(key);

        /* One slot at a time is not a way out of a layout this build cannot
         * read, so it is refused rather than half-applied. */
        if (g_foreign)
            return KNOT_SET_FOREIGN;

        install(e, e->def);
        if (g_kv)
            g_kv->erase(e->key);
        if (g_watch)
            g_watch(e->key);
        return KNOT_SET_OK;
    }

    /* Everything goes, the stamp with it: a board that cannot interpret what it
     * holds needs one way back, and this is it. Readings are not in this table,
     * so nothing computed is reset by it. */
    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        install(&TABLE[i], TABLE[i].def);
        if (g_kv)
            g_kv->erase(TABLE[i].key);
        if (g_watch)
            g_watch(TABLE[i].key);
    }

    if (g_kv)
        g_kv->erase(KNOT_SETTINGS_SCHEMA_KEY);
    g_foreign = false;
    return KNOT_SET_OK;
}

const char *knot_settings_value(const char *key)
{
    const entry_t *e = find(key);

    return e ? e->slot : NULL;
}

void knot_settings_cfg(knot_cfg_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);

    cfg->url = g_v.url;
    /* Always the buffer, never NULL: the core copies this struct once at boot, so
     * a NULL here freezes "no key" for the life of the board and a key written
     * later would reach the medium but never a request. Empty means no header. */
    cfg->auth = g_v.auth;
    cfg->model = g_v.model;

    /* An empty value leaves the field at zero, which the core reads as the
     * default; a value that parses is already inside the range. */
    uint32_t bytes;

    if (parse_bytes(g_v.budget, &bytes))
        cfg->prompt_budget = bytes;

    uint32_t rounds;

    if (parse_count(g_v.rounds, 1, KNOT_TOOL_ROUNDS, &rounds))
        cfg->max_tool_rounds = (uint8_t)rounds;
}

bool knot_settings_utc_offset(int *minutes)
{
    if (!g_off.set)
        return false;

    if (minutes)
        *minutes = g_off.minutes;
    return true;
}

int knot_settings_log_level(void)
{
    int level = level_index(g_v.level);

    return level < 0 ? KNOT_LOG_WARN : level;
}

/* Read where it is used rather than copied into the turn's config: the value is
 * one comparison per question, and a cable write between two turns takes effect
 * on the next one without a callback to keep in step. */
uint32_t knot_settings_session_idle_ms(void)
{
    uint32_t ms;

    return parse_minutes(g_v.idle, &ms) ? ms : 0;
}

/* Parsed where they are used, like the boundary above: one comparison per
 * question, and a cable write between two turns holds for the next one. A value
 * the parser refuses was never installed, so the fallback is the factory one. */
uint16_t knot_settings_mem_hits(void)
{
    uint32_t n;

    return parse_count(g_v.hits, 0, KNOT_HITS_MAX, &n) ? (uint16_t)n : 0;
}

uint32_t knot_settings_mem_scan(void)
{
    uint32_t n;

    return parse_count(g_v.scan, 0, KNOT_SCAN_MAX, &n) ? n : 0;
}

/* The wire's patience, from `llm.wait`. A value the parser refuses was never
 * installed, so the fallback is the factory value rather than zero: a zero wait
 * would end every request the moment it started. */
uint32_t knot_settings_llm_wait_ms(void)
{
    uint32_t s;

    return (parse_count(g_v.wait, KNOT_LLM_WAIT_MIN_S, KNOT_LLM_WAIT_MAX_S, &s)
            ? s : KNOT_LLM_WAIT_DEFAULT_S) * 1000u;
}

/* Whether a turn may author a skill, from `skill.author`. Read at the moment of
 * the call, so turning it off stops the next write rather than the next boot; an
 * unset value is the factory `on`, which is the only reading that cannot lock a
 * person out of the feature they are trying to use. */
bool knot_settings_skill_author(void)
{
    return switch_index(g_v.skill_author) != 0;
}


/* The answer's voice. Read where it is used - the commit that says the words
 * and the poll that speaks them - so a cable write between two turns is the
 * next answer's business rather than the next boot's. An unset switch is the
 * factory `on`, the same reading `skill.author` gives.
 *
 * A board with `tts.enable` off has no voice to read it with: the answer policy
 * folds into the capability, so every caller that asks "will this be spoken"
 * gets the one truth and no page has to remember the pair. */
bool knot_settings_voice_speak(void)
{
    return knot_settings_tts_enabled() && switch_index(g_v.tts_speak) != 0;
}

/* Whether this board speaks at all, from `tts.enable`. Off is no request of any
 * kind: the answer, a call's chosen words and a translation all answer false
 * rather than reaching the service. Read at the entry points and again in the
 * poll, so a switch turned off stops a block already queued. */
bool knot_settings_tts_enabled(void)
{
    return switch_index(g_v.tts_enable) != 0;
}

bool knot_settings_voice_save(void)
{
    return switch_index(g_v.tts_save) != 0;
}

bool knot_settings_voice_agc(void)
{
    /* Default off: only a literal "on" arms the gain. An unset or bad value is
     * the factory "off", so a low-level reader that has not loaded the settings
     * table still gets the honest default rather than a stray "on". */
    return switch_index(g_v.tts_agc) == 1;
}

/* The speaker's digital gain. A value the parser refuses was never installed,
 * so the fallback is unity rather than a silent board. */
uint8_t knot_settings_voice_volume(void)
{
    uint32_t pct;

    return parse_percent(g_v.volume, &pct) ? (uint8_t)pct : 100u;
}

const char *knot_settings_voice_format(void)
{
    return codec_index(g_v.tts_format) >= 0 ? g_v.tts_format : "pcm";
}

const char *knot_settings_voice_url(void)
{
    return g_v.tts_url;
}

const char *knot_settings_voice_voice(void)
{
    return g_v.tts_voice;
}

/* The header value, or "" for a service that takes none. */
const char *knot_settings_voice_auth(void)
{
    return g_v.tts_auth;
}

/* The always-listening policy. It is a behaviour on top of the capability, so
 * a board with `asr.enable` off reads the ear as off no matter what the row
 * from an older boot says. */
bool knot_settings_asr_on(void)
{
    return knot_settings_asr_enabled() && switch_index(g_v.asr_on) != 0;
}

/* Whether this board hears at all, from `asr.enable`. Off refuses every
 * session the module could open - live, file, meeting, translate, the tool -
 * with one reason, so the deployment that has no recogniser still runs. */
bool knot_settings_asr_enabled(void)
{
    return switch_index(g_v.asr_enable) != 0;
}

const char *knot_settings_asr_url(void)
{
    return g_v.asr_url;
}

const char *knot_settings_asr_auth(void)
{
    return g_v.asr_auth;
}

const char *knot_settings_asr_format(void)
{
    return codec_index(g_v.asr_format) >= 0 ? g_v.asr_format : "pcm";
}

/* The person this board belongs to, one field at a time. Each is "" until set,
 * and "" is the answer the prompt renders as "unknown". */
const char *knot_settings_owner_name(void)
{
    return g_v.owner_name;
}

const char *knot_settings_owner_email(void)
{
    return g_v.owner_email;
}

const char *knot_settings_owner_city(void)
{
    return g_v.owner_city;
}

const char *knot_settings_owner_lang(void)
{
    return g_v.owner_lang;
}

const char *knot_settings_owner_note(void)
{
    return g_v.owner_note;
}

/* The camera's switch, asked at the moment a look starts rather than when the
 * turn was assembled: a cable write of `vision off` between two turns must stop
 * the next picture, not the one after the next boot. */
bool knot_settings_vision_on(void)
{
#if KNOT_CAMERA
    return switch_index(g_v.vision_on) != 0;
#else
    return false;
#endif
}

/* The endpoint, model and credential that describe a photo. They are the llm
 * account's - the same base, model and key a turn uses, never a separate
 * vision row - so provisioning the conversation provisions the eye. The key is
 * returned raw: the board's copy, not the console's masked one. */
const char *knot_settings_vision_url(void)
{
#if KNOT_CAMERA
    return g_v.url;
#else
    return "";
#endif
}

const char *knot_settings_vision_model(void)
{
#if KNOT_CAMERA
    return g_v.model;
#else
    return "";
#endif
}

const char *knot_settings_vision_key(void)
{
#if KNOT_CAMERA
    return g_v.key;
#else
    return "";
#endif
}

const char *knot_settings_agentmail_host(void)
{
    return g_v.agentmail_host;
}

/* The row is a string like every other value; this is the one place it becomes
 * a number, and a row that will not read as one is the default rather than a
 * port no socket can open. */
uint16_t knot_settings_agentmail_port(void)
{
    uint32_t port = 0;

    for (const char *at = g_v.agentmail_port; at && *at; at++) {
        if (*at < '0' || *at > '9')
            return 587u;
        port = port * 10u + (uint32_t)(*at - '0');
        if (port > 65535u)
            return 587u;
    }

    return port ? (uint16_t)port : 587u;
}

const char *knot_settings_agentmail_user(void)
{
    return g_v.agentmail_user;
}

const char *knot_settings_agentmail_pass(void)
{
    return g_v.agentmail_pass;
}

/* Where the same account is read: IMAP's own host, 993 over TLS. It is a name,
 * not a port, so it is handed out whole like the sending host above. */
const char *knot_settings_agentmail_imap_host(void)
{
    return g_v.agentmail_imap_host;
}
