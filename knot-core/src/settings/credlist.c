#include "knot/cred.h"

#include <stdio.h>
#include <string.h>

/* One slot is one string in the same namespace the settings use: slot 0 is the
 * network that answered last. A slot rather than one text holding all five,
 * because the medium is read one key at a time and a slot that does not fit its
 * neighbour's leftovers is a slot that cannot be half-written.
 *
 * "wifi.ap.4" is nine bytes, and NVS refuses a key wider than fifteen. */
#define KEY_MAX 10u

/* SSID, a tab, the password, a terminator. A tab because a comma is a legal
 * SSID byte and a tab is not something 802.11 administration produces. */
#define CRED_MAX (KNOT_CRED_SSID + KNOT_CRED_PASS)

static const knot_kv_t *g_kv;

void knot_cred_open(const knot_kv_t *kv)
{
    g_kv = kv;
}

static const char *key_of(size_t n, char *buf, size_t cap)
{
    snprintf(buf, cap, "wifi.ap.%u", (unsigned)n);
    return buf;
}

static bool parse(const char *text, size_t len, knot_cred_t *out)
{
    const char *tab = memchr(text, '\t', len);

    if (!tab)
        return false;

    const size_t ssid_len = (size_t)(tab - text);
    const size_t pass_len = len - ssid_len - 1u;

    /* A value that does not fit is refused whole: half a credential reconnects
     * with a password that is a prefix of the real one, which fails in a way
     * that looks like a wrong password rather than like a damaged slot. */
    if (ssid_len == 0 || ssid_len >= sizeof out->ssid || pass_len >= sizeof out->pass)
        return false;

    memcpy(out->ssid, text, ssid_len);
    out->ssid[ssid_len] = '\0';
    memcpy(out->pass, tab + 1, pass_len);
    out->pass[pass_len] = '\0';
    return true;
}

bool knot_cred_at(size_t n, knot_cred_t *out)
{
    char key[KEY_MAX];
    char text[CRED_MAX];

    if (!g_kv || n >= KNOT_CRED_SLOTS || !out)
        return false;

    int len = g_kv->get(key_of(n, key, sizeof key), text, sizeof text);

    if (len <= 0 || (size_t)len >= sizeof text)
        return false;

    return parse(text, (size_t)len, out);
}

size_t knot_cred_count(void)
{
    knot_cred_t one;
    size_t n = 0;

    while (n < KNOT_CRED_SLOTS && knot_cred_at(n, &one))
        n++;

    return n;
}

bool knot_cred_pick(size_t n, const char *manual_ssid, const char *manual_pass,
                    knot_cred_t *out)
{
    const char *pass = manual_pass ? manual_pass : "";
    const bool manual = manual_ssid && manual_ssid[0];
    bool repeated = false;

    if (!out)
        return false;

    for (size_t i = 0; i < KNOT_CRED_SLOTS; i++) {
        knot_cred_t saved;

        if (!knot_cred_at(i, &saved))
            break;

        /* Decided here rather than by looking the pair up again: one walk of
         * the list answers both questions. */
        if (manual && strcmp(saved.ssid, manual_ssid) == 0 && strcmp(saved.pass, pass) == 0)
            repeated = true;

        if (n == 0) {
            *out = saved;
            return true;
        }
        n--;
    }

    /* The pair a person typed is the one name never joined by definition: it is
     * what a fresh board is given, and what a board is moved to when its list
     * holds networks it can no longer hear. So it is last, and skipped when the
     * list already holds exactly it - an attempt that repeats the one before it
     * cannot say anything new. */
    if (!manual || repeated || n > 0)
        return false;

    memset(out, 0, sizeof *out);
    snprintf(out->ssid, sizeof out->ssid, "%s", manual_ssid);
    snprintf(out->pass, sizeof out->pass, "%s", pass);
    return true;
}

size_t knot_cred_plan(const char *manual_ssid, const char *manual_pass)
{
    knot_cred_t one;
    size_t n = 0;

    while (knot_cred_pick(n, manual_ssid, manual_pass, &one))
        n++;

    return n;
}

