/* Sampling an expression into vertices.
 *
 * The scene compiles `curve` but cannot evaluate it: an expression needs floating
 * point and a grammar, and both belong here. So this file is handed the
 * arguments, samples the whole command into a small static buffer, and answers
 * one stroke at a time as the scene asks for them - which is what keeps the
 * entries in the order the script wrote them without the scene knowing anything
 * about `sin`.
 *
 * The sampler thinks in the canonical pixels the model space is shaped like - 320
 * by 240, which is 4:3 - and the log wants model units. Every tolerance and every
 * clip stays here, and the single conversion at the door is what keeps a curve
 * square on a panel of any size: nothing below depends on the panel at all.
 */
#include "canvas/curve.h"

#include "canvas/scene.h"
#include "canvas/expr.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define W KNOT_CANVAS_WIDTH
#define H KNOT_CANVAS_HEIGHT
#define U KNOT_CANVAS_UNITS

#define PAD      12.0f   /* pixels of margin, so a stroke is not cut by the edge */
#define TOL      0.55f   /* sagitta in pixels: under this a chord is the curve */
#define DEPTH    6       /* halvings before a chord is accepted as it stands */
#define NOMINAL  40      /* intervals before any refinement, the coarsest pass */
#define SAMPLES  128     /* points the window is read from */
#define EXPR_MAX 128     /* one expression, and no more: a script is one call */
#define BUDGET   4       /* tolerance doublings before a curve is cut short */

/* A slice of the arguments: `;` already found by the scene, so no scan runs off
 * the end. */
typedef struct {
    const char *p;
    const char *end;
} span_t;

typedef struct {
    float a, b;
    char  x[EXPR_MAX];
    char  y[EXPR_MAX];
    bool  has_view;
    float view[4];
    bool  trim;
    bool  stretch;
    int   points;
    const char *tail;      /* the colour and pen after the options */
    size_t tail_len;
} head_t;

typedef struct {
    float xmin, xmax, ymin, ymax;
    float sx, sy;          /* pixels per unit, per axis */
    float ox, oy;          /* pixel origin of the window */
} map_t;

/* Where the sampling is being written, and how close to a limit it is. */
typedef struct {
    int   points, strokes, cut;
    int   cap_points;
    float tol;
    bool  open, have_last;
    float last_x, last_y;
} sink_t;

/* One command's worth of ink, whole before the scene asks for any of it. A stroke
 * boundary is where the ink left the box and came back, so a pole is two strokes
 * rather than one line through infinity. */
static knot_point_t g_ink[KNOT_CURVE_POINTS];
static uint8_t g_first[KNOT_CURVE_STROKES];
static uint8_t g_len[KNOT_CURVE_STROKES];
static int g_strokes, g_given;
static uint16_t g_colour;
static uint8_t g_pen;
static knot_curve_facts_t g_facts;

/* ---------- scanning ---------- */

static bool digit(char c) { return c >= '0' && c <= '9'; }

static void space(span_t *s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t')) {
        s->p++;
    }
}

static bool at_end(const span_t *s) { return s->p >= s->end; }

/* One run of non-space characters. An expression is one token: no spaces, so no
 * quoting and no `;` inside, which is what keeps the command language a line. */
static bool word(span_t *s, char *out, size_t cap)
{
    size_t n = 0;

    space(s);
    while (s->p < s->end && *s->p != ' ' && *s->p != '\t') {
        if (n + 1 >= cap) {
            while (s->p < s->end && *s->p != ' ' && *s->p != '\t') {
                s->p++;
            }
            return false;
        }
        out[n++] = *s->p++;
    }
    out[n] = '\0';
    return n > 0;
}

/* Digits of a decimal number. No `strtof`, so `inf` and `nan` cannot arrive as a
 * range endpoint the model did not mean. */
