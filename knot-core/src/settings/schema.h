#ifndef KNOT_SETTINGS_SCHEMA_H
#define KNOT_SETTINGS_SCHEMA_H

#include "knot/config.h"

/* The persisted contract, in one place.
 *
 * A value written by one firmware is read by another, so exactly two things
 * must not drift: how wide a slot is, and what the bytes mean.
 *
 * Widths are named here instead of being derived from a struct field. `sizeof`
 * turns every later edit of that struct into a silent change of what a board
 * will accept - shrink a slot and the value already on the device stops being
 * valid, the boot path falls back to the default, and the board loses the one
 * setting it cannot recover without a cable. A name makes the same edit a
 * decision someone has to make on purpose.
 *
 * The version covers what a width cannot: a key renamed, a slot reused for a
 * different value, a meaning redefined. Adding a key is free - a reader that
 * does not know it ignores it - so an addition never needs a bump. */

#define KNOT_SETTINGS_SCHEMA 3u

/* Where the version itself lives. It is not a setting: no `get` or `set` reaches
 * it, and it is written once, the first time anything else is. */
#define KNOT_SETTINGS_SCHEMA_KEY "schema"

/* 802.11 fixes these two, so they are recorded rather than chosen: an SSID is at
 * most 32 bytes, a WPA2 passphrase 8 to 63 characters, or 64 hex digits when it
 * is the raw PSK. */
#define KNOT_SSID_MAX    32u
#define KNOT_PASS_MAX    64u

/* These are ours, sized by what a person types into a terminal and what the
 * transport reserves room for. */
#define KNOT_URL_MAX     223u
#define KNOT_MODEL_MAX   64u
#define KNOT_KEY_MAX     192u

#define KNOT_LEVEL_MAX   7u

/* A built-in speaker name and a language name, both from the speech service's
 * closed vocabulary. They are slots rather than literals because a board may
 * point at another service, and a name longer than its slot must be refused
 * where the person typed it rather than at request time. */
#define KNOT_VOICE_MAX   24u
#define KNOT_LANG_MAX    16u

/* `pcm` is the speech wire format. */
#define KNOT_CODEC_MAX   4u

/* A mailbox: the SMTP and IMAP hosts a server answers on, the account, its
 * password and the ports. A host is bounded by the widest name the transport
 * can dial rather than by the URL row, because a server is a name, not a URL. */
#define KNOT_AGENTMAIL_HOST_MAX 63u
#define KNOT_AGENTMAIL_USER_MAX   96u
#define KNOT_AGENTMAIL_PASS_MAX   128u
/* Five digits, because the largest port is 65535. */
#define KNOT_AGENTMAIL_PORT_MAX   5u

/* The person this board belongs to. One record, five facts: the name the board
 * addresses, the person's own address (never the board's mailbox), the city they
 * are in (also read as the board's place: there is no network location lookup),
 * the language they read, and one line of how to address them. Empty is the
 * honest "not set", so the widest is the longest sentence a note should ever be,
 * not a guess. */
#define KNOT_OWNER_NAME_MAX   48u
#define KNOT_OWNER_EMAIL_MAX  96u
#define KNOT_OWNER_CITY_MAX   48u
#define KNOT_OWNER_NOTE_MAX  160u

/* `+HH:MM`, and nothing longer: one canonical spelling of a zone offset, so a
 * value and its reader cannot disagree about what was meant. */
#define KNOT_OFFSET_MAX  6u

/* A byte count, as decimal digits with no unit: the largest legal budget is six
 * digits, and a unit would give one number two spellings. */
#define KNOT_BYTES_MAX   6u

/* Minutes of silence before a session closes, one decimal place: "1440.0" is
 * the widest value the parser accepts. */
#define KNOT_MINUTES_MAX 6u

/* Retrieved turns per prompt and the entries one lookup may read: one digit and
 * five respectively, the widest each value can be inside the range the core
 * holds to.
 *
 * The round cap is three digits because the value is held in a `uint8_t`, not
 * because a turn may take 255 rounds: the width is a buffer, and the bound the
 * value must satisfy is `KNOT_TOOL_ROUNDS` in `knot/config.h`. Sizing a slot to
 * the current bound would make widening the bound a silent narrowing of what a
 * board accepts. */
#define KNOT_WAIT_DIGITS 3u
#define KNOT_HITS_DIGITS 1u
#define KNOT_SCAN_DIGITS 5u
#define KNOT_ROUNDS_DIGITS 3u
/* The speaker's digital gain: a percentage, 0..100. Three digits is the whole
 * range, so a legal value is never refused for being long. */
#define KNOT_VOLUME_DIGITS 3u

/* Each width has to hold the largest value its range allows, or a legal setting
 * is refused for being long rather than for being wrong. Checked at build time,
 * because the failure is a bench mistake and never a field condition. */
#define KNOT_DIGITS(n)  ((n) < 10u ? 1u : (n) < 100u ? 2u : (n) < 1000u ? 3u \
                       : (n) < 10000u ? 4u : (n) < 100000u ? 5u : (n) < 1000000u ? 6u \
                       : 7u)

_Static_assert(KNOT_DIGITS(KNOT_PROMPT_CEILING) <= KNOT_BYTES_MAX,
               "the prompt ceiling needs more digits than a budget slot holds");
_Static_assert(KNOT_DIGITS(KNOT_LLM_WAIT_MAX_S) <= KNOT_WAIT_DIGITS,
               "the wire's wait needs more digits than a wait slot holds");
_Static_assert(KNOT_DIGITS(KNOT_HITS_MAX) <= KNOT_HITS_DIGITS,
               "the retrieval cap needs more digits than a hits slot holds");
_Static_assert(KNOT_DIGITS(KNOT_SCAN_MAX) <= KNOT_SCAN_DIGITS,
               "the scan cap needs more digits than a scan slot holds");
_Static_assert(KNOT_DIGITS(KNOT_TOOL_ROUNDS) <= KNOT_ROUNDS_DIGITS,
               "the round cap needs more digits than a rounds slot holds");

/* `off` is the longest word in the switch vocabulary, and the vocabulary does
 * not grow without a reader for the word that was added. */
#define KNOT_SWITCH_MAX  3u

/* `auto` or `required`: whether the first model response must carry tool_calls. */

/* The widest key any slot can have. NVS — the narrowest medium a shipped board
 * uses — refuses a key longer than this, and it refuses it while a person is
 * provisioning over the cable, which is the worst moment to find out a name was
 * a byte too long. `knot_settings_open` checks the table against this at boot. */
#define KNOT_KEY_NAME_MAX 15u

/* The widest value any slot holds, terminator included: the console sizes its
 * line buffer from this, so a key added later cannot quietly overrun it. */
#define KNOT_VALUE_MAX (KNOT_URL_MAX + 1u)

#endif
