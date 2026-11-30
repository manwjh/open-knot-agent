#include "knot/vision.h"

#include "knot/log.h"

/* A build that turned the camera off: the row exists in the core's table so the
 * file that writes it does not change with a board, and the capability is never
 * observed, so the registry never offers it. This file is what keeps a board
 * with no camera from carrying the request buffers a look would need.
 *
 * The two entries still answer, because a `call look` that reaches a row the
 * registry filtered is a mistake worth naming rather than a crash. The photo
 * half answers the same way: no eye, no photographs, and every call reports
 * nothing here. */

knot_tool_rc_t knot_vision_start(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;

    static const char WHY[] = "this build has no camera";

    knot_log(KNOT_LOG_WARN, "vision: %s", WHY);
    knot_tool_emit(WHY, sizeof WHY - 1u);
    return KNOT_TOOL_FAILED;
}

knot_tool_rc_t knot_vision_poll(void *ctx)
{
    (void)ctx;
    return KNOT_TOOL_FAILED;
}

knot_tool_rc_t knot_vision_look_poll(void *ctx)
{
    (void)ctx;
    return KNOT_TOOL_FAILED;
}

knot_tool_rc_t knot_vision_open(const char *path, const char *question)
{
    (void)path;
    (void)question;
    return KNOT_TOOL_FAILED;
}

const char *knot_vision_text(void)
{
    return "this build has no camera";
}

void knot_vision_abandon(void)
{
}

void knot_vision_photo_request(void)
{
}

bool knot_vision_photo_pending(void)
{
    return false;
}

const knot_vision_option_t *knot_vision_options(unsigned *count)
{
    if (count)
        *count = 0;
    return NULL;
}

const knot_vision_option_t *knot_vision_option(const char *text, size_t len,
                                               unsigned *number)
{
    (void)text;
    (void)len;
    if (number)
        *number = 0;
    return NULL;
}

size_t knot_vision_photo_record(const char *ask, const char *rel, char *out,
                                size_t cap)
{
    (void)ask;
    (void)rel;
    (void)out;
    (void)cap;
    return 0;
}

void knot_vision_photo_poll(void)
{
}

const char *knot_vision_photo_capture(void)
{
    return NULL;
}

const char *knot_vision_photo_capture_note(void)
{
    return "this build has no camera";
}

void knot_vision_photo_pin(const char *rel)
{
    (void)rel;
}

int knot_vision_photo_index_add(const char *rel, const char *desc)
{
    (void)rel;
    (void)desc;
    return -1;
}

void knot_vision_photo_remember(const char *rel, knot_vision_photo_kind_t kind,
                                const char *text)
{
    (void)rel;
    (void)kind;
    (void)text;
}

size_t knot_vision_photo_find(const char *q, char *out, size_t cap)
{
    (void)q;
    (void)out;
    (void)cap;
    return 0;
}

knot_vision_photo_kind_t knot_vision_photo_classify(const char *raw, char *text,
                                                    size_t cap)
{
    (void)raw;
    if (text && cap)
        text[0] = '\0';
    return KNOT_VISION_PHOTO_BAD;
}