static bool real(span_t *s, float *out)
{
    float v = 0.0f, scale = 1.0f;
    bool negative = false, any = false;
    int i;

    space(s);
    if (!at_end(s) && (*s->p == '-' || *s->p == '+')) {
        negative = *s->p == '-';
        s->p++;
    }
    while (!at_end(s) && digit(*s->p)) {
        v = v * 10.0f + (float)(*s->p - '0');
        s->p++;
        any = true;
        if (v > 1e9f) {
            return false;
        }
    }
    if (!at_end(s) && *s->p == '.') {
        s->p++;
        for (i = 0; i < 6 && !at_end(s) && digit(*s->p); i++) {
            scale /= 10.0f;
            v += (float)(*s->p - '0') * scale;
            s->p++;
        }
        while (!at_end(s) && digit(*s->p)) {
            s->p++;
        }
        any = true;
    }
    if (!any) {
        return false;
    }
    *out = negative ? -v : v;
    return true;
}

/* Numbers, with a comma between them optional and spaces allowed anywhere.
 * `view` takes two `a,b` pairs and a model writes it as `a,b,a,b` or as
 * `a,b a,b`; where a separator sits is cosmetic, so both are read rather than
 * one being refused. */
static bool reals(span_t *s, float *out, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        space(s);
        if (i > 0 && !at_end(s) && *s->p == ',') {
            s->p++;
        }
        if (!real(s, &out[i])) {
            return false;
        }
    }
    return true;
}

/* ---------- the command ---------- */

static bool refuse(char *why, size_t cap, const char *fmt, ...)
{
    va_list ap;

    if (!why || !cap) {
        return false;
    }
    va_start(ap, fmt);
    vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return false;
}

static bool head_parse(span_t *s, head_t *h, char *why, size_t cap)
{
    char token[EXPR_MAX];
    bool seen_view = false, seen_trim = false, seen_stretch = false, seen_points = false;

    memset(h, 0, sizeof *h);
    h->points = KNOT_CURVE_POINTS;

    if (!word(s, token, sizeof token) ||
        (strcmp(token, "x") && strcmp(token, "t") && strcmp(token, "u"))) {
        return refuse(why, cap, "curve takes a variable, a range and two expressions: "
                                "curve t 0,6.28 t sin(t)");
    }

    {
        float range[2];

        if (!reals(s, range, 2)) {
            return refuse(why, cap,
                          "curve needs its range as a,b: curve t 0,6.28 t sin(t)");
        }
        h->a = range[0];
        h->b = range[1];
    }
    if (!(h->b > h->a)) {
        return refuse(why, cap, "curve range %g,%g is empty: the second number must be larger",
                      (double)h->a, (double)h->b);
    }
    if (!word(s, h->x, sizeof h->x) || !word(s, h->y, sizeof h->y)) {
        return refuse(why, cap, "curve needs x(t) and y(t), one token each with no spaces: "
                                "curve t 0,6.28 t sin(t)");
    }

    for (;;) {
        const char *save = s->p;

        if (!word(s, token, sizeof token)) {
            break;
        }
        if (!strcmp(token, "view") && !seen_view) {
            if (!reals(s, h->view, 4) || !(h->view[1] > h->view[0]) ||
                !(h->view[3] > h->view[2])) {
                return refuse(why, cap, "view takes x0,x1,y0,y1 with x0<x1 and y0<y1");
            }
            h->has_view = seen_view = true;
        } else if (!strcmp(token, "trim") && !seen_trim) {
            h->trim = seen_trim = true;
        } else if (!strcmp(token, "stretch") && !seen_stretch) {
            h->stretch = seen_stretch = true;
        } else if (!strcmp(token, "pts") && !seen_points) {
            float n;

            if (!real(s, &n) || n < 8.0f || n > (float)KNOT_CURVE_POINTS) {
                return refuse(why, cap, "pts takes a vertex count from 8 to %d",
                              KNOT_CURVE_POINTS);
            }
            h->points = (int)n;
            seen_points = true;
        } else {
            /* Not an option, so this is where the colour and pen start. */
            s->p = save;
            break;
        }
    }

    space(s);
    h->tail = s->p;
    h->tail_len = (size_t)(s->end - s->p);
    while (h->tail_len && (h->tail[h->tail_len - 1] == ' ' ||
                           h->tail[h->tail_len - 1] == '\t')) {
        h->tail_len--;
    }
    return true;
}

