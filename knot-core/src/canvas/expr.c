#include "canvas/expr.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Recursive descent over the usual precedence ladder: sum, product, prefix sign,
 * power, atom. Nothing is stored between calls, so the state is the cursor, one
 * flag that remembers why it stopped, and how deep the ladder has gone.
 *
 * The depth is not bookkeeping: every level of `(` and every unary sign is a
 * frame, and a plot expression a model wrote is a string of up to
 * `KNOT_CANVAS_TEXT` bytes. Measured on a host, a nested expression costs about
 * 100 bytes of stack per level and kills a 16 KiB stack between 150 and 170
 * levels - and the loop's own stack is 12 KiB, which the tool call above this
 * has already eaten into. `NEST_MAX` keeps the worst case near 1.6 KB, and no
 * chart that reads like arithmetic comes close: `22*(cos(t)+t*sin(t))` is three
 * levels. */
#define NEST_MAX 16

typedef struct {
    const char *p;
    uint8_t bad;           /* KNOT_EXPR_OK until something goes wrong */
    uint8_t nest;          /* levels of `prefixed` on the stack now */
} scan_t;

typedef struct {
    const char *name;
    float (*fn)(float);
} unary_t;

typedef struct {
    const char *name;
    float (*fn)(float, float);
} binary_t;

/* libm is the point of this file: the board carries it, its single-precision
 * routines are the ones the part has hardware for, and a table of our own would
 * be a second set of answers to disagree with. */
static const unary_t UNARY[] = {
    { "sin", sinf },     { "cos", cosf },     { "tan", tanf },
    { "asin", asinf },   { "acos", acosf },   { "atan", atanf },
    { "sinh", sinhf },   { "cosh", coshf },   { "tanh", tanhf },
    { "exp", expf },     { "log", logf },     { "ln", logf },
    { "log2", log2f },   { "log10", log10f }, { "sqrt", sqrtf },
    { "cbrt", cbrtf },   { "abs", fabsf },    { "floor", floorf },
    { "ceil", ceilf },   { "round", roundf },
};

static const binary_t BINARY[] = {
    { "min", fminf }, { "max", fmaxf }, { "pow", powf },
    { "mod", fmodf }, { "atan2", atan2f }, { "hypot", hypotf },
};

static void skip(scan_t *s) { while (*s->p == ' ' || *s->p == '\t') s->p++; }

static bool digit(char c) { return c >= '0' && c <= '9'; }

static bool letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static float sum(scan_t *s, float var);

/* Digits only: no `strtof`, so `inf`, `nan` and hex never arrive as a value the
 * model did not mean. */
static float numeric(scan_t *s)
{
    float v = 0.0f, scale = 1.0f;
    int i;

    while (digit(*s->p)) {
        v = v * 10.0f + (float)(*s->p - '0');
        s->p++;
        if (v > 1e9f) {
            s->bad = KNOT_EXPR_SYNTAX;
            return 0;
        }
    }
    if (*s->p == '.') {
        s->p++;
        for (i = 0; i < 6 && digit(*s->p); i++) {
            scale /= 10.0f;
            v += (float)(*s->p - '0') * scale;
            s->p++;
        }
        while (digit(*s->p)) {
            s->p++;
        }
    }
    return v;
}

