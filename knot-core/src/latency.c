#include "knot/latency.h"

#include "knot/log.h"
#include "knot/time.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static const char *const NAME[KNOT_LAT_COUNT] = {
    "key", "open_start", "mic_on", "open_done", "asr_open",
    "ws_conn", "session", "first_text",
};

/* How many completed rounds the recorder pools before the oldest is dropped.
 * Each round is one meeting start through the first live word. */
#define KNOT_LAT_MAX_ROUNDS 32u

/* A pooled round: every milestone as an offset in ms from the key press, so
 * rounds taken at different wall times can be compared and merged. A phase
 * that never fired keeps `set` false and its offset is meaningless. */
typedef struct {
    uint32_t off[KNOT_LAT_COUNT];
    bool set[KNOT_LAT_COUNT];
} knot_lat_round_t;

static struct {
    uint32_t ts[KNOT_LAT_COUNT];            /* the in-flight round, absolute mono ms */
    bool set[KNOT_LAT_COUNT];
    bool running;
    knot_lat_round_t hist[KNOT_LAT_MAX_ROUNDS]; /* completed rounds, pooled */
    unsigned rounds;
} g;

void knot_latency_reset(void)
{
    for (unsigned i = 0; i < KNOT_LAT_COUNT; i++) {
        g.ts[i] = 0u;
        g.set[i] = false;
    }
    g.running = true;
}

void knot_latency_ts(knot_latency_phase_t phase)
{
    if (!g.running || phase >= KNOT_LAT_COUNT)
        return;

    g.ts[phase] = knot_time_mono_ms();
    g.set[phase] = true;
}

void knot_latency_clear(void)
{
    g.rounds = 0;
}

unsigned knot_latency_rounds(void)
{
    return g.rounds;
}

/* Sort `v` of `n` values in place (insertion sort; the arrays are tiny) and
 * return the nearest-rank percentile. `pct` is 0..100. */
static uint32_t percentile(uint32_t *v, unsigned n, unsigned pct)
{
    for (unsigned i = 1; i < n; i++) {
        const uint32_t key = v[i];
        unsigned j = i;

        while (j > 0u && v[j - 1u] > key) {
            v[j] = v[j - 1u];
            j--;
        }
        v[j] = key;
    }

    unsigned rank = (pct * n + 99u) / 100u;   /* ceil(pct * n / 100) */
    if (rank == 0u)
        rank = 1u;
    return v[rank - 1u];
}

/* Print one statistic line for the `n` samples in `tmp`. `tmp` is sorted in
 * place as a side effect of the percentile call, so min/avg/max are read out
 * before that call. */
static void log_stat(const char *label, uint32_t *tmp, unsigned n)
{
    uint64_t sum = 0u;
    uint32_t min = UINT32_MAX;
    uint32_t max = 0u;

    for (unsigned i = 0; i < n; i++) {
        sum += tmp[i];
        if (tmp[i] < min)
            min = tmp[i];
        if (tmp[i] > max)
            max = tmp[i];
    }

    knot_log(KNOT_LOG_INFO,
             "latency: %-12s n=%-3u min=%-5u avg=%-5u p95=%-5u max=%-5u",
             label, n, (unsigned)min, (unsigned)(sum / n),
             (unsigned)percentile(tmp, n, 95), (unsigned)max);
}

void knot_latency_report(void)
{
    uint32_t tmp[KNOT_LAT_MAX_ROUNDS];
    unsigned n;

    if (g.rounds == 0u)
        return;

    knot_log(KNOT_LOG_INFO, "latency: %u round(s) pooled", (unsigned)g.rounds);

    /* The offset of each milestone from the key press, across all rounds. The
     * last one is the total key-to-first-word time. */
    for (unsigned i = 1; i < KNOT_LAT_COUNT; i++) {
        n = 0u;
        for (unsigned r = 0u; r < g.rounds; r++) {
            if (g.hist[r].set[i])
                tmp[n++] = g.hist[r].off[i];
        }
        if (n > 0u)
            log_stat(NAME[i], tmp, n);
    }

    /* The gap between each consecutive milestone pair: the actual split of
     * where the time goes. */
    for (unsigned i = 0u; i + 1u < KNOT_LAT_COUNT; i++) {
        char label[32];

        n = 0u;
        for (unsigned r = 0u; r < g.rounds; r++) {
            if (g.hist[r].set[i] && g.hist[r].set[i + 1u])
                tmp[n++] = g.hist[r].off[i + 1u] - g.hist[r].off[i];
        }
        if (n == 0u)
            continue;
        snprintf(label, sizeof label, "%s->%s", NAME[i], NAME[i + 1u]);
        log_stat(label, tmp, n);
    }
}

void knot_latency_dump(void)
{
    char line[256];
    size_t at;
    int n;
    uint32_t prev;
    uint32_t base;
    const char *prev_name;

    if (!g.running)
        return;
    g.running = false;

    /* The dump is the first-word moment itself: stamp it if nothing did. */
    if (!g.set[KNOT_LAT_FIRST_TEXT]) {
        g.ts[KNOT_LAT_FIRST_TEXT] = knot_time_mono_ms();
        g.set[KNOT_LAT_FIRST_TEXT] = true;
    }

    base = g.set[KNOT_LAT_KEY] ? g.ts[KNOT_LAT_KEY] : g.ts[KNOT_LAT_FIRST_TEXT];

    /* One line: every milestone as an offset from the key press. */
    at = 0u;
    for (unsigned i = 0; i < KNOT_LAT_COUNT && at + 2u < sizeof line; i++) {
        if (!g.set[i])
            continue;
        n = snprintf(line + at, sizeof line - at, "%s=%c%u ",
                     NAME[i], i == 0u ? '@' : '+',
                     (unsigned)(g.ts[i] - base));
        if (n < 0)
            break;
        at += (size_t)n;
        if (at + 2u >= sizeof line)
            break;
    }
    knot_log(KNOT_LOG_INFO, "meeting-latency: %s", line);

    /* Then the gap between each consecutive milestone, named. */
    prev = 0u;
    prev_name = NULL;
    for (unsigned i = 0; i < KNOT_LAT_COUNT; i++) {
        if (!g.set[i])
            continue;
        if (prev_name != NULL)
            knot_log(KNOT_LOG_INFO, "meeting-latency: %s -> %s = %u ms",
                     prev_name, NAME[i], (unsigned)(g.ts[i] - prev));
        prev = g.ts[i];
        prev_name = NAME[i];
    }

    /* Pool this round as offsets from the key, then refresh the stats. */
    if (g.rounds < KNOT_LAT_MAX_ROUNDS) {
        knot_lat_round_t *r = &g.hist[g.rounds];

        for (unsigned i = 0; i < KNOT_LAT_COUNT; i++) {
            r->set[i] = g.set[i];
            r->off[i] = g.set[i] ? g.ts[i] - base : 0u;
        }
        g.rounds++;
    }

    knot_latency_report();
}
