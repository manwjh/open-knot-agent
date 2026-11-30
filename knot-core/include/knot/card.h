#ifndef KNOT_CARD_H
#define KNOT_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The directory tree on internal flash and the TF card, completed once per boot.
 * Each name is created if absent and left alone if present. A policy file past
 * the cap that keeps it in a request is put back to the firmware copy, because
 * a file the audit omits is not the policy in force. No stamp file: the tree
 * is its own proof of completeness.
 *
 * Everything here touches a directory, so it lives beside `fstool.c` rather than
 * in the core, which the host suite links without a filesystem. */

/* What one pass found and what it had to make. A verdict, not an error. */
typedef struct {
    uint8_t dirs_made;
    uint8_t dirs_found;
    uint8_t files_made;
    bool    card;         /* the TF volume answered: its directories were walked */
    bool    read_only;    /* a directory on a mounted volume refused */
    uint32_t ms;
} knot_card_verdict_t;

/* Complete declared data directories on both mounts. `root` is ignored: paths are
 * card-relative and routed by prefix. A card that is not there leaves only its own
 * directories missing; the internal flash tree is completed regardless, so this
 * cannot fail - what it could not do it reports in `out`. */
void knot_card_init(const char *root, knot_card_verdict_t *out);

/* TF-side directories only (`voice/`, `inbox/`, `session/`, `tmp/`,
 * `photos/`). */
int knot_card_sd_init(knot_card_verdict_t *out);

/* The verdict as the tail of one log line: `initialised, 6 dirs, 12 ms` when
 * directories were created, or `ready, 6 dirs` when the tree was already there. */
int knot_card_verdict_text(const knot_card_verdict_t *v, char *out, size_t cap);

/* ---- the TF card ---- */

/* The removable medium. Four calls and one fact, and a board without a slot
 * compiles the same four against a backend that answers "no".
 *
 * There is no card-detect line to subscribe to. On the boards that have this
 * slot the socket's CD pin is wired to ground, so an insertion is not an event
 * anything can wait on: the only question a caller can ask is "is it there
 * now", and the answer comes from trying. That is why `mount` is a verb rather
 * than a consequence of boot, and why asking twice is safe - the second call
 * answers from the state the first one left.
 *
 * `root` is the mount point the board chose, so the path a board mounts and the
 * path a tool opens are one value. NULL when no medium is mounted. */
bool knot_sd_mount(void);

/* Give the medium back: unmount, and forget the card so the next `mount` starts
 * from a cold slot. Refused - and said in the note - while a file is still
 * open on it, because a FAT unmounted under a writer is a volume that lies
 * about what it holds. Safe to call when nothing is mounted.
 *
 * This exists because a card is the one medium that leaves. A person who pulls
 * it without this has taken it from under an open write; a person who tells the
 * board first gets a clean volume. */
void knot_sd_unmount(void);

bool knot_sd_ready(void);
const char *knot_sd_root(void);

/* The sentence a person needs: what the last mount, unmount or format answered,
 * in words that tell "there is no card here" from "there is one and this board
 * cannot read it". Empty before the first attempt. */
const char *knot_sd_note(void);

/* The clock the card settled on, in kHz, or 0 while nothing is mounted. A card
 * that answers at the top speed is not the same part as one that had to be
 * negotiated down, and the difference is the only warning a board gets before
 * writes start failing in the field. */
unsigned knot_sd_khz(void);

/* FAT format the volume and recreate its directory tree. Needs a card; the
 * mount is reopened afterwards so the tree is built on the volume that was just
 * written, not on the one that was read. Refused while the card is held. */
bool knot_sd_format(void);

/* ---- the card as a block device ------------------------------------------
 *
 * A caller that speaks 512-byte sectors - the USB drive is the one this was
 * written for - needs the medium and not the filesystem. Two things make that a
 * state rather than a call: the card must stay initialised (so the sectors can
 * be reached) while the FAT is gone (so nobody else is writing it), and the
 * board must know it, because a second mount on a card somebody else owns
 * corrupts both views.
 *
 * So the module has a third state, and one owner at a time:
 *
 *   unmounted --mount--> mounted --unmount--> unmounted
 *        \                                      /
 *         `--------- hold --> held --> release -'
 *
 * While held, `knot_sd_mount` refuses: the FAT would be a second writer to a
 * volume the caller has been handed. `hold` takes the card from either of the
 * other states - it unmounts a mounted volume (refusing if a handle is open,
 * with the reason in the note) and initialises one that was never mounted - so a
 * caller does not have to know which state it found.
 *
 * The geometry is the card's own, not the filesystem's: `knot_sd_sectors` is
 * what the medium reports, which is what a block caller has to publish. A
 * mounted FAT's free space is a different number and a different question. */

/* Take the card for block access. False when there is no card, when a mounted
 * volume has a file open on it, or when the card will not initialise; the note
 * says which. Holding a card that is already held succeeds and changes nothing. */
bool knot_sd_hold(void);

/* Give it back. The next `knot_sd_mount` initialises the card afresh, which is
 * also what re-reads a volume the borrower wrote. A no-op when nothing is held. */
void knot_sd_release(void);

/* Whether the card is lent out. `knot_sd_mount` answers false while it is. */
bool knot_sd_held(void);

/* The medium's geometry, as the card reports it: bytes per sector, and how many
 * sectors there are. Zero while nothing is held. */
uint32_t knot_sd_sector_size(void);
uint32_t knot_sd_sectors(void);

/* Raw sectors, only while held. `lba` is counted from the start of the medium;
 * a read or write that would leave it is refused rather than clipped. Both
 * answer the number of sectors moved, or -1. */
int knot_sd_read(uint32_t lba, void *buf, uint32_t count);
int knot_sd_write(uint32_t lba, const void *buf, uint32_t count);

/* Put the buffered write on the volume and close it, so the medium is whole
 * before something acts on it as a whole - a format, a wipe, a mount change.
 * Reads and appends go through it on their own, so a caller only needs it when
 * the file itself is what is about to change.
 *
 * It lives here rather than with the file tool because the card's own backend is
 * one of its callers: a backend talks to the contract, never to a tool's private
 * header. */
bool knot_card_settle(void);

#endif