static bool write_slot(size_t n, const knot_cred_t *cred)
{
    char key[KEY_MAX];
    char text[CRED_MAX];
    int len = snprintf(text, sizeof text, "%s\t%s", cred->ssid, cred->pass);

    if (len <= 0 || (size_t)len >= sizeof text)
        return false;

    return g_kv->set(key_of(n, key, sizeof key), text) == 0;
}

void knot_cred_remember(const char *ssid, const char *pass)
{
    knot_cred_t held;
    size_t count = 0;
    size_t at = KNOT_CRED_SLOTS;

    if (!g_kv || !ssid || !ssid[0])
        return;

    /* One walk answers both questions: how many slots are filled, and where
     * this name already sits if it does. */
    for (size_t i = 0; i < KNOT_CRED_SLOTS; i++) {
        if (!knot_cred_at(i, &held))
            break;
        count = i + 1u;
        if (strcmp(held.ssid, ssid) == 0) {
            at = i;
            break;
        }
    }

    /* Nothing is written when the network that just answered is already at the
     * front with the same password: the same bytes again would cost a sector
     * erase and change nothing. A link that flaps would otherwise write the
     * flash once a minute for a list that never moves. */
    if (at == 0 && strcmp(held.pass, pass ? pass : "") == 0)
        return;

    /* Every entry in front of the free (or matching) slot moves down one, so a
     * slot is overwritten only after its neighbour has been copied: an
     * interrupted shift loses at most the entry being moved, never the one in
     * front of it - and the front is the one that is used. A full ring starts
     * at the last slot, which is what drops the name that has not answered in
     * the longest. */
    const size_t top = at < KNOT_CRED_SLOTS ? at
                      : (count < KNOT_CRED_SLOTS ? count : KNOT_CRED_SLOTS - 1u);

    for (size_t i = top; i > 0; i--) {
        if (!knot_cred_at(i - 1, &held))
            break;
        if (!write_slot(i, &held))
            break;
    }

    knot_cred_t mine;

    memset(&mine, 0, sizeof mine);
    snprintf(mine.ssid, sizeof mine.ssid, "%s", ssid);
    snprintf(mine.pass, sizeof mine.pass, "%s", pass ? pass : "");
    write_slot(0, &mine);
}

void knot_cred_clear(void)
{
    char key[KEY_MAX];

    if (!g_kv)
        return;

    for (size_t i = 0; i < KNOT_CRED_SLOTS; i++)
        g_kv->erase(key_of(i, key, sizeof key));
}

bool knot_cred_forget(const char *ssid)
{
    knot_cred_t held[KNOT_CRED_SLOTS];
    char key[KEY_MAX];
    size_t keep = 0;
    bool found = false;

    if (!g_kv || !ssid || !ssid[0])
        return false;

    /* The list is read whole before anything is written, because the rewrite
     * moves every entry behind the hole: writing while walking would read a slot
     * this loop had already overwritten. */
    for (size_t i = 0; i < KNOT_CRED_SLOTS && knot_cred_at(i, &held[keep]); i++) {
        if (strcmp(held[keep].ssid, ssid) == 0) {
            found = true;
            continue;
        }
        keep++;
    }

    if (!found)
        return false;

    for (size_t i = 0; i < keep; i++)
        write_slot(i, &held[i]);

    for (size_t i = keep; i < KNOT_CRED_SLOTS; i++)
        g_kv->erase(key_of(i, key, sizeof key));

    return true;
}

size_t knot_cred_text(char *out, size_t cap)
{
    knot_cred_t one;
    size_t used = 0;

    if (!out || cap == 0)
        return 0;

    out[0] = '\0';

    for (size_t i = 0; i < KNOT_CRED_SLOTS && knot_cred_at(i, &one); i++) {
        char *at = out + used;
        int len = snprintf(at, cap - used, i ? "\n%s" : "%s", one.ssid);

        /* A name that does not fit whole is not written at all: half a name in
         * an answer is a name the reader would take for a real one. */
        if (len <= 0 || (size_t)len >= cap - used) {
            *at = '\0';
            break;
        }
        used += (size_t)len;
    }

    return used;
}
