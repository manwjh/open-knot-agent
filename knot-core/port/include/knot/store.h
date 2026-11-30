#ifndef KNOT_STORE_H
#define KNOT_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Two media behind one interface: the internal flash, as one LittleFS volume,
 * and the optional TF card, which is where routing sends `voice/`, `inbox/`,
 * `session/` and `tmp/`. The journal stays on flash: the memory has to answer
 * when the card is out, and the card is the one medium that leaves.
 *
 * Two shapes live on the flash volume, and they are different on purpose:
 *
 *   the journal   appended to, addressed by byte offset, framed and checksummed
 *                 by `records.c`, because it is a log that a power cut may cut
 *   named files   written by one owner: the three files that say who the agent
 *                 is, the two the firmware renders, and whatever a tool writes
 *
 * A named file has one writer. A writer that cannot afford to leave a half
 * file behind writes a temporary name and renames it - the session archive is
 * the caller that does - and `knot_file_committed` is how it checks that the
 * medium really holds what the stream wrote. */
typedef struct knot_store knot_store_t;

/* The volume, mounted on first call and remembered: NULL means this build cannot
 * reach its own flash, which is a board that does not run. */
knot_store_t *knot_store_open(void);

/* Where the volume lives in the file tree. */
const char *knot_store_root(void);

/* The journal's file name inside that root. A file tool must not take it. */
const char *knot_store_journal_name(void);

/* Append a typed record. Returns its payload offset, or -1. */
long knot_store_append(knot_store_t *s, uint32_t type, const char *bytes, size_t len);

/* Append bytes with no framing, for a body whose own index carries its length
 * and CRC. Returns the offset they start at, or -1. */
long knot_store_append_raw(knot_store_t *s, const char *bytes, size_t len);

/* Returns bytes read, or -1. */
long knot_store_read(knot_store_t *s, long off, char *out, size_t cap);

/* One record by the offset of its payload, for a layer that kept that offset
 * instead of walking the volume from the front. Returns the payload length and
 * names its type; copies up to `cap` of the payload into `out`, so a reader that
 * only wants the length passes no buffer. -1 when nothing that reads as a record
 * sits there. */
long knot_store_record(knot_store_t *s, long off, uint32_t *type, char *out,
                       size_t cap);

/* Offset one past the last byte written. */
long knot_store_tail(knot_store_t *s);

/* Write `len` bytes at an offset the journal already owns, without moving the
 * tail past what is written. The journal is append-only except for the one
 * compaction a release performs: it keeps the session's nodes and drops its
 * turns, and rewriting the kept frames in place is what makes that a copy
 * rather than a second file. Answers `len`, or -1. A caller that rewrites
 * anything must truncate to the new end afterwards; the truncation is what
 * commits. */
long knot_store_write(knot_store_t *s, long off, const char *bytes, size_t len);

/* Drop everything from `off` to the tail, so a record cut short by a power loss
 * does not sit in front of the next one. */
int knot_store_truncate(knot_store_t *s, long off);

/* Visit every whole record from the start, oldest first. The framing and its
 * checksum are the volume's business, so the index is rebuilt without knowing
 * either. Returns the offset where the volume ends in a torn record, or -1 when
 * every record read whole. */
typedef bool (*knot_store_visit_t)(long off, uint32_t type, uint32_t len, void *user);
long knot_store_scan(knot_store_t *s, knot_store_visit_t visit, void *user);

int knot_store_stats(knot_store_t *s, uint32_t *used, uint32_t *total);

/* A named file, open for reading where it lies. The name is a path inside the
 * volume, `prompt/SOUL.md` rather than an absolute path, so that a layer above
 * never has to know where the volume is mounted. The prompt's files are read a
 * request at a time rather than held, so the handle is opened when the system
 * message is assembled and dropped when the request has gone. */
typedef struct knot_file knot_file_t;

/* NULL when the file is not there. */
knot_file_t *knot_file_open(const char *path);
long knot_file_size(knot_file_t *f);

/* Bytes at `off`, up to `cap`. The answer is short only at the end of the file,
 * and negative when the read failed. */
long knot_file_read(knot_file_t *f, long off, void *out, size_t cap);
void knot_file_close(knot_file_t *f);

/* Write a file. The name is truncated first, so a cut inside the call can leave
 * it short; a caller that needs whole-or-nothing writes a temporary name and
 * renames it (`knot_file_rename`). Returns the bytes written, or -1. The parent
 * directory is the caller's to make; `knot_file_mkdir` is the call. */
long knot_file_write(const char *path, const void *bytes, size_t len);

/* Add to a named file, creating it when it is not there. The parent directory is
 * the caller's to make. Returns the bytes added, or -1 - and a medium that
 * cannot hold all of them refuses the call rather than leaving half a record
 * that reads as whole: a reader of an appended file has no other length to
 * compare against. This is the shape a stream that arrives in pieces needs; the
 * caller keeps no copy of what it has already handed over. */
long knot_file_append(const char *path, const void *bytes, size_t len);

/* Hands a file being written its next bytes. Writes up to `cap` into `out` and
 * answers how many it wrote; zero ends the file. The caller keeps the state, so a
 * file larger than RAM still arrives whole. */
typedef size_t (*knot_file_fill_t)(void *user, char *out, size_t cap);

long knot_file_write_stream(const char *path, knot_file_fill_t fill, void *user);

/* Make a directory inside the volume, and answer whether it is there afterwards.
 * A medium with no directories answers true: every name it holds is already a
 * leaf. */
bool knot_file_mkdir(const char *name);

/* Whether a name inside the volume is there: a file of any length, or a
 * directory. */
bool knot_file_exists(const char *name);

/* How long the medium itself says a name is, read from the directory entry
 * rather than from an open handle. A file whose bytes are still in a write cache
 * is longer to a reader than it is to the medium, and that difference is exactly
 * what a power cut takes back. -1 when the name is not there. */
long knot_file_committed(const char *name);

/* Rename a file inside the volume, and answer 0 when the name moved. A
 * destination that already exists is the caller's mistake rather than a
 * replace: both filesystems this port meets treat it differently, and a writer
 * that wants both names never proposes one. The session archive is the caller:
 * it writes a `.tmp` name and renames it, so a file at its real name is a file
 * that reached the directory entry whole. */
int knot_file_rename(const char *from, const char *to);

/* Remove a file, or a directory that is already empty. Answers whether the name
 * is gone afterwards - a name that was never there counts as gone, which is what
 * lets a wipe run over a tree it is half-way through deleting. */
bool knot_file_remove(const char *name);

/* Visit the names directly inside `dir`, one level, without `.` or `..`. The
 * callback answers whether to keep walking. Returns how many were visited, or
 * -1 when the directory itself could not be read. A caller that removes what it
 * visits collects the names first and removes them after the walk: FATFS and
 * LittleFS both leave a directory scan halfway when the entry under it goes. */
typedef bool (*knot_file_visit_t)(const char *name, void *user);

int knot_file_each(const char *dir, knot_file_visit_t visit, void *user);

#endif
