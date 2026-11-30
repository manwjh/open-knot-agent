#include "host.h"

#include <stdio.h>
#include <string.h>

/* A key-value medium in RAM: from the settings module's side this is the board's
 * NVS, and from a suite's side it is a device that survives a boot and can be
 * inspected between two of them. It lives here because two suites need one, and
 * a second copy of a fake is a second thing to keep honest. */

#define KV_MAX    16
#define KEY_MAX   40
#define VALUE_MAX 600            /* the widest slot, plus room for a stamp */

static struct {
    char key[KEY_MAX];
    char value[VALUE_MAX];
} g_records[KV_MAX];

static size_t g_used;

static int find(const char *key)
{
    for (size_t i = 0; i < g_used; i++) {
        if (strcmp(g_records[i].key, key) == 0)
            return (int)i;
    }
    return -1;
}

static int kv_get(const char *key, char *buf, size_t cap)
{
    int at = find(key);

    if (at < 0)
        return 0;

    snprintf(buf, cap, "%s", g_records[at].value);
    return (int)strlen(buf);
}

static int kv_set(const char *key, const char *value)
{
    int at = find(key);

    if (at < 0) {
        if (g_used == KV_MAX)
            return -1;
        at = (int)g_used++;
        snprintf(g_records[at].key, sizeof g_records[at].key, "%s", key);
    }

    snprintf(g_records[at].value, sizeof g_records[at].value, "%s", value);
    return 0;
}

static int kv_erase(const char *key)
{
    int at = find(key);

    if (at < 0)
        return 0;

    g_records[at] = g_records[--g_used];
    return 0;
}

static const knot_kv_t KV = { kv_get, kv_set, kv_erase };

const knot_kv_t *knot_host_kv(void)
{
    return &KV;
}

void knot_host_kv_reset(void)
{
    memset(g_records, 0, sizeof g_records);
    g_used = 0;
}

bool knot_host_kv_holds(const char *key)
{
    return find(key) >= 0;
}
