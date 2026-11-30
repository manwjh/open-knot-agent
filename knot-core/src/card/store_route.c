#include "card/store_route.h"

#include "knot/card.h"
#include "knot/store.h"

#include <stdio.h>
#include <string.h>

static bool prefix(const char *path, const char *head)
{
    size_t n = strlen(head);

    if (strncmp(path, head, n) != 0)
        return false;
    return path[n] == '\0' || path[n] == '/';
}

knot_media_t knot_path_media(const char *rel)
{
    if (!rel)
        return KNOT_MEDIA_INTERNAL;

    while (*rel == '/')
        rel++;

    if (prefix(rel, "voice") || prefix(rel, "inbox") || prefix(rel, "session") ||
        prefix(rel, "tmp") || prefix(rel, "photos") || prefix(rel, "contacts"))
        return KNOT_MEDIA_SD;

    return KNOT_MEDIA_INTERNAL;
}

/* True when `rel` is `root` itself or sits under it; `rest` then points at what
 * follows the mount name with the separating slashes dropped. The whole root is
 * compared, not just its tail, so a folder that merely starts like it does not
 * match. */
static bool under_mount(const char *rel, const char *root, const char **rest)
{
    size_t n;

    if (!root || !root[0])
        return false;

    while (*root == '/')
        root++;

    n = strlen(root);
    if (strncmp(rel, root, n) != 0)
        return false;
    if (rel[n] != '\0' && rel[n] != '/')
        return false;

    rel += n;
    while (*rel == '/')
        rel++;

    *rest = rel;
    return true;
}

const char *knot_path_mount_of(const char *full, const char *store,
                               const char *sd, const char **rest)
{
    const char *tail;

    if (!full)
        full = "";

    /* A mount is compared the way the routing compares one: both sides start at
     * the name, so a leading slash does not make the two disagree. */
    while (*full == '/')
        full++;

    if (under_mount(full, sd, &tail)) {
        if (rest)
            *rest = tail;
        return sd;
    }

    if (under_mount(full, store, &tail)) {
        if (rest)
            *rest = tail;
        return store;
    }

    if (rest)
        *rest = full;
    return store;
}

const char *knot_path_mount(const char *full, const char **rest)
{
    return knot_path_mount_of(full, knot_store_root(), knot_sd_root(), rest);
}

bool knot_path_route(const char *rel, const char *store, const char *sd,
                     char *full, size_t cap)
{
    const char *root;
    const char *rest;

    if (!rel || !full || cap == 0)
        return false;

    /* A leading slash does not make a path absolute: paths are card-relative and
     * the media rule picks the volume. Only a path that spells the mount out -
     * `/flash/notes/a.md`, `/sdcard/voice/b.wav` - says which volume it means.
     * Its head is taken off and what follows is joined back on; prefixing it
     * again lands in a `/flash/flash` tree nothing else ever looks in. */
    while (*rel == '/')
        rel++;

    if (under_mount(rel, store, &rest)) {
        root = store;
        rel = rest;
    } else if (under_mount(rel, sd, &rest)) {
        root = sd;
        rel = rest;
    } else {
        root = knot_path_media(rel) == KNOT_MEDIA_SD ? sd : store;
    }

    if (!root || !root[0])
        root = sd;
    if (!root || !root[0])
        return false;

    if (rel[0] == '\0') {
        if (strlen(root) >= cap)
            return false;

        memcpy(full, root, strlen(root) + 1);
        return true;
    }

    int n = snprintf(full, cap, "%s/%s", root, rel);

    return n > 0 && (size_t)n < cap;
}

bool knot_path_abs(const char *rel, char *full, size_t cap)
{
    return knot_path_route(rel, knot_store_root(), knot_sd_root(), full, cap);
}
