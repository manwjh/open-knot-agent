#ifndef KNOT_SETTINGS_H
#define KNOT_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "knot/knot.h"

/* Configuration: one table of named values, one storage behind it, one place
 * that decides what a value may be.
 *
 * The table is the product, not the board: every knot-core device joins a
 * network and asks a model, so those names are the same everywhere. Storage is
 * the board's business and arrives as three calls, which is all a key-value
 * medium has to provide. Nothing here allocates: the module owns the values in
 * place, so the pointers a configuration hands out stay valid for the life of
 * the process. */

typedef struct {
    /* Bytes written, 0 when the key was never stored, -1 on a broken medium. */
    int (*get)(const char *key, char *buf, size_t cap);
    int (*set)(const char *key, const char *value);
    int (*erase)(const char *key);
} knot_kv_t;

enum {
    KNOT_SET_OK = 0,
    KNOT_SET_UNKNOWN,     /* no such key in the table */
    KNOT_SET_READONLY,    /* the board answers it; a write cannot change it */
    KNOT_SET_INVALID,     /* the value would not work; nothing was stored */
    KNOT_SET_STORAGE,     /* the medium refused; nothing changed */
    KNOT_SET_FOREIGN      /* the medium holds a newer schema; read `reset` */
};

/* What, if anything, stops a turn - asked of the values that were loaded and of
 * the board's own link. Naming the first obstacle once is worth more than a
 * warning per key that nobody reads in order. */
typedef enum {
    KNOT_READY_OK = 0,    /* a key and an address: a turn can go */
    KNOT_READY_NO_NETWORK,/* no address: the cable and the journal only */
    KNOT_READY_NO_KEY,    /* no credential: the turn stops before the wire */
    KNOT_READY_FOREIGN    /* written by a newer schema; nothing was trusted */
} knot_ready_t;

/* Loads every value, falling back to the factory default when the medium has
 * nothing - or something that would no longer be accepted. A schema newer than
 * this build's loads nothing at all: running on defaults and saying so beats
 * reading a layout that has moved. */
int knot_settings_open(const knot_kv_t *kv);

/* The verdict from the values just loaded, and from the board's own link: a
 * turn needs a key and an address, and the ssid row in between is only how the
 * next boot tries to get one. */
knot_ready_t knot_settings_ready(void);

/* The verdict as a log or a terminal can show. It is asked again each time
 * rather than cached, because the link is one of the two answers: a board that
 * has just joined is provisioned without any value having changed. */
const char *knot_settings_ready_text(knot_ready_t ready);

/* A value as the wire may show it: a secret reads back as `***` when set and
 * empty when not, because the serial cable is shared with whoever is watching. */
int knot_settings_get(const char *key, char *out, size_t cap);

/* Persists and applies. A value that fails its own rule is refused before the
 * medium is touched, so a device never carries a setting it cannot use. */
int knot_settings_set(const char *key, const char *value);

/* Import settings from a file on a mounted volume. One `key=value` per line, a
 * `#` line is a comment and blank lines pass; a value is judged by its own rule
 * and refused line by line, never stored. Returns how many keys were written,
 * or -1 when the file is absent or unreadable. A file that was read is removed,
 * so the same values are not applied again on the next boot. */
int knot_settings_import(const char *path);

/* Told after a value has landed. One watcher: a later call replaces it, and
 * NULL clears it. The ear copies `asr.on` and the mouth copies `voice.speak`
 * here, so a reader never has to ask the table again. */
void knot_settings_watch(void (*fn)(const char *key));

/* The same judgment without the write: a page that saves several values at once
 * refuses the whole form before the first one lands. */
int knot_settings_check(const char *key, const char *value);

/* Every row, for a page or a dump: its name, the value a reader may see, and
 * whether it is a secret (whose value arrives masked). Returning false stops the
 * walk. Rows come in table order, which is the order a reader expects them. */
typedef bool (*knot_settings_visit_t)(const char *key, const char *value,
                                      bool secret, void *user);
unsigned knot_settings_visit(knot_settings_visit_t fn, void *user);

/* One key back to its factory value, or every key when `key` is NULL. */
int knot_settings_reset(const char *key);

/* The value without the masking, for the board itself: a password has to reach
 * the radio. NULL for a read-only or unknown key. */
const char *knot_settings_value(const char *key);

/* The configuration the core runs on, pointing into the module's own storage,
 * so a value written between two turns is what the next turn uses. */
void knot_settings_cfg(knot_cfg_t *cfg);

/* The local clock as `time.utc_offset` gives it, in minutes east of UTC.
 * False when nobody set one, which is the caller's cue to fall back to where
 * the board thinks it is - so a board with a VPN in front of it can still be
 * told the hour by the person holding it. */
bool knot_settings_utc_offset(int *minutes);

/* KNOT_LOG_* for `log.level`. */
int knot_settings_log_level(void);

/* Milliseconds of silence that end a session, from `session.idle_min`; 0 when
 * the person turned the boundary off. */
uint32_t knot_settings_session_idle_ms(void);

/* How long the wire waits for a model's first byte, from `llm.wait`, in
 * milliseconds. The platform's transport reads it once per request, so a value
 * written over the cable governs the next request rather than the next boot. */
uint32_t knot_settings_llm_wait_ms(void);

/* Turns one prompt may carry because the question named something in them, from
 * `memory.hits`; 0 when retrieval is off. */
