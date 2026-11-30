#include "knot/translate.h"

#include "knot/log.h"

/* A build that turned the speech path off. The page can still be named; it
 * cannot hear a sentence or ask for one. */

static const char WHY[] = "this build has no speech path";

bool knot_translate_on(void)
{
    return false;
}

const char *knot_translate_lang_own(void)
{
    return "";
}

const char *knot_translate_lang_other(void)
{
    return "";
}

bool knot_translate_lang_own_set(const char *name)
{
    (void)name;
    return false;
}

bool knot_translate_lang_own_request(const char *name)
{
    (void)name;
    return false;
}

bool knot_translate_lang_other_set(const char *name)
{
    (void)name;
    return false;
}

void knot_translate_start(void)
{
    knot_log(KNOT_LOG_WARN, "translate: %s", WHY);
}

void knot_translate_stop(void)
{
}

void knot_translate_interrupt(void)
{
}

void knot_translate_resume(void)
{
}

void knot_translate_clear(void)
{
}

bool knot_translate_listening(void)
{
    return false;
}

bool knot_translate_settling(void)
{
    return false;
}

bool knot_translate_input(bool on)
{
    (void)on;
    return false;
}

void knot_translate_hear(const char *text, size_t n, bool final)
{
    (void)text;
    (void)n;
    (void)final;
}

bool knot_translate_type(const char *text, size_t n)
{
    (void)text;
    (void)n;
    return false;
}

void knot_translate_poll(void)
{
}

int knot_translate_side_rows(int side)
{
    (void)side;
    return 0;
}

size_t knot_translate_side_row(int side, int from_oldest, char *src,
                               size_t src_cap, char *dst, size_t dst_cap)
{
    (void)side;
    (void)from_oldest;

    if (src && src_cap)
        src[0] = '\0';
    if (dst && dst_cap)
        dst[0] = '\0';
    return 0;
}

bool knot_translate_side_fault(int side, int from_oldest)
{
    (void)side;
    (void)from_oldest;
    return false;
}

knot_translate_source_t knot_translate_side_source(int side, int from_oldest)
{
    (void)side;
    (void)from_oldest;
    return KNOT_TRANSLATE_VOICE;
}

int knot_translate_side_seq(int side, int from_oldest)
{
    (void)side;
    (void)from_oldest;
    return -1;
}

int knot_translate_rows(void)
{
    return 0;
}

size_t knot_translate_row(int from_oldest, char *src, size_t src_cap,
                          char *dst, size_t dst_cap)
{
    (void)from_oldest;

    if (src && src_cap)
        src[0] = '\0';
    if (dst && dst_cap)
        dst[0] = '\0';
    return 0;
}

bool knot_translate_fault(int from_oldest)
{
    (void)from_oldest;
    return false;
}

knot_translate_source_t knot_translate_source(int from_oldest)
{
    (void)from_oldest;
    return KNOT_TRANSLATE_VOICE;
}

int knot_translate_side(int from_oldest)
{
    (void)from_oldest;
    return KNOT_TRANSLATE_A;
}

int knot_translate_seq(int from_oldest)
{
    (void)from_oldest;
    return -1;
}

int knot_translate_active(void)
{
    return KNOT_TRANSLATE_A;
}

bool knot_translate_say_toggle(void)
{
    return false;
}

size_t knot_translate_hearing(char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    return 0;
}

int knot_translate_hearing_side(void)
{
    return KNOT_TRANSLATE_B;
}
