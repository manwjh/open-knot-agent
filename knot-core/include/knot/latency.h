#ifndef KNOT_LATENCY_H
#define KNOT_LATENCY_H

#include <stdint.h>

/* An instrument for one question: where does the time between the key press
 * that starts a meeting and the first live word actually go?
 *
 * Each milestone stamps the mono clock; the first word prints the whole chain
 * and the gap between consecutive milestones, so a cable log shows the split
 * without a debugger. The measurement is armed by `knot_latency_reset`, takes
 * stamps with `knot_latency_ts`, and is printed once and disarmed by
 * `knot_latency_dump`.
 *
 * Every dump also pools the round as offsets from the key, so a run of
 * meetings accumulates samples. `knot_latency_report` prints min/avg/p95/max
 * for each milestone offset and each gap across every round pooled so far, and
 * runs automatically after each dump. `knot_latency_clear` drops the pooled
 * rounds to start a fresh run; `knot_latency_rounds` says how many rounds are
 * pooled. */

typedef enum {
    KNOT_LAT_KEY = 0,           /* the click that starts the meeting */
    KNOT_LAT_MEET_OPEN_START,   /* knot_meeting_open entered */
    KNOT_LAT_MIC_ON,            /* the microphone's I2S path is up */
    KNOT_LAT_MEET_OPEN_DONE,    /* knot_meeting_open returned (folder on the card) */
    KNOT_LAT_ASR_OPEN,          /* the ASR WebSocket open was asked for */
    KNOT_LAT_WS_CONNECTED,      /* the socket reported CONNECTED */
    KNOT_LAT_SESSION_CREATED,   /* session.created arrived; upload begins */
    KNOT_LAT_FIRST_TEXT,        /* the first non-empty text snapshot */
    KNOT_LAT_COUNT
} knot_latency_phase_t;

/* Start a fresh measurement: clears every milestone and arms the recorder. The
 * pooled rounds are left alone, so this only begins the next sample. */
void knot_latency_reset(void);

/* Stamp the mono clock at `phase`. Ignored unless a measurement is armed. */
void knot_latency_ts(knot_latency_phase_t phase);

/* Stamp the first word, print the chain once, pool the round, then disarm. */
void knot_latency_dump(void);

/* Print min/avg/p95/max for every pooled round. No-op with none pooled. */
void knot_latency_report(void);

/* Drop every pooled round; the next dump starts the sample run over. */
void knot_latency_clear(void);

/* How many rounds have been pooled. */
unsigned knot_latency_rounds(void);

#endif