uint16_t knot_settings_mem_hits(void);

/* How many index entries one lookup may read, from `memory.scan`: the reach in
 * turns is this divided by the tokens a turn left behind. */
uint32_t knot_settings_mem_scan(void);

/* A name the board answers is not a setting: it has no stored value, no factory
 * value and no write path. One list says which names exist, and this says who
 * computes each one - the core for `clock.now`, the platform for the rest. */
typedef enum {
    KNOT_READING_NONE = 0,   /* not a reading: no such name, or a setting */
    KNOT_READING_CORE,       /* computed here, from the layers the core owns */
    KNOT_READING_BOARD       /* the platform's own: heap, radio, card walk */
} knot_reading_t;

knot_reading_t knot_settings_reading(const char *key);

/* Whether a turn may write, append to or remove a skill, from `skill.author`.
 * Off is a refusal the `skill` tool states in words, naming the key. */
bool knot_settings_skill_author(void);

/* When true, a turn whose first model step called nothing is assembled once
 * more with a one-line nudge that asks for a call. */

/* Whether this board has speech synthesis at all, from `tts.enable`. Off is no
 * request of any kind: the answer, a call's chosen words and a translation all
 * answer false rather than reaching the service. Independent of
 * `asr.enable`: a board may hear without speaking, or speak without
 * hearing. Read at the entry points and again in the poll, so a switch turned
 * off stops a block already queued. */
bool knot_settings_tts_enabled(void);

/* Whether an answer is read aloud, from `voice.speak`. Off is a board that
 * answers in text alone: the switch is asked when a turn commits and again
 * while a speech request is in flight, so turning it off stops the next answer
 * and the one being spoken. False while `tts.enable` is off, because a board
 * with no synthesis cannot speak the answer policy into existence. */
bool knot_settings_voice_speak(void);

/* Whether the samples being played are also written to
 * `/voice/play/tts.wav`. Off is playback with no file. */
bool knot_settings_voice_save(void);

/* Whether the microphone's automatic gain is on. Off is the factory: the
 * samples leave the front-end untouched past the DC blocker. */
bool knot_settings_voice_agc(void);

/* The speaker's digital gain, from `voice.volume`: 0 mutes, 100 is unity.
 * Read where the player hands samples to the speaker, so a cable write between
 * two answers is the next answer's level rather than the next boot's. */
uint8_t knot_settings_voice_volume(void);

/* `pcm`: the only encoding a speech request asks for. */
const char *knot_settings_voice_format(void);

/* The speech endpoint, derived from `tools.base`, plus voice_id. */
const char *knot_settings_voice_url(void);
const char *knot_settings_voice_voice(void);

/* "Bearer <key>", or "" when no key has been provisioned. */
const char *knot_settings_voice_auth(void);

/* Whether this board has speech recognition at all, from `asr.enable`. Off
 * refuses every session the module could open - live, file, meeting,
 * translate, the tool - with one reason, so a deployment whose provider has no
 * recogniser still runs as a text board. Independent of `tts_enabled()`. */
bool knot_settings_asr_enabled(void);

/* The always-listening policy, from `asr.on`: whether a finished take becomes
 * the next question. False while `asr.enable` is off, because a service that
 * is not there cannot be armed. */
bool knot_settings_asr_on(void);
const char *knot_settings_asr_url(void);
const char *knot_settings_asr_auth(void);

/* `pcm`: how a /v1/tools/asr session sends audio. */
const char *knot_settings_asr_format(void);

/* The person this board belongs to, from `owner.*`. Each is "" until set, and
 * "" is what the prompt renders as "unknown" - a fact the model must not invent.
 * Read only into the system message: the person writes these through the web
 * page or the console, never the model. */
const char *knot_settings_owner_name(void);
const char *knot_settings_owner_email(void);
const char *knot_settings_owner_city(void);
const char *knot_settings_owner_lang(void);
const char *knot_settings_owner_note(void);

/* The camera: whether a look may take a picture, and where that picture is
 * described. A look reads the llm account - its base, model and key, never a
 * separate vision row - so one account describes the conversation and the
 * photo alike. The key is raw - the board's copy, not the console's masked
 * one. Read per look, never copied at boot. */
bool knot_settings_vision_on(void);
const char *knot_settings_vision_url(void);
const char *knot_settings_vision_model(void);
const char *knot_settings_vision_key(void);

/* The mailbox the board speaks for. This is device configuration rather than a
 * call's argument: an account that changes with every send is one a person has
 * to retype, and the password would have to travel in the prompt to reach the
 * tool. A send that names its own server or account still wins, which is how a
 * skill points one call at a different mailbox.
 *
 * The port decides the encryption: 587 is STARTTLS, 465 is TLS from the first
 * byte, 25 is a relay on the LAN. Empty means 587. The password is raw here -
 * the board's copy, not the console's masked one - and never logged. */
const char *knot_settings_agentmail_host(void);
uint16_t knot_settings_agentmail_port(void);
const char *knot_settings_agentmail_user(void);
const char *knot_settings_agentmail_pass(void);

/* Where the same account is read: IMAP, as the AgentMail standard spells it -
 * its own host, on 993 over TLS (143 in the clear). The account and the
 * password are the sending ones - a mailbox is one account, and asking a person
 * to write it twice is how the two copies drift. */
const char *knot_settings_agentmail_imap_host(void);

#endif
