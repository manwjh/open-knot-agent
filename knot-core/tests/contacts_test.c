/* L0: the address book's data layer.
 *
 * The card half is a board's business; what the loop depends on is the answer a
 * call leaves: one line per contact on add, the full line back on get, the type
 * beside a name on list, and the owner's two hard rules - at most one, and never
 * removed. Each case writes through the host's flat file table, so the JSON on
 * the volume is what a reader meets on any board. */

#include "host.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "tools/contactstool.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static bool has(const char *out, const char *needle)
{
    return out && needle && strstr(out, needle) != NULL;
}

static knot_tool_rc_t run(const char *json, char *out, size_t cap)
{
    size_t used = 0;

    out[0] = '\0';
    return knot_contact_run(json, strlen(json), out, cap, &used);
}

static void reset(void)
{
    knot_host_files_erase();
}

static void an_empty_list_says_so(void)
{
    char out[1024];
    knot_tool_rc_t rc = run("{\"op\":\"list\"}", out, sizeof out);

    probe("list: an empty list is DONE, not an error", rc == KNOT_TOOL_DONE);
    probe("list: and says there are none", has(out, "no contacts"));
}

static void add_then_get(void)
{
    char out[1024];
    knot_tool_rc_t rc;

    rc = run("{\"op\":\"add\",\"name\":\"王五\",\"type\":\"owner\",\"email\":\"wang@example.com\"}",
             out, sizeof out);
    probe("add: an owner is accepted", rc == KNOT_TOOL_DONE);
    probe("add: the answer names the contact", has(out, "王五") && has(out, "owner"));

    rc = run("{\"op\":\"get\",\"name\":\"王五\"}", out, sizeof out);
    probe("get: by name returns the full line",
          rc == KNOT_TOOL_DONE && has(out, "wang@example.com"));

    rc = run("{\"op\":\"get\",\"email\":\"wang@example.com\"}", out, sizeof out);
    probe("get: by address returns the line", rc == KNOT_TOOL_DONE && has(out, "王五"));

    rc = run("{\"op\":\"get\",\"name\":\"不存在\"}", out, sizeof out);
    probe("get: a missing name refuses", rc == KNOT_TOOL_FAILED);
}

static void list_and_filter(void)
{
    char out[1024];

    run("{\"op\":\"add\",\"name\":\"王五\",\"type\":\"owner\",\"email\":\"wang@example.com\"}",
        out, sizeof out);
    run("{\"op\":\"add\",\"name\":\"李经理\",\"type\":\"customer\",\"email\":\"li@corp.com\"}",
        out, sizeof out);
    run("{\"op\":\"add\",\"name\":\"张三\",\"type\":\"friend\"}", out, sizeof out);

    run("{\"op\":\"list\"}", out, sizeof out);
    probe("list: names each contact",
          has(out, "王五") && has(out, "李经理") && has(out, "张三"));
    probe("list: shows the type", has(out, "customer") && has(out, "friend"));

    run("{\"op\":\"list\",\"q\":\"customer\"}", out, sizeof out);
    probe("list: a type keeps only that type",
          has(out, "李经理") && !has(out, "王五") && !has(out, "张三"));
}

static void find_matches_a_part(void)
{
    char out[1024];

    run("{\"op\":\"add\",\"name\":\"李经理\",\"type\":\"customer\",\"email\":\"li@corp.com\"}",
        out, sizeof out);
    run("{\"op\":\"find\",\"q\":\"corp\"}", out, sizeof out);
    probe("find: matches part of an address", has(out, "李经理"));

    run("{\"op\":\"find\",\"q\":\"CORP\"}", out, sizeof out);
    probe("find: is case-insensitive", has(out, "李经理"));

    run("{\"op\":\"find\",\"q\":\"zzz\"}", out, sizeof out);
    probe("find: a miss says no match", has(out, "no contact"));
}

static void owner_is_single_and_safe(void)
{
    char out[1024];
    knot_tool_rc_t rc;

    run("{\"op\":\"add\",\"name\":\"王五\",\"type\":\"owner\"}", out, sizeof out);
    rc = run("{\"op\":\"add\",\"name\":\"另一位\",\"type\":\"owner\"}", out, sizeof out);
    probe("owner: a second owner is refused", rc == KNOT_TOOL_FAILED);

    rc = run("{\"op\":\"rm\",\"name\":\"王五\"}", out, sizeof out);
    probe("owner: the owner cannot be removed", rc == KNOT_TOOL_FAILED);

    run("{\"op\":\"get\",\"name\":\"王五\"}", out, sizeof out);
    probe("owner: still present after the refusal", has(out, "owner"));
}

static void rm_squeezes_the_list(void)
{
    char out[1024];
    knot_tool_rc_t rc;

    run("{\"op\":\"add\",\"name\":\"王五\",\"type\":\"owner\"}", out, sizeof out);
    run("{\"op\":\"add\",\"name\":\"张三\",\"type\":\"friend\"}", out, sizeof out);

    rc = run("{\"op\":\"rm\",\"name\":\"张三\"}", out, sizeof out);
    probe("rm: a contact is removed", rc == KNOT_TOOL_DONE);

    rc = run("{\"op\":\"get\",\"name\":\"张三\"}", out, sizeof out);
    probe("rm: it is gone after", rc == KNOT_TOOL_FAILED);

    run("{\"op\":\"list\"}", out, sizeof out);
    probe("rm: the owner stays", has(out, "王五"));
}

static void a_quoted_name_round_trips(void)
{
    char out[1024];
    knot_tool_rc_t rc;

    rc = run("{\"op\":\"add\",\"name\":\"钱\\\"多\\\"\",\"type\":\"other\"}",
             out, sizeof out);
    probe("escape: a quoted name is accepted", rc == KNOT_TOOL_DONE);

    rc = run("{\"op\":\"get\",\"name\":\"钱\\\"多\\\"\"}", out, sizeof out);
    probe("escape: and reads back by the same name", rc == KNOT_TOOL_DONE);
}

static void a_colleague_is_kept_apart(void)
{
    char out[1024];
    knot_tool_rc_t rc;

    rc = run("{\"op\":\"add\",\"name\":\"李铜平\",\"type\":\"colleague\","
             "\"email\":\"li@example.com\"}", out, sizeof out);
    probe("colleague: accepted as a type", rc == KNOT_TOOL_DONE);

    run("{\"op\":\"list\"}", out, sizeof out);
    probe("colleague: listed under its own type", has(out, "colleague"));

    run("{\"op\":\"list\",\"q\":\"colleague\"}", out, sizeof out);
    probe("colleague: a type filter keeps only it",
          has(out, "李铜平"));

    rc = run("{\"op\":\"add\",\"name\":\"张三\",\"type\":\"老板\"}", out, sizeof out);
    probe("colleague: an unknown type is refused", rc == KNOT_TOOL_FAILED);
}

int main(void)
{
    knot_host_set_root("contacts-test");
    knot_host_files_erase();

    an_empty_list_says_so();
    reset();
    add_then_get();
    reset();
    list_and_filter();
    reset();
    find_matches_a_part();
    reset();
    owner_is_single_and_safe();
    reset();
    rm_squeezes_the_list();
    reset();
    a_quoted_name_round_trips();
    reset();
    a_colleague_is_kept_apart();

    if (g_failures) {
        fprintf(stderr, "contacts: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("contacts: %u checks passed\n", g_checks);
    return 0;
}
