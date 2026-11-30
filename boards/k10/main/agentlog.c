#include "agentlog.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/time.h"

#include <stdio.h>
#include <string.h>

/* A boot spends about seventy driver lines before the first answer, and a turn
 * adds a hundred more, so sixty-four was a window that began in the middle of
 * the boot it was supposed to explain. Three hundred and twenty holds one
 * boot, the turn that follows it and a debug burst, and the storage is external
 * RAM, where a handshake does not look.
 *
 * The line is the cable's own (`LOG_LINE` in `io.c`): a driver line is written
 * that long, and a shorter copy here would cut the one line that says what went
 * wrong. The spare bytes are where a line cut at the source says so. */
#define LINES 320u

static struct {
    uint32_t seq;
    uint32_t at[LINES];
    uint32_t epoch[LINES];
    uint8_t level[LINES];
    char tag[LINES][KNOT_AGENTLOG_TAG];
    char text[LINES][KNOT_AGENTLOG_LINE];
} s_log KNOT_EXT_RAM_BSS;

bool k10_log_tag(const char *text, size_t len, char *out, size_t cap)
{
    if (!out || cap == 0)
        return false;
    out[0] = '\0';
    if (!text || !len)
        return false;

    size_t n = 0;

    while (n < len && n + 1u < cap) {
        unsigned char c = (unsigned char)text[n];

        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '.' || c == '-') {
            out[n++] = (char)c;
        } else if (c >= 'A' && c <= 'Z') {
            out[n++] = (char)(c - 'A' + 'a');
        } else {
            break;
        }
    }

    if (n == 0 || n >= len || text[n] != ':') {
        out[0] = '\0';
        return false;
    }
    out[n] = '\0';
    return true;
}

/* One line into the ring. A source that cut a line leaves no trace of it in the
 * copy, so the cut is marked here rather than passed off as the whole sentence.
 * The cap is a UTF-8 boundary: a CJK character split in half reads as a
 * replacement glyph on a page that is meant to be read. */
static void put(int level, const char *text, size_t len, uint32_t ms,
                uint32_t epoch, const char *tag)
{
    if (len && text[len - 1] == '\r')
        len--;
    if (!len)
        return;

    bool cut = false;

    if (len > KNOT_AGENTLOG_LINE - 4u) {   /* three bytes of … and the terminator */
        len = KNOT_AGENTLOG_LINE - 4u;
        cut = true;
        while (len > 0 && ((unsigned char)text[len] & 0xC0u) == 0x80u)
            len--;
    }

    knot_lock();

    const uint32_t seq = ++s_log.seq;
    const unsigned i = (unsigned)((seq - 1u) % LINES);

    memcpy(s_log.text[i], text, len);
    if (cut) {
        memcpy(s_log.text[i] + len, "\xE2\x80\xA6", 3);   /* … */
        len += 3;
    }
    s_log.text[i][len] = '\0';
    snprintf(s_log.tag[i], sizeof s_log.tag[i], "%s",
             tag && tag[0] ? tag : "knot");
    s_log.level[i] = (uint8_t)level;
    s_log.at[i] = ms;
    s_log.epoch[i] = epoch;

    knot_unlock();
}

/* The port's log sink. A line arrives with the newline the cable writes, and a
 * message may carry more than one line of its own (an answer logged whole). The
 * page puts one row per line, so the copy is split here: an embedded newline
 * would draw as several rows under one tag and one clock. */
static void feed(int level, const char *text, size_t len)
{
    if (!text || !len)
        return;

    const uint32_t ms = knot_time_mono_ms();
    int64_t wall = 0;
    uint32_t epoch = 0;

    if (knot_time_epoch(&wall) && wall > 0 && wall <= 0xFFFFFFFFll)
        epoch = (uint32_t)wall;

    char carried[KNOT_AGENTLOG_TAG] = "";

    while (len) {
        const char *nl = memchr(text, '\n', len);
        const size_t n = nl ? (size_t)(nl - text) : len;
        char tag[KNOT_AGENTLOG_TAG];

        /* A message may carry its own newlines (an answer logged whole). Its
         * continuation is the same module, so the first line's tag follows it
         * rather than the continuation falling into the default. */
        if (k10_log_tag(text, n, tag, sizeof tag))
            snprintf(carried, sizeof carried, "%s", tag);
        else
            snprintf(tag, sizeof tag, "%s", carried[0] ? carried : "knot");

        put(level, text, n, ms, epoch, tag);

        if (!nl)
            break;
        text = nl + 1;
        len -= n + 1u;
    }
}

void k10_agentlog_start(void)
{
    knot_log_sink(feed);
}

unsigned k10_agentlog_read(uint32_t since, knot_agentlog_t *out, unsigned cap,
                           uint32_t *cursor, bool *lost)
{
    if (cursor)
        *cursor = since;
    if (lost)
        *lost = false;
    if (!out || cap == 0)
        return 0;

    knot_lock();

    const uint32_t seq = s_log.seq;
    const uint32_t first = seq > LINES ? seq - LINES + 1u : (seq ? 1u : 0u);

    if (since == 0) {
        since = first ? first - 1u : 0u;
    } else if (first && since + 1u < first) {
        if (lost)
            *lost = true;
        since = first - 1u;
    } else if (since > seq) {
        /* A cursor from before a reset names a line this boot never wrote.
         * Starting from the newest line is the only reading that moves
         * forward; the flag says the reader lost the account it was on. */
        if (lost)
            *lost = true;
        since = seq;
    }

    unsigned n = 0;

    for (uint32_t s = since + 1u; s <= seq && n < cap; s++) {
        const unsigned i = (unsigned)((s - 1u) % LINES);

        out[n].seq = s;
        out[n].ms = s_log.at[i];
        out[n].epoch = s_log.epoch[i];
        out[n].level = s_log.level[i];
        snprintf(out[n].tag, sizeof out[n].tag, "%s", s_log.tag[i]);
        snprintf(out[n].text, sizeof out[n].text, "%s", s_log.text[i]);
        n++;
    }

    knot_unlock();

    if (cursor)
        *cursor = since + n;
    return n;
}