/* The colour and pen the command ends with, through the same table every other
 * verb uses, so `curve ... r 2` and `path ... r 2` cannot mean two things. */
static bool tail_parse(const head_t *h, uint16_t default_colour, uint16_t *colour,
                       uint8_t *pen, char *why, size_t cap)
{
    span_t s = { h->tail, h->tail + h->tail_len };
    char tok[16];

    *colour = default_colour;
    *pen = 3;
    space(&s);
    /* A token that starts with a digit or a sign is the pen, not a colour. */
    if (!at_end(&s) && !digit(*s.p) && *s.p != '-' && *s.p != '+') {
        if (!word(&s, tok, sizeof tok) || !knot_scene_colour(tok, colour)) {
            return refuse(why, cap, "no colour '%s'; use a name or #RGB", tok);
        }
        space(&s);
    }
    if (!at_end(&s)) {
        float v;

        if (!real(&s, &v) || v < (float)KNOT_CANVAS_PEN_MIN ||
            v > (float)KNOT_CANVAS_PEN_MAX) {
            return refuse(why, cap, "the pen after a curve runs %d..%d",
                          KNOT_CANVAS_PEN_MIN, KNOT_CANVAS_PEN_MAX);
        }
        *pen = (uint8_t)v;
        space(&s);
    }
    if (!at_end(&s)) {
        return refuse(why, cap,
                      "curve reads only a colour and a pen after its options");
    }
    return true;
}

/* ---------- the picture ---------- */

typedef struct {
    float t, x, y;
    bool ok;
} sample_t;

static sample_t sample_at(const head_t *h, float t)
{
    sample_t s;

    s.t = t;
    s.ok = knot_expr_eval(h->x, t, &s.x) && knot_expr_eval(h->y, t, &s.y);
    return s;
}

static void sortf(float *v, int n)
{
    int i, j;

    for (i = 1; i < n; i++) {
        const float t = v[i];

        for (j = i; j > 0 && v[j - 1] > t; j--) {
            v[j] = v[j - 1];
        }
        v[j] = t;
    }
}

/* Whether an exact span is mostly the outermost few samples. Ten is where a
 * pole sits and a curve does not: `exp` over ten units is 1.6 times its middle
 * 90%, `tan` beside a pole is hundreds of times. */
static bool span_is_a_pole(float min, float max, float p05, float p95)
{
    const float exact = max - min;
    const float middle = p95 - p05;

    if (middle <= 0.0f) {
        return false;
    }
    return exact > 10.0f * middle;
}

/* The window, read from the curve itself. Both axes: x and y are each a function
 * of the parameter, so the range of `t` says nothing about the range of `x` and a
 * circle taken from it would be painted over 0..2pi. */
