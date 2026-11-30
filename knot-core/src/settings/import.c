/* Settings imported from a file on a mounted volume.
 *
 * The file is the way a board with no network and no cable is configured: a
 * person writes the values onto the TF card - the USB drive boot hands the card
 * to a PC - and the next boot reads them into the table. The keys are the
 * settings table's own names, so `xknot.conf` and the console's `set` speak the
 * same language and are judged by the same rules.
 *
 * One `key=value` per line, a `#` line is a comment, and blank lines pass. A
 * value is refused by its own rule line by line, and the rest still land, so a
 * single typo does not throw the whole card away. The file is removed once it
 * has been read: the boot consumed it, and leaving it would re-apply the same
 * values every boot. */

#include "knot/settings.h"

#include "knot/log.h"
#include "knot/store.h"

#include <ctype.h>
#include <string.h>

/* A configuration larger than this is a mistake, not a configuration. */
#define KNOT_SETTINGS_IMPORT_MAX 4096u

/* Trim leading and trailing whitespace in place, and return the first byte. */
static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;

    char *end = s + strlen(s);

    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';

    return s;
}

int knot_settings_import(const char *path)
{
    if (!path)
        return -1;

    /* An absent file is the common case - most boots carry no configuration -
     * and is not worth a line. */
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return -1;

    long size = knot_file_size(f);

    if (size < 0 || size > (long)KNOT_SETTINGS_IMPORT_MAX) {
        if (size > (long)KNOT_SETTINGS_IMPORT_MAX)
            knot_log(KNOT_LOG_WARN, "import: %s is too large", path);
        knot_file_close(f);
        return -1;
    }

    char buf[KNOT_SETTINGS_IMPORT_MAX + 1];
    long got = size > 0 ? knot_file_read(f, 0, buf, (size_t)size) : 0;

    knot_file_close(f);

    if (got != size) {
        knot_log(KNOT_LOG_WARN, "import: %s could not be read", path);
        return -1;
    }

    knot_log(KNOT_LOG_INFO, "import: reading %s", path);

    int wrote = 0;
    char *line = buf;
    char *end = buf + got;

    while (line < end) {
        char *nl = memchr(line, '\n', (size_t)(end - line));

        if (!nl)
            nl = end;

        *nl = '\0';

        char *key = trim(line);

        line = nl + 1;

        if (*key == '\0' || *key == '#')
            continue;

        char *eq = strchr(key, '=');

        if (!eq) {
            knot_log(KNOT_LOG_WARN, "import: no '=': %s", key);
            continue;
        }

        *eq = '\0';

        char *value = trim(eq + 1);

        key = trim(key);

        if (*key == '\0') {
            knot_log(KNOT_LOG_WARN, "import: empty key");
            continue;
        }

        int rc = knot_settings_set(key, value);

        if (rc == KNOT_SET_OK)
            wrote++;
        else
            knot_log(KNOT_LOG_WARN, "import: %s refused (%d)",
                     key, rc);
    }

    /* The file is spent either way: leaving it would apply the same values
     * again on the next boot. */
    (void)knot_file_remove(path);

    knot_log(KNOT_LOG_INFO, "import: %d written from %s", wrote, path);
    return wrote;
}
