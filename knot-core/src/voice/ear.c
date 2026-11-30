#include "voice/ear.h"

#include "card/store_route.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "text/text.h"
#include "tools/fstool.h"

#include <stdio.h>
#include <string.h>

#define EAR_PATH_MAX 96u
#define EAR_LINE_MAX 480u

/* The slot is the runtime. `held` means a call wrote it and a later cable
 * change waits. `key` means the chat key is the writer on top of whatever it
 * saved. A reader never opens the settings table. */

static struct {
    int sink;
    bool held;
    bool key;
    bool ready;
    char who[8];
    char path[EAR_PATH_MAX];
    int saved_sink;
    bool saved_held;
    char saved_who[8];
    char saved_path[EAR_PATH_MAX];
} g;

static bool m_speak;
static bool m_held;
static bool m_ready;
static bool g_watched;

static bool climbs(const char *path)
{
    const char *p = path;

    while ((p = strstr(p, "..")) != NULL) {
        char before = p == path ? '/' : p[-1];
        char after = p[2];

        if ((before == '/' || before == '\0') &&
            (after == '/' || after == '\0'))
            return true;

        p += 2;
    }

    return false;
}

static bool path_fits(const char *path)
{
    char full[320];

    if (!path || !path[0] || strlen(path) >= EAR_PATH_MAX)
        return false;
    if (climbs(path))
        return false;

    return knot_path_abs(path, full, sizeof full);
}

static void apply_cable(void)
{
    g.held = false;
    g.ready = true;
    g.path[0] = '\0';

    if (knot_settings_asr_on()) {
        g.sink = KNOT_EAR_TURN;
        snprintf(g.who, sizeof g.who, "cable");
        return;
    }

    g.sink = KNOT_EAR_KEEP;
    g.who[0] = '\0';
}

static void on_setting(const char *key)
{
    if (!key)
        return;

    if (strcmp(key, "asr.on") == 0 || strcmp(key, "asr.enable") == 0) {
        if (!g.held && !g.key)
            apply_cable();
        return;
    }

    if (strcmp(key, "tts.enable") == 0) {
        /* The capability outranks a call's arming: turning synthesis off
         * silences the slot, and turning it back on only restores the cable's
         * answer when a call does not still hold it. */
        if (!knot_settings_tts_enabled())
            m_speak = false;
        else if (!m_held)
            m_speak = knot_settings_voice_speak();
        m_ready = true;
        return;
    }

    if (strcmp(key, "voice.speak") == 0 && !m_held) {
        m_speak = knot_settings_voice_speak();
        m_ready = true;
    }
}

static void ensure(void)
{
    if (!g_watched) {
        knot_settings_watch(on_setting);
        g_watched = true;
    }

    if (!g.ready)
        apply_cable();

    if (!m_ready) {
        m_speak = knot_settings_voice_speak();
        m_ready = true;
    }
}

void knot_ear_boot(void)
{
    ensure();
}

bool knot_ear_set(int sink, const char *path)
{
    ensure();

    if (sink == KNOT_EAR_ABSENT) {
        g.held = false;

        if (g.key) {
            g.saved_held = false;
            g.sink = KNOT_EAR_TURN;
            g.held = true;
            g.path[0] = '\0';
            snprintf(g.who, sizeof g.who, "key");
        } else {
            apply_cable();
        }

        knot_log(KNOT_LOG_INFO, "ear: the cable decides");
        return true;
    }

    if (sink != KNOT_EAR_KEEP && sink != KNOT_EAR_TURN && sink != KNOT_EAR_PATH)
        return false;
    if (sink == KNOT_EAR_PATH && !path_fits(path))
        return false;

    /* Keeping takes as files is the recorder's work; a turn or a path is the
     * recognizer's, and a board without one cannot promise words. */
    if (!knot_settings_asr_enabled() &&
        (sink == KNOT_EAR_TURN || sink == KNOT_EAR_PATH)) {
        knot_log(KNOT_LOG_WARN, "ear: asr.enable is off");
        return false;
    }

    /* A call is a writer. The key's saved slot is no longer what comes back,
     * because the call just named a newer one. */
    g.key = false;
    g.held = true;
    g.ready = true;
    snprintf(g.who, sizeof g.who, "agent");

    if (sink == KNOT_EAR_PATH) {
        snprintf(g.path, sizeof g.path, "%s", path);
        g.sink = KNOT_EAR_PATH;
        knot_log(KNOT_LOG_INFO, "ear: lines go to %s", g.path);
        return true;
    }

    g.sink = sink;
    g.path[0] = '\0';
    knot_log(KNOT_LOG_INFO, "ear: %s",
             sink == KNOT_EAR_KEEP ? "takes stay files" :
                                     "the next sentence opens a turn");
    return true;
}