static bool window_of(const head_t *h, map_t *m, char *why, size_t cap)
{
    static float xs[SAMPLES], ys[SAMPLES];
    float edge[2][2];
    int n = 0, lo, hi, i;

    for (i = 0; i < SAMPLES; i++) {
        const sample_t s =
            sample_at(h, h->a + (h->b - h->a) * (float)i / (float)(SAMPLES - 1));

        if (!s.ok) {
            continue;
        }
        xs[n] = s.x;
        ys[n] = s.y;
        n++;
    }
    if (n == 0) {
        return refuse(why, cap, "curve has no ink over %g,%g: both expressions are "
                                "undefined at every sample",
                      (double)h->a, (double)h->b);
    }
    sortf(xs, n);
    sortf(ys, n);

    /* Exact bounds are the picture: a circle is its own extent, and trimming it
     * would cut the ink itself. A pole is the exception, and it is recognisable
     * without being tested for - a few samples sitting an order of magnitude
     * outside the middle 90% are the pole, not the curve, and keeping them would
     * squash everything real into a line. */
    lo = n > 8 ? n / 20 : 0;
    hi = n > 8 ? n - 1 - n / 20 : n - 1;
    edge[0][0] = xs[0];
    edge[0][1] = xs[n - 1];
    edge[1][0] = ys[0];
    edge[1][1] = ys[n - 1];
    if (h->trim || span_is_a_pole(edge[0][0], edge[0][1], xs[lo], xs[hi])) {
        edge[0][0] = xs[lo];
        edge[0][1] = xs[hi];
    }
    if (h->trim || span_is_a_pole(edge[1][0], edge[1][1], ys[lo], ys[hi])) {
        edge[1][0] = ys[lo];
        edge[1][1] = ys[hi];
    }

    m->xmin = h->has_view ? h->view[0] : edge[0][0];
    m->xmax = h->has_view ? h->view[1] : edge[0][1];
    m->ymin = h->has_view ? h->view[2] : edge[1][0];
    m->ymax = h->has_view ? h->view[3] : edge[1][1];
    if (m->xmax - m->xmin < 1e-6f) {
        m->xmin -= 1.0f;
        m->xmax += 1.0f;
    }
    if (m->ymax - m->ymin < 1e-6f) {
        m->ymin -= 1.0f;
        m->ymax += 1.0f;
    }
    return true;
}

static void map_fit(map_t *m, const head_t *h)
{
    m->sx = (W - 2.0f * PAD) / (m->xmax - m->xmin);
    m->sy = (H - 2.0f * PAD) / (m->ymax - m->ymin);
    if (!h->stretch) {
        /* One unit the same number of pixels on both axes, so a circle is round
         * and a 45 degree line reads 45 degrees. `stretch` is for a chart whose
         * axes carry different measures and are meant to fill the box. */
        const float s = m->sx < m->sy ? m->sx : m->sy;

        m->sx = s;
        m->sy = s;
    }
    m->ox = PAD + (W - 2.0f * PAD - (m->xmax - m->xmin) * m->sx) * 0.5f;
    m->oy = PAD + (H - 2.0f * PAD - (m->ymax - m->ymin) * m->sy) * 0.5f;
}

static void to_px(const map_t *m, float dx, float dy, float *px, float *py)
{
    *px = m->ox + (dx - m->xmin) * m->sx;
    *py = m->oy + (m->ymax - dy) * m->sy;
}

/* ---------- the stroke ---------- */

/* One vertex, in the units the log speaks. A stroke opens on the first vertex it
 * is given; every later one joins it. Running out of the pool cuts the picture
 * and says so, which is the difference between a coarse curve and a wrong one. */
static void emit(sink_t *k, float px, float py, bool start)
{
    const int mx = (int)lroundf(px * (float)U / (float)W);
    const int my = (int)lroundf(py * (float)U / (float)H);

    if (k->points >= k->cap_points) {
        k->cut = 1;
        k->open = false;
        return;
    }
    if (start) {
        if (k->strokes >= KNOT_CURVE_STROKES) {
            k->cut = 1;
            k->open = false;
            return;
        }
        g_first[k->strokes] = (uint8_t)k->points;
        g_len[k->strokes] = 0;
        k->strokes++;
    }
    g_ink[k->points++] = (knot_point_t){ (int16_t)mx, (int16_t)my };
    if (k->strokes) {
        g_len[k->strokes - 1]++;
    }
}

/* Liang-Barsky: the visible part of one segment as a parameter interval. */
static bool clip(float *x1, float *y1, float *x2, float *y2, float *t0, float *t1)
{
    const float lo = 0.5f, hi_x = (float)W - 0.5f, hi_y = (float)H - 0.5f;
    float dx = *x2 - *x1, dy = *y2 - *y1, a = 0.0f, b = 1.0f;
    const float p[4] = { -dx, dx, -dy, dy };
    const float q[4] = { *x1 - lo, hi_x - *x1, *y1 - lo, hi_y - *y1 };
    int i;

    for (i = 0; i < 4; i++) {
        if (fabsf(p[i]) < 1e-6f) {
            if (q[i] < 0.0f) {
                return false;
            }
            continue;
        }
        {
            const float r = q[i] / p[i];

            if (p[i] < 0.0f) {
                if (r > b) {
                    return false;
                }
                if (r > a) {
                    a = r;
                }
            } else {
                if (r < a) {
                    return false;
                }
                if (r < b) {
                    b = r;
                }
            }
        }
    }
    if (a > b) {
        return false;
    }
    *t0 = a;
    *t1 = b;
    *x1 += a * dx;
    *y1 += a * dy;
    *x2 = *x1 + (b - a) * dx;
    *y2 = *y1 + (b - a) * dy;
    return true;
}

