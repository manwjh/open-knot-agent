#include "knot/wifi.h"

#include "knot/board.h"
#include "knot/cred.h"
#include "knot/settings.h"

#include <stdio.h>
#include <string.h>

/* The board's network policy, in one module.
 *
 * Storage has two forms: the provisioned pair (`wifi.ssid`/`wifi.pass`) and the
 * ring of names that have answered (`knot_cred_*`). This file is the only place
 * that writes either, and the only place that turns a person's action into a
 * station join. The station's retry and the radio itself stay in the platform;
 * this module says which pair to hand it and in what order. */

int knot_wifi_start(void)
{
    if (knot_board_join(NULL, NULL) == 0)
        return 0;

    knot_board_leave();
    return -1;
}

int knot_wifi_apply(void)
{
    const char *ssid = knot_settings_value("wifi.ssid");
    const char *pass = knot_settings_value("wifi.pass");

    if (knot_board_join(ssid, pass) == 0)
        return 0;

    knot_board_leave();
    return -1;
}

int knot_wifi_save(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0])
        return -1;

    if (knot_settings_set("wifi.ssid", ssid) != KNOT_SET_OK)
        return -1;
    if (knot_settings_set("wifi.pass", pass ? pass : "") != KNOT_SET_OK)
        return -1;

    knot_cred_remember(ssid, pass ? pass : "");
    return 0;
}

int knot_wifi_add(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0])
        return -1;

    knot_cred_remember(ssid, pass ? pass : "");
    return 0;
}

int knot_wifi_forget(const char *ssid)
{
    return knot_cred_forget(ssid) ? 0 : -1;
}

void knot_wifi_forget_all(void)
{
    knot_cred_clear();
    knot_board_leave();
}

size_t knot_wifi_list(char *out, size_t cap)
{
    return knot_cred_text(out, cap);
}

bool knot_wifi_configured(void)
{
    const char *ssid = knot_settings_value("wifi.ssid");

    return (ssid && ssid[0]) || knot_cred_count() > 0;
}

int knot_wifi_command(const char *v, char *out, size_t cap)
{
    const char *args = v ? v : "";

    while (*args == ' ')
        args++;

    if (!args[0]) {
        if (knot_wifi_list(out, cap) == 0)
            snprintf(out, cap, "no network saved");
        return 0;
    }

    if (strncmp(args, "add ", 4) == 0) {
        const char *spec = args + 4;
        const char *last;
        char ssid[KNOT_CRED_SSID];

        while (*spec == ' ')
            spec++;

        /* The split is at the last space: an SSID may contain spaces, a
         * password is the field a person does not put one in by accident. */
        last = strrchr(spec, ' ');

        if (last && last != spec)
            snprintf(ssid, sizeof ssid, "%.*s", (int)(last - spec), spec);
        else
            snprintf(ssid, sizeof ssid, "%s", spec);

        if (!ssid[0]) {
            snprintf(out, cap, "add needs a name");
            return -1;
        }

        if (knot_wifi_add(ssid, last ? last + 1 : "") != 0) {
            snprintf(out, cap, "%s was not saved", ssid);
            return -1;
        }

        (void)knot_wifi_start();
        snprintf(out, cap, "%s saved, %u in all", ssid,
                 (unsigned)knot_cred_count());
        return 0;
    }

    if (strncmp(args, "forget ", 7) == 0) {
        const char *ssid = args + 7;

        if (knot_wifi_forget(ssid) != 0) {
            snprintf(out, cap, "%s was not saved", ssid);
            return -1;
        }

        (void)knot_wifi_start();
        snprintf(out, cap, "%s forgotten, %u left", ssid,
                 (unsigned)knot_cred_count());
        return 0;
    }

    snprintf(out, cap, "say add <name> <pass>, forget <name>, or nothing to list");
    return -1;
}

void knot_wifi_status(knot_wifi_status_t *out)
{
    if (!out)
        return;

    memset(out, 0, sizeof *out);
    out->up = knot_board_station_info(out->station, sizeof out->station,
                                      out->address, sizeof out->address);
}
