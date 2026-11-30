#ifndef STORE_ROUTE_H
#define STORE_ROUTE_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    KNOT_MEDIA_INTERNAL = 0,
    KNOT_MEDIA_SD       = 1,
} knot_media_t;

/* Classify a card-relative path (no leading slash). */
knot_media_t knot_path_media(const char *rel);

/* The mount a full path lives on, and what follows the mount name in `rest`.
 * A path under neither mount gets the internal one and is handed back whole:
 * it is still named after the tree it was meant for. */
const char *knot_path_mount(const char *full, const char **rest);

/* The same rule with the mounts passed in. */
const char *knot_path_mount_of(const char *full, const char *store,
                               const char *sd, const char **rest);

/* Build an absolute VFS path for fopen/stat. */
bool knot_path_abs(const char *rel, char *full, size_t cap);

/* The same rule with the mounts passed in, so it can be checked against both a
 * flash and a card mount on a machine that has neither. */
bool knot_path_route(const char *rel, const char *store, const char *sd,
                     char *full, size_t cap);

#endif
