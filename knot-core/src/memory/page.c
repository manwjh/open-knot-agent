#include "page.h"

#include "knot/board_config.h"

#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* One page knows which volume and which aligned offset it holds, so both
 * volumes share one cache and a read of either costs a single lookup. */
typedef struct {
    knot_store_t *store;
    long base;
    uint16_t len;
    uint32_t stamp;
    bool used;
} page_t;

static page_t g_pages[KNOT_PAGE_MAX];
static uint8_t g_data[KNOT_PAGE_MAX][KNOT_PAGE_BYTES] KNOT_EXT_RAM_BSS;
static uint32_t g_clock;

static long align(long off)
{
    return off - (off % (long)KNOT_PAGE_BYTES);
}

void knot_page_reset(void)
{
    memset(g_pages, 0, sizeof g_pages);
    g_clock = 0;
}

static page_t *find(knot_store_t *s, long base)
{
    for (uint16_t i = 0; i < KNOT_PAGE_MAX; i++) {
        page_t *p = &g_pages[i];
        if (p->used && p->store == s && p->base == base)
            return p;
    }
    return NULL;
}

static page_t *victim(void)
{
    page_t *oldest = NULL;

    for (uint16_t i = 0; i < KNOT_PAGE_MAX; i++) {
        page_t *p = &g_pages[i];

        if (!p->used)
            return p;
        if (!oldest || p->stamp < oldest->stamp)
            oldest = p;
    }

    return oldest;
}

static void fill(knot_store_t *s, page_t *p, long base)
{
    uint16_t slot = (uint16_t)(p - g_pages);
    long got = knot_store_read(s, base, (char *)g_data[slot], KNOT_PAGE_BYTES);

    p->store = s;
    p->base = base;
    p->len = got > 0 ? (uint16_t)got : 0;
    p->stamp = ++g_clock;
    p->used = true;
}

const char *knot_page_fetch(knot_store_t *s, long off, uint16_t *avail)
{
    if (avail)
        *avail = 0;
    if (!s || off < 0)
        return NULL;

    long base = align(off);
    page_t *p = find(s, base);

    if (p) {
        p->stamp = ++g_clock;
    } else {
        p = victim();
        fill(s, p, base);
    }

    uint16_t skip = (uint16_t)(off - base);
    if (skip >= p->len)
        return NULL;

    if (avail)
        *avail = (uint16_t)(p->len - skip);
    return (const char *)g_data[p - g_pages] + skip;
}

void knot_page_invalidate(knot_store_t *s, long off)
{
    long base = align(off);

    for (uint16_t i = 0; i < KNOT_PAGE_MAX; i++) {
        page_t *p = &g_pages[i];
        if (p->used && p->store == s && p->base >= base)
            p->used = false;
    }
}
