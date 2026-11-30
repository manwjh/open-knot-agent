#include "tools/agentmailtool.h"

#include "knot/args.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "agentmail/agentmail.h"
#include "settings/schema.h"

#include <stdio.h>
#include <string.h>

/* The call's arguments, read whole before anything is dialled.
 *
 * The strings live here rather than in the module because a call is
 * single-flight: the module keeps pointers to them for the whole conversation,
 * and the conversation outlives the step that read the JSON.
 *
 * The server and the account are optional: the board's own mailbox lives in
 * settings (`agentmail.host`, `agentmail.port`, `agentmail.imap`,
 * `agentmail.user`, `agentmail.pass`) and a call may name another for one send.
 * Neither source is guessed at - a send with no server from either is refused
 * in a sentence that says where to put one. */

#define TO_MAX      128u
#define SUBJ_MAX    192u
#define BODY_MAX    KNOT_AGENTMAIL_TEXT_MAX
#define SERVER_MAX  KNOT_AGENTMAIL_HOST_MAX
#define USER_MAX    KNOT_AGENTMAIL_USER_MAX
#define PASS_MAX    KNOT_AGENTMAIL_PASS_MAX
#define FROM_MAX    192u
#define ATTACH_MAX  128u
#define TLS_MAX     12u

static struct {
    knot_agentmail_msg_t msg;

    bool inbox;
    bool read;
    char to[TO_MAX];
    char subject[SUBJ_MAX];
    char body[BODY_MAX + 1u];
    char server[SERVER_MAX + 1u];
    char user[USER_MAX + 1u];
    char pass[PASS_MAX + 1u];
    char from[FROM_MAX];
    char attach[ATTACH_MAX];
    char tls[TLS_MAX];
} g;

/* The same shape every tool uses for a call it will not take: one line, the
 * reason in it, and the call over. */
static knot_tool_rc_t refuse(const char *why)
{
    char line[224];
    int n = snprintf(line, sizeof line, "%s\n", why);

    if (n > 0 && (size_t)n < sizeof line)
        knot_tool_emit(line, (size_t)n);

    return KNOT_TOOL_FAILED;
}

/* An argument, or the setting behind it. The call wins; an empty string from
 * either source means nobody said, which is the caller's problem rather than a
 * value to invent. */
static bool from_call_or_setting(const knot_args_t *args, const char *key,
                                 char *out, size_t cap, const char *setting)
{
    if (knot_arg_text(args->json, args->len, key, out, cap) == KNOT_ARG_OK && out[0])
        return true;

    const char *have = setting;

    if (!have || !have[0])
        return false;

    snprintf(out, cap, "%s", have);
    return true;
}

/* Reading the mailbox: the same account the sending side uses, read with IMAP
 * on the reading host and port. Everything the call may override is the same
 * fields, so there is one place that reads them and two that spend them. */
static knot_tool_rc_t mailbox_start(const knot_args_t *args, bool read)
{
    knot_agentmail_inbox_t in = { 0 };
    long want = 0;

    if (!from_call_or_setting(args, "server", g.server, sizeof g.server,
                              knot_settings_agentmail_imap_host()))
        return refuse("no server: set agentmail.imap on the Mail account page, "
                      "or name one in the call");

    if (!from_call_or_setting(args, "user", g.user, sizeof g.user,
                              knot_settings_agentmail_user()))
        return refuse("no user: set agentmail.user on the Mail account page "
                      "(the full address), or name it in the call");

    if (!from_call_or_setting(args, "pass", g.pass, sizeof g.pass,
                              knot_settings_agentmail_pass()))
        return refuse("no pass: set agentmail.pass on the Mail account page "
                      "(the mail.llmworld.net API key), or give it in the call");

    /* IMAP reads on 993 over TLS; the AgentMail standard fixes it there, so the
     * call may name another port but there is no setting for one. */
    long port = 993;

    if (knot_arg_int(args->json, args->len, "port", &port) != KNOT_ARG_OK)
        port = 993;

    if (knot_arg_int(args->json, args->len, "n", &want) != KNOT_ARG_OK)
        want = 5;

    if (port <= 0 || port > 65535)
        return refuse("that port is not one a socket can open");

    in.host = g.server;
    in.port = (uint16_t)port;
    in.user = g.user;
    in.pass = g.pass;
    in.want = (uint8_t)(want > 0 && want <= 8 ? want : 5);

    /* `n` is the number the listing named when the call reads one message, and
     * the count when it lists. Same field, because a person says the same word
     * for both. */
    knot_tool_rc_t rc = read ? knot_agentmail_read_start(&in, (unsigned)(want > 0 ? want : 0))
                             : knot_agentmail_inbox_start(&in);

    if (rc == KNOT_TOOL_FAILED)
        return refuse(knot_agentmail_result());

    return rc;
}