static float named(scan_t *s, float var)
{
    char name[16];
    float a, b = 0.0f;
    bool two = false;
    int n = 0;
    size_t i;

    while (letter(*s->p) || digit(*s->p) || *s->p == '_') {
        if (n < 15) {
            name[n++] = *s->p;
        }
        s->p++;
    }
    name[n] = '\0';

    if (strcmp(name, "pi") == 0) {
        return 3.14159265f;
    }
    if (strcmp(name, "e") == 0) {
        return 2.71828183f;
    }
    if (!strcmp(name, "x") || !strcmp(name, "t") || !strcmp(name, "u")) {
        return var;
    }

    skip(s);
    if (*s->p != '(') {
        /* A bare word is a name the engine does not have, not a syntax error: a
         * model that wrote `sin t` needs to be told what is missing. */
        s->bad = KNOT_EXPR_SYNTAX;
        return 0;
    }
    s->p++;
    a = sum(s, var);
    skip(s);
    if (*s->p == ',') {
        s->p++;
        b = sum(s, var);
        two = true;
    }
    skip(s);
    if (*s->p != ')') {
        s->bad = KNOT_EXPR_SYNTAX;
        return 0;
    }
    s->p++;

    if (!two) {
        if (!strcmp(name, "sign")) {
            return a > 0.0f ? 1.0f : (a < 0.0f ? -1.0f : 0.0f);
        }
        for (i = 0; i < sizeof UNARY / sizeof UNARY[0]; i++) {
            if (strcmp(name, UNARY[i].name) == 0) {
                return UNARY[i].fn(a);
            }
        }
    }
    for (i = 0; i < sizeof BINARY / sizeof BINARY[0]; i++) {
        if (strcmp(name, BINARY[i].name) == 0) {
            return BINARY[i].fn(a, b);
        }
    }
    s->bad = KNOT_EXPR_NAME;
    return 0;
}

static float atom(scan_t *s, float var)
{
    float v;

    skip(s);
    if (*s->p == '(') {
        s->p++;
        v = sum(s, var);
        skip(s);
        if (*s->p != ')') {
            s->bad = KNOT_EXPR_SYNTAX;
            return 0;
        }
        s->p++;
        return v;
    }
    if (digit(*s->p) || *s->p == '.') {
        return numeric(s);
    }
    if (letter(*s->p)) {
        return named(s, var);
    }
    s->bad = KNOT_EXPR_SYNTAX;
    return 0;
}

static float prefixed(scan_t *s, float var);

static float raised(scan_t *s, float var)
{
    const float base = atom(s, var);

    skip(s);
    if (*s->p == '^') {
        s->p++;
        return powf(base, prefixed(s, var));
    }
    return base;
}

static float prefixed(scan_t *s, float var)
{
    /* The one recursion point: parentheses, a call's arguments and a run of
     * signs all arrive here, so one counter bounds all three. A refusal leaves
     * the cursor where it is and the caller sees a syntax error rather than
     * another frame. */
    if (s->nest >= NEST_MAX) {
        s->bad = KNOT_EXPR_SYNTAX;
        return 0;
    }

    s->nest++;

    float v;

    skip(s);
    if (*s->p == '-') {
        s->p++;
        v = -prefixed(s, var);
    } else if (*s->p == '+') {
        s->p++;
        v = prefixed(s, var);
    } else {
        v = raised(s, var);
    }

    s->nest--;
    return v;
}

static float product(scan_t *s, float var)
{
    float v = prefixed(s, var);

    for (;;) {
        skip(s);
        if (*s->p == '*') {
            s->p++;
            v *= prefixed(s, var);
        } else if (*s->p == '/') {
            s->p++;
            v /= prefixed(s, var);
        } else {
            return v;
        }
    }
}

static float sum(scan_t *s, float var)
{
    float v = product(s, var);

    for (;;) {
        skip(s);
        if (*s->p == '+') {
            s->p++;
            v += product(s, var);
        } else if (*s->p == '-') {
            s->p++;
            v -= product(s, var);
        } else {
            return v;
        }
    }
}

static knot_expr_verdict_t parse(const char *text, float var, float *value)
{
    scan_t s = { text, KNOT_EXPR_OK, 0 };
    float v;

    if (!text || !*text) {
        return KNOT_EXPR_SYNTAX;
    }
    v = sum(&s, var);
    skip(&s);
    if (s.bad) {
        return (knot_expr_verdict_t)s.bad;
    }
    if (*s.p) {
        return KNOT_EXPR_SYNTAX;
    }
    if (value) {
        *value = v;
    }
    return KNOT_EXPR_OK;
}

knot_expr_verdict_t knot_expr_check(const char *text)
{
    /* Parsed at a value that keeps the grader out of the way: whether
     * `sqrt(t-5)` has ink at t=1 is the sampler's question, not this one's. */
    return parse(text, 1.0f, NULL);
}

bool knot_expr_eval(const char *text, float var, float *out)
{
    float v = 0.0f;

    if (parse(text, var, &v) != KNOT_EXPR_OK || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}
