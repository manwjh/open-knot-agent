#include "knot/view.h"

#include "knot/log.h"
#include "knot/app.h"

#include <string.h>

/* The panel is switched off in this build: no grid, no font, no task, and every
 * call a board makes is a no-op. The app keeps the same boot either way, which
 * is the point of building this file only when the answer is "no screen". */

void knot_view_logo_bind(void)
{
}

void knot_view_store(const knot_kv_t *kv)
{
    (void)kv;
}

int knot_view_scale(void)
{
    return 1;
}

int knot_view_scale_set(int scale)
{
    (void)scale;
    return -1;
}

void knot_view_scale_reset(void)
{
}

int knot_view_start(knot_view_sense_t sense)
{
    (void)sense;

    knot_log(KNOT_LOG_DEBUG, "panel: not built in");
    return -1;
}

int knot_view_face(const char *name)
{
    (void)name;
    return -1;
}

int knot_view_face_register(const knot_face_t *face)
{
    (void)face;
    return -1;
}

int knot_view_face_set(const char *name)
{
    if (knot_app_owns(name))
        return knot_app_set(name);
    return -1;
}

const char *knot_view_face_names(void)
{
    return "";
}

void knot_view_wifi_sense(knot_view_wifi_t sense)
{
    (void)sense;
}

int knot_view_provision_open(const knot_view_provision_t *info)
{
    (void)info;
    return -1;
}

void knot_view_provision_update(const knot_view_provision_t *info)
{
    (void)info;
}

void knot_view_provision_close(void)
{
}

void knot_view_pairing_qr(const uint8_t *matrix, int side)
{
    (void)matrix;
    (void)side;
}

size_t knot_view_describe(char *out, size_t cap)
{
    static const char face[] = "none";
    size_t n = sizeof face - 1;

    if (!out || cap == 0)
        return 0;
    if (n > cap - 1)
        n = cap - 1;

    memcpy(out, face, n);
    out[n] = '\0';
    return n;
}

int knot_view_canvas_front(char *why, size_t cap)
{
    (void)why;
    (void)cap;
    return -1;
}

bool knot_view_picture_front(void)
{
    return false;
}

int knot_view_canvas_on_glass(char *why, size_t cap)
{
    (void)why;
    (void)cap;
    return -1;
}

void knot_view_input(const char *text, size_t len)
{
    (void)text;
    (void)len;
}

void knot_view_menu(const char *text, size_t len)
{
    (void)text;
    (void)len;
}

void knot_view_keys(unsigned edges, unsigned held)
{
    (void)edges;
    (void)held;
}

void knot_view_key_emit(unsigned key, knot_key_gesture_t gesture)
{
    (void)key;
    (void)gesture;
}

void knot_view_frame(const char *t, const char *v, size_t len)
{
    (void)t;
    (void)v;
    (void)len;
}

void knot_view_say_mark(size_t at, size_t len)
{
    (void)at;
    (void)len;
}

void knot_view_note(const char *text)
{
    (void)text;
}

void knot_view_hear(const char *text, size_t n)
{
    (void)text;
    (void)n;
}

void knot_view_canvas_question(const char *text, size_t len)
{
    (void)text;
    (void)len;
}

void knot_view_touch(void)
{
}

/* A photograph needs a face to be a row of: a build with no panel keeps the
 * picture on the card and has no row to put it in. */
int knot_view_photo(const char *label, const uint16_t *rgb, int w, int h)
{
    (void)label;
    (void)rgb;
    (void)w;
    (void)h;
    return -1;
}

bool knot_view_item(size_t from_newest, knot_view_row_t *out)
{
    (void)from_newest;

    if (out)
        memset(out, 0, sizeof *out);
    return false;
}

bool knot_view_photo_pinned(int *id, int *w, int *h)
{
    (void)id;
    (void)w;
    (void)h;
    return false;
}

const uint16_t *knot_view_photo_pixels(int *w, int *h)
{
    (void)w;
    (void)h;
    return NULL;
}

bool knot_view_streamed(void)
{
    return false;
}

void knot_view_present(void)
{
}

int knot_view_row(char *out, size_t cap, int row)
{
    (void)out;
    (void)cap;
    (void)row;
    return -1;
}

int knot_view_cell_ink(int row, int col)
{
    (void)row;
    (void)col;
    return -1;
}
