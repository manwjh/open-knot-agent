#ifndef KNOT_FAIL_H
#define KNOT_FAIL_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* Why a turn produced no answer, in the closed vocabulary the whole board
 * agrees on: the cable carries the word, the panel turns it into a sentence, the
 * log keeps the detail. One place decides the words so a fault cannot be
 * described three ways - and so a host can say it in the reader's language
 * without parsing an English sentence.
 *
 * The list is short because it is a list of things a person can do about it:
 * anything that leads to the same action is the same word. */

typedef enum {
    KNOT_FAIL_NONE = 0,
    KNOT_FAIL_OFFLINE,   /* no link, no address, a socket that died */
    KNOT_FAIL_UNREACHABLE, /* the board can send; this host cannot be reached */
    KNOT_FAIL_STALL,     /* the peer took the request and stopped answering */
    KNOT_FAIL_MEMORY,    /* the board's own bytes, not the peer's */
    KNOT_FAIL_SERVER,    /* the endpoint answered with a fault */
    KNOT_FAIL_BUSY,      /* rate-limited: the board may try again later */
    KNOT_FAIL_KEY,       /* the credential was refused, or is missing */
    KNOT_FAIL_MODEL,     /* the URL or the model is not routed there */
    KNOT_FAIL_EMPTY,     /* a 200 with no words in it */
    KNOT_FAIL_SLOW,      /* the turn kept past its ceiling */
    KNOT_FAIL_STEPS,     /* the turn used its whole budget of steps */
    KNOT_FAIL_INTERNAL   /* a step of the board's own failed */
} knot_fail_t;

/* The word the cable carries. It is the first token of an `err` value, so a
 * reader takes everything before the space and has the kind. */
static inline const char *knot_fail_code(knot_fail_t kind){
    switch (kind) {
    case KNOT_FAIL_OFFLINE:  return "offline";
    case KNOT_FAIL_UNREACHABLE: return "unreachable";
    case KNOT_FAIL_STALL:    return "stall";
    case KNOT_FAIL_MEMORY:   return "memory";
    case KNOT_FAIL_SERVER:   return "server";
    case KNOT_FAIL_BUSY:     return "busy";
    case KNOT_FAIL_KEY:      return "key";
    case KNOT_FAIL_MODEL:    return "model";
    case KNOT_FAIL_EMPTY:    return "empty";
    case KNOT_FAIL_SLOW:     return "slow";
    case KNOT_FAIL_STEPS:    return "steps";
    case KNOT_FAIL_INTERNAL: return "internal";
    case KNOT_FAIL_NONE:     break;
    }
    return "internal";
}

/* The kind an `err` value names, and KNOT_FAIL_INTERNAL for a value that names
 * none - an unknown failure is not a reason to say nothing. */
static inline knot_fail_t knot_fail_parse(const char *value)
{
    static const struct {
        const char *code;
        knot_fail_t kind;
    } TABLE[] = {
        { "offline", KNOT_FAIL_OFFLINE },
        { "unreachable", KNOT_FAIL_UNREACHABLE },
        { "stall", KNOT_FAIL_STALL },
        { "memory", KNOT_FAIL_MEMORY },
        { "server", KNOT_FAIL_SERVER },
        { "busy", KNOT_FAIL_BUSY },        { "key", KNOT_FAIL_KEY },
        { "model", KNOT_FAIL_MODEL },      { "empty", KNOT_FAIL_EMPTY },
        { "slow", KNOT_FAIL_SLOW },        { "steps", KNOT_FAIL_STEPS },
        { "internal", KNOT_FAIL_INTERNAL },
    };

    if (!value)
        return KNOT_FAIL_INTERNAL;

    for (unsigned i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++) {
        size_t n = strlen(TABLE[i].code);

        if (strncmp(value, TABLE[i].code, n) == 0 &&
            (value[n] == '\0' || value[n] == ' '))
            return TABLE[i].kind;
    }
    return KNOT_FAIL_INTERNAL;
}

/* True when saying the same words again could end differently. A refused key or
 * an unrouted model will refuse it again, and a turn that already spent its
 * ceiling has nothing left to spend.
 *
 * A stall is the exception among the wire faults: the peer took the request and
 * went quiet, so the second attempt would spend the same minute of the person's
 * time waiting on the same silence. It is reported once, which is why it is not
 * here. */
static inline bool knot_fail_retryable(knot_fail_t kind)
{
    return kind == KNOT_FAIL_OFFLINE || kind == KNOT_FAIL_UNREACHABLE ||
           kind == KNOT_FAIL_SERVER || kind == KNOT_FAIL_BUSY ||
           kind == KNOT_FAIL_EMPTY;
}

/* The host a URL names, without its scheme or path: what a person needs to tell
 * one service from another. `out` is capped at `cap` and always terminated;
 * empty means the URL named no host. The port is kept - `:8080` is part of which
 * service a gateway answers for, and an IP alone says less than the socket. */
static inline void knot_url_host(const char *url, char *out, size_t cap)
{
    const char *at = url;
    size_t n = 0;

    if (!out || cap == 0)
        return;
    out[0] = '\0';
    if (!url)
        return;

    if (strncmp(url, "http://", 7) == 0)
        at = url + 7;
    else if (strncmp(url, "https://", 8) == 0)
        at = url + 8;
    else if (strncmp(url, "ws://", 5) == 0)
        at = url + 5;
    else if (strncmp(url, "wss://", 6) == 0)
        at = url + 6;

    while (at[n] && at[n] != '/' && at[n] != '?' && n + 1 < cap)
        n++;
    memcpy(out, at, n);
    out[n] = '\0';
}

/* What the person is told. `will_retry` is the board saying it has already taken
 * the failure on: the sentence then says what is happening rather than what broke,
 * because a message about something already being handled reads as a dead board.
 *
 * `host` names the service that failed when it is known (the `llm.base` host for a
 * turn): the sentence then says which one rather than "the server", so a person
 * can tell one of the board's services from another. NULL or "" keeps the generic
 * wording, which is the only wording a panel that did not learn a host can use. */
const char *knot_fail_say(knot_fail_t kind, bool will_retry, const char *host);

#endif
