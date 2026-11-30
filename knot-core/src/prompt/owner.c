#include "knot_internal.h"

#include "knot/settings.h"

/* The owner widths live in the settings schema - the one place the persisted
 * contract is spelled - so the block's buffer is sized from the same numbers
 * the writer holds a value to, and a widening is one edit, not two. */
#include "settings/schema.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#include <stdbool.h>
#include <string.h>

/* The person this board belongs to, and the mailbox it speaks as, rendered once
 * into the system message.
 *
 * The facts live in settings - `owner.*` for the person, `agentmail.user` for
 * the board's own address - and this is their one rendering: the model reads
 * them, the person writes them through the web page or the console, never the
 * other way around. Every fact empty means no block at all, so a board that
 * was never told sends byte-for-byte the prompt it always did.
 *
 * The whole block rides one `knot_ctx_mem` segment, which escapes it, so a
 * quote or a backslash in a name cannot close the JSON string around it. The
 * frame is fixed text - never the owner's language - so the prefix shape does
 * not change with `owner.lang`, and a steady turn never re-renders it. */

#define OWNER_HEAD "\n\n## Who you work for\n"
#define OWNER_RULE                                                          \
    "An empty field is unknown: ask, do not invent. `email` is the owner's " \
    "address; `mail` is your own. `city` is the owner's city and the place "  \
    "the board is in. This block outranks conversation inference and "       \
    "USER.md; when they disagree, ask instead of editing."

/* The widest the block can be: the header, six fields at their caps plus their
 * labels and newlines, and the rule. Sized with room to spare, because the
 * person owns the caps, not this file. */
#define OWNER_BLOCK_MAX                                                    \
    (sizeof OWNER_HEAD - 1u +                                              \
     (6u + KNOT_OWNER_NAME_MAX + 1u) + (7u + KNOT_OWNER_EMAIL_MAX + 1u) +  \
     (6u + KNOT_OWNER_CITY_MAX + 1u) + (6u + KNOT_LANG_MAX + 1u) +         \
     (6u + KNOT_OWNER_NOTE_MAX + 1u) + (6u + KNOT_AGENTMAIL_USER_MAX + 1u) + \
     (sizeof OWNER_RULE - 1u))

static char g_block[OWNER_BLOCK_MAX] KNOT_EXT_RAM_BSS;

static bool has(const char *v)
{
    return v && v[0];
}

/* Append `s` whole when it fits; a value past its cap was refused at the door,
 * so a cut here would be a bench mistake, and the clamp just keeps it from
 * writing past the buffer. */
static size_t emit(char *buf, size_t cap, size_t at, const char *s)
{
    size_t len = strlen(s);
    size_t take = at < cap && len < cap - at ? len : (at < cap ? cap - at : 0);

    memcpy(buf + at, s, take);
    return at + take;
}

/* One `label: value` line, present only when the value is set. */
static size_t line(char *buf, size_t cap, size_t at, const char *label,
                   const char *value)
{
    if (!has(value))
        return at;

    at = emit(buf, cap, at, label);
    at = emit(buf, cap, at, value);
    return emit(buf, cap, at, "\n");
}

bool knot_ctx_owner(void)
{
    const char *name = knot_settings_owner_name();
    const char *email = knot_settings_owner_email();
    const char *city = knot_settings_owner_city();
    const char *lang = knot_settings_owner_lang();
    const char *note = knot_settings_owner_note();
    const char *mail = knot_settings_agentmail_user();
    size_t at = 0;

    if (!has(name) && !has(email) && !has(city) && !has(lang) && !has(note) &&
        !has(mail))
        return true;

    at = emit(g_block, sizeof g_block, at, OWNER_HEAD);
    at = line(g_block, sizeof g_block, at, "name: ", name);
    at = line(g_block, sizeof g_block, at, "email: ", email);
    at = line(g_block, sizeof g_block, at, "city: ", city);
    at = line(g_block, sizeof g_block, at, "lang: ", lang);
    at = line(g_block, sizeof g_block, at, "note: ", note);
    at = line(g_block, sizeof g_block, at, "mail: ", mail);
    at = emit(g_block, sizeof g_block, at, OWNER_RULE);

    knot_ctx_mem(g_block, at);
    return knot_ctx_ok();
}
