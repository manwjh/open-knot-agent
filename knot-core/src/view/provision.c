#include "face.h"

#include <stdio.h>

const char *view_provision_line(knot_view_hint_t hint)
{
    switch (hint) {
    case KNOT_VIEW_HINT_NO_NETWORK:
        return "Cable: set wifi.ssid";
    case KNOT_VIEW_HINT_NO_KEY:
        return "Cable: set llm.key";
    case KNOT_VIEW_HINT_FOREIGN:
        return "Cable: reset settings";
    case KNOT_VIEW_HINT_SETUP:
        return "Wi-Fi setup: join the board's hotspot";
    default:
        return NULL;
    }
}

const char *view_hint_line(knot_view_hint_t hint, char *buf, size_t cap)
{
#if KNOT_FACE_SETUP
    if (hint == KNOT_VIEW_HINT_SETUP && buf && cap) {
        const knot_view_provision_t *p = view_provision_state();

        if (p && p->ssid[0]) {
            snprintf(buf, cap, "Wi-Fi: join %s (pass %s)", p->ssid,
                     p->pass[0] ? p->pass : "open");
            return buf;
        }
    }
#else
    (void)buf;
    (void)cap;
#endif

    return view_provision_line(hint);
}
