#include "text/text.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Continuation bytes are 0b10xxxxxx: a run of them belongs to the character in
 * front of it, so stepping back over them lands on that character's lead byte. */
static bool is_continuation(unsigned char c)
{
    return (c & 0xC0) == 0x80;
}

/* How many bytes the character this lead byte starts occupies. A length the
 * lead byte does not allow is treated as one byte, so a malformed run costs a
 * single byte instead of swallowing the text behind it. */
static size_t character_width(unsigned char lead)
{
    if (lead < 0x80)
        return 1;
    if ((lead & 0xE0) == 0xC0)
        return 2;
    if ((lead & 0xF0) == 0xE0)
        return 3;
    if ((lead & 0xF8) == 0xF0)
        return 4;
    return 1;
}

size_t knot_escape_len(const char *text, size_t len)
{
    size_t n = 0;

    if (!text)
        return 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];

        switch (c) {
        case '"': case '\\': case '\n': case '\r': case '\t':
            n += 2;
            break;
        default:
            if (c >= 0x20)
                n++;
            break;
        }
    }
    return n;
}

size_t knot_text_whole(const char *text, size_t len)
{
    size_t lead = len;

    if (text == NULL || len == 0)
        return 0;

    while (lead > 0 && is_continuation((unsigned char)text[lead - 1]))
        lead--;

    if (lead == 0)
        return 0;

    /* `lead` now sits one past the last lead byte; its character ends at
     * lead - 1 + width, and only a `len` at or past that point holds all of it. */
    size_t ends = lead - 1 + character_width((unsigned char)text[lead - 1]);

    return ends <= len ? len : lead - 1;
}

bool knot_text_valid_utf8(const char *text, size_t len)
{
    if (text == NULL)
        return len == 0;

    if (len == 0)
        return true;

    if (knot_text_whole(text, len) != len)
        return false;

    for (size_t i = 0; i < len;) {
        unsigned char lead = (unsigned char)text[i];
        size_t w = character_width(lead);

        if (i + w > len)
            return false;

        for (size_t j = 1; j < w; j++) {
            if (!is_continuation((unsigned char)text[i + j]))
                return false;
        }

        i += w;
    }

    return true;
}

/* The runes that open a tool call, as the models that emit one spell them: the
 * angle bracket and the name of the thing being called. They are protocol, not
 * prose - a summary of a conversation never needs one - so the list is fixed
 * rather than guessed at from the shape of the text. */
static const char *const ENVELOPES[] = {
    "<tool",          /* <tool_call>, <tool:invoke>, <tool\xe2\x96\x81call> */
    "<function",
    "<invoke",
    "<antml:",
    "<|tool",
    "<\xef\xbd\x9c",     /* the fullwidth bars some models wrap a call in */
};

size_t knot_text_prose(const char *text, size_t len)
{
    if (text == NULL)
        return 0;

    for (size_t i = 0; i < len; i++) {
        if (text[i] != '<')
            continue;

        for (size_t m = 0; m < sizeof ENVELOPES / sizeof ENVELOPES[0]; m++) {
            size_t n = strlen(ENVELOPES[m]);

            if (i + n <= len && memcmp(text + i, ENVELOPES[m], n) == 0)
                return i;
        }
    }

    return len;
}

/* ---- the spoken part of an answer ---- */

static bool say_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void knot_text_say_span(const char *text, size_t len, size_t *start,
                        size_t *slen)
{
    size_t s = 0;
    size_t end = len;

    if (text == NULL || len == 0) {
        *start = 0;
        *slen = 0;
        return;
    }

    for (size_t i = 0; i + KNOT_SAY_OPEN_N <= len; i++) {
        if (memcmp(text + i, KNOT_SAY_OPEN, KNOT_SAY_OPEN_N) == 0) {
            s = i + KNOT_SAY_OPEN_N;
            break;
        }
    }

    for (size_t i = s; i + KNOT_SAY_CLOSE_N <= len; i++) {
        if (memcmp(text + i, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N) == 0) {
            end = i;
            break;
        }
    }

    *start = s;
    *slen = end >= s ? end - s : 0;
}

/* The whole-answer form of the same strip, in place: a reader that already has
 * the answer does not need the streaming filter's hold-back, and writing back
 * over the input is safe because the strip never grows the text. `at` and
 * `slen` are optional: they report where the say landed in what was written,
 * which only a reader that paints the two runs apart asks for. */