void knot_ear_key(bool down)
{
    ensure();

    if (down == g.key)
        return;

    if (down) {
        g.saved_sink = g.sink;
        g.saved_held = g.held;
        snprintf(g.saved_who, sizeof g.saved_who, "%s", g.who);
        snprintf(g.saved_path, sizeof g.saved_path, "%s", g.path);
        g.key = true;
        g.sink = KNOT_EAR_TURN;
        g.held = true;
        g.ready = true;
        g.path[0] = '\0';
        snprintf(g.who, sizeof g.who, "key");
        return;
    }

    g.key = false;

    if (g.saved_held) {
        g.sink = g.saved_sink;
        g.held = true;
        g.ready = true;
        snprintf(g.who, sizeof g.who, "%s", g.saved_who);
        snprintf(g.path, sizeof g.path, "%s", g.saved_path);
        return;
    }

    apply_cable();
}

int knot_ear_armed(void)
{
    ensure();

    /* A capability that is off reads as "keep": the intake's falling edge
     * then hands the microphone back on its next step instead of leaving a
     * recorder open for words nothing will transcribe. */
    if (!knot_settings_asr_enabled())
        return KNOT_EAR_KEEP;
    return g.sink;
}

bool knot_ear_wants_mic(void)
{
    ensure();

    /* A capability that is off owns no microphone, whatever a call armed
     * before the switch moved: the ear the glass shows is then "keep", and the
     * recorder is released by the next page that asked for it. */
    if (!knot_settings_asr_enabled())
        return false;

    if (g.sink == KNOT_EAR_KEEP)
        return g.who[0] && strcmp(g.who, "agent") == 0;
    return g.who[0] != '\0';
}

const char *knot_ear_path(void)
{
    return g.path;
}

const char *knot_ear_who(void)
{
    ensure();
    return knot_settings_asr_enabled() ? g.who : "";
}

static bool keep_line_to(const char *path, const char *text, size_t n)
{
    char full[320];
    char line[EAR_LINE_MAX + 8u];
    const char *mount;
    const char *rest = NULL;
    FILE *f;
    size_t got;

    if (!knot_path_abs(path, full, sizeof full))
        return false;

    got = n < EAR_LINE_MAX ? n : knot_text_whole(text, EAR_LINE_MAX);
    memcpy(line, text, got);
    if (got < n) {
        memcpy(line + got, " ...\n", 5);
        got += 5u;
    } else {
        line[got++] = '\n';
    }

    mount = knot_path_mount(full, &rest);
    if (mount && mount[0]) {
        char dir[320];

        memcpy(dir, full, sizeof dir);
        if (!knot_fs_make_dirs(mount, dir))
            return false;
    }

    f = fopen(full, "ab");
    if (!f)
        return false;

    {
        bool ok = fwrite(line, 1, got, f) == got;

        fclose(f);
        return ok;
    }
}

bool knot_ear_keep_line(const char *text, size_t n)
{
    if (g.sink != KNOT_EAR_PATH || !text || n == 0)
        return false;
    return keep_line_to(g.path, text, n);
}

bool knot_ear_keep_line_to(const char *path, const char *text, size_t n)
{
    if (!path || !path[0] || !text || n == 0)
        return false;
    return keep_line_to(path, text, n);
}

void knot_mouth_set(int on)
{
    ensure();

    if (on < 0) {
        m_speak = knot_settings_voice_speak();
        m_held = false;
        m_ready = true;
        knot_log(KNOT_LOG_INFO, "mouth: the cable decides");
        return;
    }

    /* A call cannot arm a voice this board does not have. The slot keeps the
     * capability's answer, so `voice speak to=on` on such a board reports the
     * refusal rather than a switch that would speak nothing. */
    if (on > 0 && !knot_settings_tts_enabled()) {
        m_speak = false;
        m_held = true;
        m_ready = true;
        knot_log(KNOT_LOG_WARN, "mouth: tts.enable is off");
        return;
    }

    m_speak = on > 0;
    m_held = true;
    m_ready = true;
    knot_log(KNOT_LOG_INFO, "mouth: %s",
             m_speak ? "spoken, until power-off" : "text, until power-off");
}

bool knot_mouth_speak(void)
{
    ensure();
    /* Asked here as well as in the slot's writers, so a reader that runs
     * between a settings write and the watch still hears the capability. */
    return m_speak && knot_settings_tts_enabled();
}

const char *knot_mouth_who(void)
{
    return m_held ? "agent" : "";
}
