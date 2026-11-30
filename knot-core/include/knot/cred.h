#ifndef KNOT_CRED_H
#define KNOT_CRED_H

#include <stdbool.h>
#include <stddef.h>

#include "knot/settings.h"

/* The networks this board has joined, so a board that moves between a desk and
 * an office does not have to be provisioned again each time it does.
 *
 * Five slots, most recent first. The limit is not about space: it is what turns
 * "remember every network for ever" into a ring, where the next name that works
 * evicts the one that has not answered in the longest. A device that sits on a
 * desk lives in one or two networks, and the fifth slot is already history.
 *
 * The provisioned pair (`wifi.ssid` / `wifi.pass`) is not in here and is not
 * counted. It is what a person typed, it is the fallback for a name this board
 * has never joined, and it is tried after the list. */

/* 802.11 fixes both widths, so they are the protocol's rather than this file's. */
#define KNOT_CRED_SSID 33u   /* 32 bytes and a terminator */
#define KNOT_CRED_PASS 65u   /* 64 bytes and a terminator */

#define KNOT_CRED_SLOTS 5u

typedef struct {
    char ssid[KNOT_CRED_SSID];
    char pass[KNOT_CRED_PASS];
} knot_cred_t;

/* The medium, which is the same one the settings were given: the list is stored
 * beside them, and a wipe that clears one has to be able to clear both. */
void knot_cred_open(const knot_kv_t *kv);

/* The `n`-th saved network, 0 being the most recent. False when there are not
 * that many: the slots are kept without holes, so the first empty one ends the
 * list. */
bool knot_cred_at(size_t n, knot_cred_t *out);

/* How many are held. */
size_t knot_cred_count(void);

/* The candidate at `n` in the order the board tries them: the saved list in
 * ring order, then the provisioned pair.
 *
 * The front of the ring is the network that answered last, so the first attempt
 * after a boot is the one most likely to answer again - a board carried from
 * one place to another spends its first second on the network it actually left,
 * not on the one somebody typed months ago. The provisioned pair is the
 * fallback: it is the one name that was never joined here, because a name only
 * enters the ring by answering.
 *
 * A provisioned pair identical to a saved one is skipped rather than repeated;
 * a saved pair for the same name with a *different* password is kept, because
 * that is the entry a mistyped password change is rescued from. */
bool knot_cred_pick(size_t n, const char *manual_ssid, const char *manual_pass,
                    knot_cred_t *out);

/* How many candidates `knot_cred_pick` has. */
size_t knot_cred_plan(const char *manual_ssid, const char *manual_pass);

/* Move a network that just answered to the front, dropping the oldest when the
 * ring is full. A name already in the list is replaced rather than repeated, so
 * a changed password overwrites the one that will never work again. */
void knot_cred_remember(const char *ssid, const char *pass);

/* Drop one name and close the hole behind it, so the slots stay contiguous and
 * "the first empty one ends the list" stays true. False when the name was not
 * there: forgetting twice is a person being sure, not a failure to report. */
bool knot_cred_forget(const char *ssid);

/* The list as names in the order they are tried, one per line, and how many
 * bytes that took (0 when nothing is saved). Passwords are never rendered: this
 * is what a cable may ask about, and a secret that can be read out is not one. */
size_t knot_cred_text(char *out, size_t cap);

/* Forget every saved network. A wipe asks for this: a board that still hands
 * out a remembered address has not been wiped. */
void knot_cred_clear(void);

#endif