knot_tool_rc_t knot_agentmailtool_start(const knot_args_t *args, void *ctx)
{
    (void)ctx;

    g.tls[0] = '\0';
    g.from[0] = '\0';
    g.attach[0] = '\0';
    g.subject[0] = '\0';
    g.server[0] = '\0';
    g.user[0] = '\0';
    g.pass[0] = '\0';
    g.inbox = false;
    g.read = false;

    char op[12] = "";

    if (knot_arg_text(args->json, args->len, "op", op, sizeof op) == KNOT_ARG_LONG)
        return refuse("op says send or inbox");

    if (op[0] && (strcmp(op, "inbox") == 0 || strcmp(op, "read") == 0)) {
        g.inbox = true;
        g.read = strcmp(op, "read") == 0;
        return mailbox_start(args, g.read);
    }

    if (op[0] && strcmp(op, "send") != 0)
        return refuse("op says send, inbox or read");

    if (knot_arg_text(args->json, args->len, "to", g.to, sizeof g.to) != KNOT_ARG_OK ||
        !g.to[0])
        return refuse("no to: say whose address it goes to");

    if (!from_call_or_setting(args, "server", g.server, sizeof g.server,
                              knot_settings_agentmail_host()))
        return refuse("no server: set agentmail.host on the Mail account page, "
                      "or name one in the call");

    if (!from_call_or_setting(args, "user", g.user, sizeof g.user,
                              knot_settings_agentmail_user()))
        return refuse("no user: set agentmail.user on the Mail account page "
                      "(the full address), or name it in the call");

    if (!from_call_or_setting(args, "pass", g.pass, sizeof g.pass,
                              knot_settings_agentmail_pass()))
        return refuse("no pass: set agentmail.pass on the Mail account page "
                      "(the mail.llmworld.net API key), or give it in the call");

    /* The body may be empty - a subject-only note is a message - but a call
     * that carries no `body` at all is a call that meant something else. */
    if (knot_arg_text(args->json, args->len, "body", g.body, sizeof g.body) ==
        KNOT_ARG_LONG)
        return refuse("that body is longer than one page: split it or shorten it");

    /* A draft kept on the volume, named by `body_file`, is the body: a
     * scheduled send carries a path to the words the person wrote once, not a
     * copy of them in the schedule row. The file's bytes become the body, and a
     * `body` argument beside it is overridden. */
    char body_file[128] = "";

    if (knot_arg_text(args->json, args->len, "body_file", body_file,
                      sizeof body_file) == KNOT_ARG_LONG)
        return refuse("that body_file path is longer than this tool carries");

    if (body_file[0]) {
        knot_file_t *f = knot_file_open(body_file);

        if (!f)
            return refuse("no file at that body_file path");

        long size = knot_file_size(f);

        if (size < 0 || size > (long)sizeof g.body - 1L) {
            knot_file_close(f);
            return refuse("that draft is longer than one page");
        }

        long got = knot_file_read(f, 0, g.body, (size_t)size);

        knot_file_close(f);

        if (got < 0)
            return refuse("the draft would not read");

        g.body[got] = '\0';
    }

    if (knot_arg_text(args->json, args->len, "subject", g.subject,
                      sizeof g.subject) == KNOT_ARG_LONG)
        return refuse("that subject is longer than one header may carry");

    if (knot_arg_text(args->json, args->len, "from", g.from, sizeof g.from) ==
        KNOT_ARG_LONG)
        return refuse("that from address is longer than a header may carry");

    if (knot_arg_text(args->json, args->len, "attach", g.attach,
                      sizeof g.attach) == KNOT_ARG_LONG)
        return refuse("that attachment path is longer than this tool carries");

    if (knot_arg_text(args->json, args->len, "tls", g.tls, sizeof g.tls) ==
        KNOT_ARG_LONG)
        return refuse("tls says starttls, implicit or none");

    bool implicit = g.tls[0] && strcmp(g.tls, "implicit") == 0;
    bool none = g.tls[0] && strcmp(g.tls, "none") == 0;

    if (g.tls[0] && !implicit && !none && strcmp(g.tls, "starttls") != 0)
        return refuse("tls says starttls, implicit or none");

    long port = 0;

    if (knot_arg_int(args->json, args->len, "port", &port) != KNOT_ARG_OK)
        port = knot_settings_agentmail_port();

    if (port <= 0 || port > 65535)
        return refuse("that port is not one a socket can open");

    g.msg.host = g.server;
    g.msg.port = (uint16_t)port;
    g.msg.user = g.user;
    g.msg.pass = g.pass;
    g.msg.from = g.from[0] ? g.from : NULL;
    g.msg.to = g.to;
    g.msg.subject = g.subject;
    g.msg.body = g.body;
    g.msg.attach = g.attach[0] ? g.attach : NULL;
    /* An explicit `tls` is the caller's word. Otherwise the port decides, which
     * is the convention every mail client follows: 465 is TLS from the first
     * byte, 25 is a relay that speaks none, and everything else - 587 above all
     * - is STARTTLS. */
    if (implicit) {
        g.msg.tls = true;
        g.msg.starttls = false;
    } else if (none) {
        g.msg.tls = false;
        g.msg.starttls = false;
    } else if (g.tls[0]) {
        g.msg.tls = false;
        g.msg.starttls = true;
    } else {
        g.msg.tls = port == 465;
        g.msg.starttls = port != 465 && port != 25;
    }

    knot_tool_rc_t rc = knot_agentmail_start(&g.msg);

    if (rc == KNOT_TOOL_FAILED)
        return refuse(knot_agentmail_result());

    return rc;
}

knot_tool_rc_t knot_agentmailtool_poll(void *ctx)
{
    (void)ctx;

    knot_tool_rc_t rc = knot_agentmail_poll();

    if (rc == KNOT_TOOL_RUNNING)
        return rc;

    const char *text = g.read ? knot_agentmail_read_result()
                     : g.inbox ? knot_agentmail_inbox_result()
                     : knot_agentmail_result();

    /* A listing is up to eight messages, so this holds the whole answer: a
     * buffer that clipped it would emit nothing at all, and an empty result
     * reads like a tool that never ran. */
    char line[768];
    int n = snprintf(line, sizeof line, "%s\n", text);

    if (n > 0) {
        size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1u;

        knot_tool_emit(line, len);
    }

    return rc;
}
