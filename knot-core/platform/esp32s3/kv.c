#include "knot/board.h"

#include "nvs.h"
#include "nvs_flash.h"

/* NVS is the medium the settings module talks to: one string per key, in one
 * namespace, committed on every write. A board that loses power a millisecond
 * after being provisioned must come back provisioned. */
#define NVS_NS "knot"

static int kv_get(const char *key, char *buf, size_t cap)
{
    nvs_handle_t h;

    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK)
        return 0;                   /* nothing has ever been stored */

    size_t len = cap;

    /* nvs_get_str counts the terminator, and a value an older firmware left
     * behind may not fit this one's slot: either way the caller keeps its
     * default rather than a value cut in two. */
    esp_err_t rc = nvs_get_str(h, key, buf, &len);

    nvs_close(h);

    if (rc == ESP_ERR_NVS_NOT_FOUND)
        return 0;
    if (rc != ESP_OK)
        return -1;

    return len > 0 ? (int)(len - 1) : 0;
}

static int kv_set(const char *key, const char *value)
{
    nvs_handle_t h;

    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK)
        return -1;

    esp_err_t rc = nvs_set_str(h, key, value);

    if (rc == ESP_OK)
        rc = nvs_commit(h);

    nvs_close(h);
    return rc == ESP_OK ? 0 : -1;
}

static int kv_erase(const char *key)
{
    nvs_handle_t h;

    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK)
        return 0;

    esp_err_t rc = nvs_erase_key(h, key);

    if (rc == ESP_OK)
        nvs_commit(h);

    nvs_close(h);
    return rc == ESP_ERR_NVS_NOT_FOUND || rc == ESP_OK ? 0 : -1;
}

static const knot_kv_t KV = { kv_get, kv_set, kv_erase };

const knot_kv_t *knot_board_kv(void)
{
    return &KV;
}
