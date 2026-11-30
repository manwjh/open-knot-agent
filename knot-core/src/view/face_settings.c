#include "face.h"

#include "knot/board.h"
#include "knot/fail.h"
#include "knot/settings.h"

#include <stdio.h>
#include <string.h>

/* The settings card: the system's one mid-way face on the panel itself.
 *
 * It is not an app - it owns no resource and runs no turn. It is a door the
 * A key's long press opens on the agent, and from it hang the two things a
 * person needs without a cable: A's long press asks for Wi-Fi provisioning (a
 * restart into the provisioning image), B's long press hands the card to a PC
 * (the USB drive boot), and a short press of either comes back to the agent.
 * The facts it shows are the ones that decide whether the board can talk at
 * all - the address it is on, and the three services a turn speaks through.
 *
 * It is a status face, not a console. The cable and the web page are where
 * settings are changed; this face only says where the board stands. */

static void line(screen_t *s, int row, const char *text, screen_ink_t ink)
{
    if (row >= screen_main_top(s) && row <= screen_main_bottom(s) &&
        text && text[0])
        screen_text(s, 2, row, text, strlen(text), ink);
}

/* A label and its value on one row. A value wider than the row is clipped at
 * the edge - the address and the model are the facts, and a person reads the
 * one that matters rather than a wrapped tail. */
static void field(screen_t *s, int row, const char *label, const char *value,
                  screen_ink_t ink)
{
    char text[128];

    snprintf(text, sizeof text, "%s%s", label, value ? value : "");
    line(s, row, text, ink);
}

/* The host a URL names, without its scheme or path, or "-" when it names none.
 * The card cannot probe an endpoint - it is drawn on the panel task - so the
 * host and the key are what it reads, and the host is the fact a person uses to
 * tell one service from another. */
static void svc_host(const char *url, char *out, size_t cap)
{
    knot_url_host(url, out, cap);
    if (!out[0])
        snprintf(out, cap, "-");
}

/* One service's state, in one word. `on` is the service's own switch, `keyed`
 * whether its credential is present, and `net` whether the board has an
 * address. "Ready" means the next request can go; anything else says the first
 * thing that stops it. */
static const char *svc_state(bool on, bool keyed, bool net)
{
    if (!on)
        return "off";
    if (!keyed)
        return "no key";
    if (!net)
        return "no net";
    return "ok";
}

static screen_ink_t svc_ink(const char *state)
{
    return strcmp(state, "ok") == 0 ? INK_TEXT : INK_WARN;
}

/* One service's two rows: the name and its state on the first, the endpoint
 * host under it. The names are all three cells wide, so the states line up. */
static void svc(screen_t *s, int row, const char *name, const char *state,
                const char *host)
{
    char buf[48];
    int at = 2;

    screen_text(s, at, row, name, strlen(name), INK_DIM);
    at += 6;

    snprintf(buf, sizeof buf, "%s", state);
    screen_text(s, at, row, buf, strlen(buf), svc_ink(state));

    snprintf(buf, sizeof buf, "  %s", host ? host : "-");
    line(s, row + 1, buf, INK_TEXT);
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);
    char ssid[33];
    char ip[16];
    char host[48];
    bool keyed;

    if (bottom < top)
        return;

    screen_fill(s, INK_PAPER);
    screen_center(s, top, "Settings", INK_ACCENT);

    const bool net = knot_board_station_info(ssid, sizeof ssid, ip, sizeof ip) &&
                     ip[0];

    /* The address, in one line. A board with nowhere to send says so rather
     * than showing a zero a person would believe. */
    line(s, top + 2, "Network", INK_DIM);
    if (net)
        field(s, top + 3, "Address: ", ip, INK_TEXT);
    else
        field(s, top + 3, "Address: ", "no network", INK_WARN);

    /* LLM, ASR and TTS: each one's state and the endpoint the next request
     * goes to. */
    const char *key = knot_settings_value("llm.key");
    keyed = key && key[0];
    svc_host(knot_settings_value("llm.base"), host, sizeof host);
    svc(s, top + 5, "LLM", svc_state(true, keyed, net), host);

    /* ASR and TTS each have a capability switch, `asr.enable` and
     * `tts.enable`, beside the routing/behaviour switches `asr.on` and
     * `voice.speak`: the card reads the capability, so a board its deployment
     * cannot serve says `off` rather than `ok` with a key it will never use. */
    keyed = knot_settings_asr_auth()[0] != '\0';
    svc_host(knot_settings_asr_url(), host, sizeof host);
    svc(s, top + 8, "ASR", svc_state(knot_settings_asr_enabled(), keyed, net),
        host);

    keyed = knot_settings_voice_auth()[0] != '\0';
    svc_host(knot_settings_voice_url(), host, sizeof host);
    svc(s, top + 11, "TTS", svc_state(knot_settings_tts_enabled(), keyed, net),
        host);

    /* The card's two doors, then the keys' own promise so the card is
     * self-explanatory: A asks for Wi-Fi provisioning (a restart into the
     * provisioning image), B hands the card to a PC, and a short press of
     * either comes back. */
    screen_center(s, bottom - 1, "Hold A: Wi-Fi \xc2\xb7 Hold B: USB", INK_DIM);
    screen_center(s, bottom, "Press A/B: back", INK_DIM);
}

static void enter(screen_t *s)
{
    /* One cell, every row: this face is a card, not the terminal, so it has no
     * body to enlarge. */
    screen_zoom_foot(s, 1, 1, 1);
}

/* The settings page's key facts: that it is the settings page, and the wire. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    int at = 0;

    (void)st;
    at = view_status_next(s, at, view_status_text(s, at, "SETTINGS", INK_ACCENT));
    (void)view_status_next(s, at, view_status_wire(s, at));
}

const view_face_t view_face_settings = {
    .name = "settings",
    .enter = enter,
    .draw = draw,
    .status = status,
};