/* Feed one segment. Leaving the box ends the stroke and coming back starts
 * another. The midpoint check in `refine` also refuses a chord whose ends cross
 * from one vertical edge to the other while its middle remains outside. */
static void feed(sink_t *k, float ax, float ay, float bx, float by)
{
    float t0 = 0.0f, t1 = 1.0f;

    if (!clip(&ax, &ay, &bx, &by, &t0, &t1)) {
        k->open = false;
        return;
    }
    if (t0 > 1e-5f) {
        k->open = false;
    }
    if (!k->open) {
        emit(k, ax, ay, true);
        k->open = true;
    }
    /* Neighbouring chords share an endpoint, and spending a vertex on it would
     * cost a sample of the pool for nothing. */
    if (!k->have_last || fabsf(bx - k->last_x) > 0.5f || fabsf(by - k->last_y) > 0.5f) {
        emit(k, bx, by, false);
    }
    k->last_x = bx;
    k->last_y = by;
    k->have_last = true;
    if (t1 < 1.0f - 1e-5f) {
        k->open = false;
    }
}

/* How far the midpoint stands off the chord, in pixels. Asked only while both
 * ends are on the glass: an off-screen chord is not a curve to refine, it is a
 * segment to clip. */
static float gap_px(const map_t *m, const sample_t *a, const sample_t *b,
                    const sample_t *mid)
{
    float ax, ay, bx, by, mx, my, dx, dy, len;

    to_px(m, a->x, a->y, &ax, &ay);
    to_px(m, b->x, b->y, &bx, &by);
    if (ax < 0.0f || ax > (float)W || ay < 0.0f || ay > (float)H) {
        return 0.0f;
    }
    if (bx < 0.0f || bx > (float)W || by < 0.0f || by > (float)H) {
        return 0.0f;
    }
    to_px(m, mid->x, mid->y, &mx, &my);
    dx = bx - ax;
    dy = by - ay;
    len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) {
        return hypotf(mx - ax, my - ay);
    }
    return fabsf((mx - ax) * dy - (my - ay) * dx) / len;
}

static void refine(const head_t *h, const map_t *m, sample_t a, sample_t b, int depth,
                   sink_t *k)
{
    const sample_t mid = sample_at(h, 0.5f * (a.t + b.t));
    float ax, ay, bx, by, mx, my;

    if (!mid.ok) {
        k->open = false;
        return;
    }
    if (depth < DEPTH && gap_px(m, &a, &b, &mid) > k->tol) {
        if (k->points + 2 >= k->cap_points) {
            /* The chord is too coarse and there is no vertex left to split it: the
             * picture is drawn and the answer says the detail was dropped, which
             * is the difference between a coarse curve and a wrong one. */
            k->cut = 1;
        } else {
            refine(h, m, a, mid, depth + 1, k);
            refine(h, m, mid, b, depth + 1, k);
            return;
        }
    }
    to_px(m, a.x, a.y, &ax, &ay);
    to_px(m, b.x, b.y, &bx, &by);
    to_px(m, mid.x, mid.y, &mx, &my);
    if (((ay < 0.0f && by > (float)H) || (ay > (float)H && by < 0.0f)) &&
        (my < 0.0f || my > (float)H)) {
        k->open = false;
        return;
    }
    feed(k, ax, ay, bx, by);
}

