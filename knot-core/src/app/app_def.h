#ifndef KNOT_APP_DEF_H
#define KNOT_APP_DEF_H

#include <stdbool.h>

#include "knot/app.h"

/* The app layer's declaration, internal to the core.
 *
 * An app is built in - it claims resources and drives turns, so a board cannot
 * register one the way it registers a face. What a board changes is which apps
 * are compiled (a Kconfig toggle) and which page is up (the keys and the
 * cable). This table is the one place the core names an app: add one by writing
 * its `app_*.c` and `face_*.c`, then a single row here.
 *
 * The callbacks are the app's whole contract with the generic state machine in
 * `app.c`. NULL means "this app has no such step". */

typedef struct knot_app_def {
    const char *name;   /* "tui", "translate", "meeting", "canvas", "agenda" */
    const char *label;  /* the nav bar's badge: "AGENT", "TRANSLATE", ... */
    bool web;           /* has a page face in the web UI; a panel-only app is a
                           placeholder there but still listed in the nav */

    unsigned decl;      /* what this app may declare */
    unsigned base;      /* what it holds just by being the page */

    bool runs_turn;     /* leaving this app cancels a turn in flight */
    bool prewarm;       /* warms the mic sensor while the page is up */

    /* The switch order. The microphone is one wire shared by the chat, the
     * translate page and the meeting. `leave_first` frees it before the app
     * that takes it enters (the agent's chat closes first, so a meeting open
     * after it starts from a free microphone). `enter_first` takes it before
     * the app that frees it leaves (a translate stop after a meeting open sees
     * the meeting already on and leaves the wire alone). */
    bool leave_first;
    bool enter_first;

    /* True while the app's service is running, so its base is held only then.
     * NULL = running whenever the page is up. The meeting page can be idle, so
     * it supplies this and the base is claimed once the folder opens. */
    bool (*running)(void);

    /* Leave the page. 0 = gone; 1 = closing: the target stays armed and the
     * poll finishes the leave on a later step. */
    int (*leave)(void);

    /* Enter the page. 0 = in; -1 = refused, `knot_app_refuse` named the
     * reason. Runs on a re-enter too: a meeting start can land on the page
     * already up. */
    int (*enter)(void);

    /* One step of the page's own work. True = mid-transition: the armed switch
     * waits a step (a meeting still closing). */
    bool (*poll)(void);

    /* The lifecycle; NULL = always off. */
    knot_app_state_t (*state)(void);

    /* A short and B short, B long. The A short is the ear on every page: one
     * press opens that page's voice input and the next closes it. The sink is
     * the app's own - a turn, a translation, the meeting's take - so the
     * callbacks differ, but no page may give A a different meaning. NULL means
     * the page has no ear or no such step. */
    void (*key_a)(void);
    void (*key_b)(void);
    void (*stop)(void);

    /* After the face switch, the app's own visual step (the canvas brings its
     * board in front). */
    void (*post)(void);

    /* Boot-time reset. True = the app's service survived the power and it is
     * the page (a meeting whose folder is still on the card). */
    bool (*boot)(void);
} knot_app_def_t;

/* ---- the callbacks, one file per app ---------------------------------- */

/* agent ("tui") */
int app_agent_leave(void);
knot_app_state_t app_agent_state(void);
void app_agent_key_a(void);
void app_agent_key_b(void);
void app_agent_stop(void);

/* translate */
int app_translate_enter(void);
int app_translate_leave(void);
knot_app_state_t app_translate_state(void);
void app_translate_key_a(void);
void app_translate_key_b(void);
void app_translate_stop(void);

/* meeting */
int app_meeting_enter(void);
int app_meeting_leave(void);
bool app_meeting_poll(void);
knot_app_state_t app_meeting_state(void);
void app_meeting_key_a(void);
void app_meeting_key_b(void);
void app_meeting_stop(void);

/* canvas */
int app_canvas_enter(void);
int app_canvas_leave(void);
knot_app_state_t app_canvas_state(void);
void app_canvas_key_a(void);
void app_canvas_key_b(void);
void app_canvas_stop(void);
void app_canvas_post(void);

/* agenda */
int app_agenda_enter(void);
int app_agenda_leave(void);
knot_app_state_t app_agenda_state(void);
void app_agenda_key_a(void);
void app_agenda_key_b(void);
void app_agenda_stop(void);

/* ---- internal helpers, in app.c --------------------------------------- */

/* Name the reason the current page switch refused, for `knot_app_why`. */
void knot_app_refuse(const char *text);

/* A switch to `name` is armed and waiting for the loop. */
bool knot_app_armed_for(const char *name);

/* Clear the fault the last refusal left, for a new start. */
void knot_app_fault_clear(void);

/* ---- internal helpers, in app_meeting.c ------------------------------- */

/* Drop the meeting's pending start, in-flight close and section marks: a new
 * page ask supersedes them all. */
void knot_app_meeting_abandon(void);

/* Drop the meeting's pending start and in-flight close: a new key request
 * supersedes them both. The section marks stay; a stop that is never entered
 * still files them. */
void knot_app_meeting_cancel(void);

#endif