size_t knot_text_say_strip_marked(char *text, size_t len, size_t *at,
                                  size_t *slen)
{
    size_t r = 0;
    size_t w = 0;
    size_t say_at = 0;
    size_t say_len = 0;
    uint8_t state = 0;
    bool say_nonempty = false;
    bool emitted_break = false;

    if (text == NULL || len == 0) {
        if (at)
            *at = 0;
        if (slen)
            *slen = 0;
        return 0;
    }

    while (r < len) {
        if (state == 0) {
            if (r + KNOT_SAY_OPEN_N <= len &&
                memcmp(text + r, KNOT_SAY_OPEN, KNOT_SAY_OPEN_N) == 0) {
                r += KNOT_SAY_OPEN_N;
                state = 1;
                continue;
            }
            if (r + KNOT_SAY_CLOSE_N <= len &&
                memcmp(text + r, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N) == 0) {
                /* A close with no open: the words before it are the run, which
                 * is the span `knot_text_say_span` gives the speaker. The
                 * output does not change - no newline is owed, because the
                 * strip never stood one here - only what it reports. */
                if (say_len == 0) {
                    say_at = 0;
                    say_len = w;
                }
                r += KNOT_SAY_CLOSE_N;
                state = 2;
                continue;
            }
        } else if (state == 1) {
            if (r + KNOT_SAY_CLOSE_N <= len &&
                memcmp(text + r, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N) == 0) {
                r += KNOT_SAY_CLOSE_N;
                state = 2;
                continue;
            }
        }

        char ch = text[r];

        if (state == 1) {
            if (!say_nonempty && !say_blank(ch))
                say_nonempty = true;
            if (say_len == 0)
                say_at = w;
            say_len++;
            text[w++] = ch;
            r++;
            continue;
        }

        if (state == 2 && !emitted_break) {
            if (say_nonempty) {
                if (say_blank(ch)) {
                    r++;
                    continue;
                }
                text[w++] = '\n';
                emitted_break = true;
            } else {
                emitted_break = true;
            }
        }

        text[w++] = ch;
        r++;
    }

    text[w] = '\0';

    if (at)
        *at = say_len ? say_at : 0;
    if (slen)
        *slen = say_len;
    return w;
}

/* The strip alone, for the readers that only need the words. */
size_t knot_text_say_strip(char *text, size_t len)
{
    return knot_text_say_strip_marked(text, len, NULL, NULL);
}

/* Whether the held bytes are exactly `tag`, or are its non-empty proper
 * prefix - the one case a feed must wait for the next byte before deciding. */
static bool pend_is(const knot_text_say_filter_t *f, const char *tag, size_t n)
{
    return f->pend_n == n && memcmp(f->pend, tag, n) == 0;
}

static bool pend_prefix(const knot_text_say_filter_t *f, const char *tag,
                        size_t n)
{
    return f->pend_n > 0 && f->pend_n < n &&
           memcmp(f->pend, tag, f->pend_n) == 0;
}

/* One byte that is not part of a tag. The speaker keeps only the say; the
 * panel keeps everything and stands one newline between the say and the
 * detail that follows it. */
static size_t say_emit_one(knot_text_say_filter_t *f, char ch, char *out)
{
    if (f->mode == KNOT_SAY_SPEAK) {
        if (f->state == 2)
            return 0;
        out[0] = ch;
        return 1;
    }

    if (f->state == 1) {
        if (!f->say_nonempty && !say_blank(ch))
            f->say_nonempty = true;
        out[0] = ch;
        return 1;
    }

    if (f->state == 2 && !f->emitted_break) {
        if (f->say_nonempty) {
            if (say_blank(ch))
                return 0;   /* the detail's own blank is the gap */
            out[0] = '\n';
            out[1] = ch;
            f->emitted_break = true;
            return 2;
        }
        f->emitted_break = true;   /* an empty say leaves no gap */
    }

    out[0] = ch;
    return 1;
}

/* In state 0 a close ends the say at once - a model that wrote `</say>` but not
 * the open still meant "the detail starts here". */
static size_t say_drain(knot_text_say_filter_t *f, char *out, bool eof)
{
    size_t w = 0;

    while (f->pend_n > 0) {
        if (f->state == 0) {
            if (pend_is(f, KNOT_SAY_OPEN, KNOT_SAY_OPEN_N)) {
                f->state = 1;
                f->pend_n = 0;
                continue;
            }
            if (pend_is(f, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N)) {
                f->state = 2;
                f->pend_n = 0;
                continue;
            }
            if (!eof &&
                (pend_prefix(f, KNOT_SAY_OPEN, KNOT_SAY_OPEN_N) ||
                 pend_prefix(f, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N)))
                break;
        } else if (f->state == 1) {
            if (pend_is(f, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N)) {
                f->state = 2;
                f->pend_n = 0;
                continue;
            }
            if (!eof && pend_prefix(f, KNOT_SAY_CLOSE, KNOT_SAY_CLOSE_N))
                break;
        }

        char ch = f->pend[0];
        memmove(f->pend, f->pend + 1, f->pend_n - 1);
        f->pend_n--;
        w += say_emit_one(f, ch, out + w);
    }

    return w;
}

void knot_text_say_filter_init(knot_text_say_filter_t *f, uint8_t mode)
{
    memset(f, 0, sizeof *f);
    f->mode = mode;
}

size_t knot_text_say_filter_feed(knot_text_say_filter_t *f, const char *in,
                                 size_t len, char *out)
{
    size_t w = 0;

    if (in == NULL || len == 0)
        return 0;

    for (size_t i = 0; i < len; i++) {
        f->pend[f->pend_n++] = in[i];
        w += say_drain(f, out + w, false);
    }

    return w;
}

size_t knot_text_say_filter_finish(knot_text_say_filter_t *f, char *out)
{
    return say_drain(f, out, true);
}