static void plot(const head_t *h, const map_t *m, sink_t *k)
{
    sample_t p = sample_at(h, h->a);
    /* The coarsest pass must not already overspend the budget, so a model that
     * asked for a small `pts` gets a coarse curve rather than a cut one. */
    int intervals = k->cap_points / 2;
    int i;

    if (intervals < 4) {
        intervals = 4;
    }
    if (intervals > NOMINAL) {
        intervals = NOMINAL;
    }
    for (i = 0; i < intervals; i++) {
        const sample_t q =
            sample_at(h, h->a + (h->b - h->a) * (float)(i + 1) / (float)intervals);

        if (p.ok && q.ok) {
            refine(h, m, p, q, 0, k);
        } else {
            k->open = false;
        }
        p = q;
    }
}

/* ---------- the hook ---------- */

/* Both expressions are graded before anything is sampled: a name the engine
 * lacks is its own sentence, because a model that wrote `sinn` needs to be told
 * which half of the misspelling was wrong. */
static bool expression_ok(const char *text, char *why, size_t cap)
{
    switch (knot_expr_check(text)) {
    case KNOT_EXPR_OK:
        return true;
    case KNOT_EXPR_NAME:
        return refuse(why, cap, "curve names a function it does not have: %s", text);
    default:
        /* Multiplication is not implicit: `2t` is a typo, not a product. */
        return refuse(why, cap, "curve cannot read this as an expression: %s "
                                "(multiply with *, as in 2*t)", text);
    }
}

static bool plot_begin(const char *args, uint16_t default_colour, char *why, size_t cap)
{
    span_t s = { args, args + strlen(args) };
    head_t h;
    map_t m;
    sink_t k = { 0 };
    float tol = TOL;
    int tries;

    if (!head_parse(&s, &h, why, cap)) {
        return false;
    }
    if (!expression_ok(h.x, why, cap) || !expression_ok(h.y, why, cap)) {
        return false;
    }
    if (!tail_parse(&h, default_colour, &g_colour, &g_pen, why, cap)) {
        return false;
    }
    if (!window_of(&h, &m, why, cap)) {
        return false;
    }
    map_fit(&m, &h);

    k.cap_points = h.points;
    /* The window pass already knows roughly how many vertices this curve wants, so
     * a tolerance too fine for the budget is answered by coarsening rather than
     * by a stroke that stops halfway. */
    for (tries = 0; tries < BUDGET; tries++) {
        k.points = k.strokes = k.cut = 0;
        k.open = k.have_last = false;
        k.tol = tol;
        plot(&h, &m, &k);
        if (k.points <= k.cap_points) {
            break;
        }
        tol *= 2.0f;
    }
    if (k.strokes == 0) {
        return refuse(why, cap,
                      "curve has no ink inside its window; widen view x0,x1,y0,y1");
    }
    g_strokes = k.strokes;
    g_given = 0;
    g_facts.curves++;
    g_facts.points += k.points;
    g_facts.strokes += k.strokes;
    g_facts.cut += k.cut;
    g_facts.xmin = m.xmin;
    g_facts.xmax = m.xmax;
    g_facts.ymin = m.ymin;
    g_facts.ymax = m.ymax;
    return true;
}

static int plot_next(knot_point_t *pts, int cap, uint16_t *colour, uint8_t *pen)
{
    while (g_given < g_strokes) {
        const int i = g_given++;
        const int n = g_len[i];

        /* A stroke of one point is a place the ink grazed the edge of the box: it
         * draws nothing, and spending a shape slot on it would be a bug the model
         * could see as a phantom entry in `stat`. */
        if (n < 2) {
            continue;
        }
        if (n > cap) {
            return -1;
        }
        memcpy(pts, &g_ink[g_first[i]], (size_t)n * sizeof *pts);
        *colour = g_colour;
        *pen = g_pen;
        return n;
    }
    return 0;
}

const knot_plot_t knot_curve_plot = { plot_begin, plot_next };

void knot_curve_take(knot_curve_facts_t *out)
{
    *out = g_facts;
    memset(&g_facts, 0, sizeof g_facts);
}
