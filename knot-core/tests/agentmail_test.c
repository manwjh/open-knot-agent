/* L0: one message out, over a scripted SMTP peer.
 *
 * The host has no mail server, so one is scripted: the greeting, the capability
 * lines, the STARTTLS handshake, the two 334 challenges and the codes that
 * accept a message. What the client writes back is kept whole, and that
 * transcript is the subject of this scan - the order of the commands, the
 * encoded credentials, the date and message id that must be there, the body
 * round-tripping through base64, and the terminator that may only appear where
 * the protocol says it may.
 *
 * A real server and a real certificate are what the K10 board proves; this scan
 * is the part that can be wrong on any board. */

#include "host.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot_internal.h"
#include "agentmail/agentmail.h"
#include "tools/agentmailtool.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;
static char g_root[256];

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static bool contains(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
}

/* The peer, in the order the client has to meet it: one greeting, EHLO's
 * multiline capabilities, the STARTTLS upgrade and its own EHLO, the two halves
 * of AUTH LOGIN, and then the four codes that take a message. */
static const char *const PEER_OK[] = {
    "220 bench.local ESMTP knot\r\n",
    "250-bench.local\r\n",
    "250-STARTTLS\r\n",
    "250 AUTH LOGIN PLAIN\r\n",
    "220 2.0.0 ready to start TLS\r\n",
    "250-bench.local\r\n",
    "250 AUTH LOGIN PLAIN\r\n",
    "334 VXNlcm5hbWU6\r\n",
    "334 UGFzc3dvcmQ6\r\n",
    "235 2.7.0 accepted\r\n",
    "250 2.1.0 sender ok\r\n",
    "250 2.1.5 recipient ok\r\n",
    "354 start mail input\r\n",
    "250 2.0.0 queued as 7B3\r\n",
    "221 2.0.0 bye\r\n"
};

/* The same peer, refusing the account: the answer's words are the diagnosis, so
 * the scan holds the client to keeping them. */
static const char *const PEER_REFUSED[] = {
    "220 bench.local ESMTP knot\r\n",
    "250-bench.local\r\n",
    "250 AUTH LOGIN PLAIN\r\n",
    "334 VXNlcm5hbWU6\r\n",
    "334 UGFzc3dvcmQ6\r\n",
    "535 5.7.8 Username and Password not accepted\r\n"
};

/* A peer that takes a single-part message: one EHLO line, no upgrade, and the
 * same four codes. This is the message most sends are. */
static const char *const PEER_SIMPLE[] = {
    "220 bench.local ESMTP knot\r\n",
    "250 bench.local\r\n",
    "334 VXNlcm5hbWU6\r\n",
    "334 UGFzc3dvcmQ6\r\n",
    "235 2.7.0 accepted\r\n",
    "250 2.1.0 sender ok\r\n",
    "250 2.1.5 recipient ok\r\n",
    "354 start mail input\r\n",
    "250 2.0.0 queued as 91C\r\n",
    "221 2.0.0 bye\r\n"
};

/* An IMAP peer, as the AgentMail standard spells it: the greeting, a tagged
 * LOGIN, EXAMINE naming two messages, and one header FETCH per message, newest
 * first. The subjects are encoded the way a Chinese mailbox sends them, because
 * decoding them is the point. The `{NNN}` on each FETCH line is the literal's
 * byte count, and the bytes follow before the `)` that closes the line. */
static const char *const PEER_IMAP[] = {
    "* OK [CAPABILITY IMAP4rev1] Dovecot ready.\r\n",
    "a1 OK Logged in.\r\n",
    "* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n",
    "* 2 EXISTS\r\n",
    "* 0 RECENT\r\n",
    "* OK [UIDVALIDITY 1] UIDs valid\r\n",
    "a2 OK [READ-ONLY] Examine completed.\r\n",
    "* 2 FETCH (RFC822.SIZE 3400 BODY[HEADER.FIELDS (FROM SUBJECT DATE)] {104}\r\n",
    "From: Wang <wang@example.com>\r\n",
    "Subject: =?utf-8?B?5rWL6K+V?=\r\n",
    "Date: Wed, 18 Nov 2026 09:24:53 +0800\r\n",
    ")\r\n",
    "a3 OK Fetch completed.\r\n",
    "* 1 FETCH (RFC822.SIZE 1200 BODY[HEADER.FIELDS (FROM SUBJECT DATE)] {81}\r\n",
    "From: <k10@llmworld.net>\r\n",
    "Subject: hello\r\n",
    "Date: Tue, 17 Nov 2026 22:50:12 +0800\r\n",
    ")\r\n",
    "a4 OK Fetch completed.\r\n",
    "a5 OK Logout completed.\r\n"
};

/* One message fetched whole: a plain part in base64, which is what a Chinese
 * mailbox sends and what a person cannot read until it is decoded. The body
 * arrives as one BODY[] literal. */
static const char *const PEER_READ[] = {
    "* OK Dovecot ready.\r\n",
    "a1 OK Logged in.\r\n",
    "* 2 EXISTS\r\n",
    "a2 OK Examine completed.\r\n",
    "* 2 FETCH (BODY[] {212}\r\n",
    "From: Wang <wang@example.com>\r\n",
    "Subject: =?utf-8?B?5rWL6K+V?=\r\n",
    "Date: Wed, 18 Nov 2026 09:24:53 +0800\r\n",
    "Content-Type: text/plain; charset=UTF-8\r\n",
    "Content-Transfer-Encoding: base64\r\n",
    "\r\n",
    "aGVsbG8gZnJvbSB0aGUgYm9hcmQK\r\n",
    ")\r\n",
    "a3 OK Fetch completed.\r\n",
    "a4 OK Logout completed.\r\n"
};

/* A message in two parts, which is what most mail is: the text a person reads
 * and an HTML copy of it. Only the text part becomes the `.txt`. */
static const char *const PEER_MULTI[] = {
    "* OK Dovecot ready.\r\n",
    "a1 OK Logged in.\r\n",
    "* 3 EXISTS\r\n",
    "a2 OK Examine completed.\r\n",
    "* 3 FETCH (BODY[] {369}\r\n",
    "From: Wang <wang@example.com>\r\n",
    "Subject: multipart\r\n",
    "Date: Wed, 18 Nov 2026 09:24:53 +0800\r\n",
    "MIME-Version: 1.0\r\n",
    "Content-Type: multipart/alternative; boundary=\"knot-test\"\r\n",
    "\r\n",
    "--knot-test\r\n",
    "Content-Type: text/plain; charset=UTF-8\r\n",
    "Content-Transfer-Encoding: base64\r\n",
    "\r\n",
    "bXVsdGlwYXJ0IHRleHQK\r\n",
    "--knot-test\r\n",
    "Content-Type: text/html; charset=UTF-8\r\n",
    "\r\n",
    "<p>html</p>\r\n",
    "--knot-test--\r\n",
    ")\r\n",
    "a3 OK Fetch completed.\r\n",
    "a4 OK Logout completed.\r\n"
};

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-agentmail-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "agentmail: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;

    return knot_settings_open(knot_host_kv()) == 0;
}

/* A decoder that is not the encoder: the body is proven by what comes out of
 * the message, not by what went into it. */
static size_t b64_decode(const char *in, size_t len, char *out, size_t cap)
{
    unsigned acc = 0;
    unsigned bits = 0;
    size_t n = 0;

    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        unsigned v;

        if (c >= 'A' && c <= 'Z')
            v = (unsigned)(c - 'A');
        else if (c >= 'a' && c <= 'z')
            v = (unsigned)(c - 'a') + 26u;
        else if (c >= '0' && c <= '9')
            v = (unsigned)(c - '0') + 52u;
        else if (c == '+')
            v = 62u;
        else if (c == '/')
            v = 63u;
        else if (c == '=')
            break;
        else
            continue;           /* CR, LF and anything a header wrapped */

        acc = (acc << 6) | v;
        bits += 6u;

        if (bits >= 8u) {
            bits -= 8u;

            if (n < cap)
                out[n++] = (char)((acc >> bits) & 0xffu);
        }
    }

    return n;
}

/* Every line a message may carry is at most 998 bytes, and a base64 line is
 * seventy-six; a peek at both is what catches an encoder that forgot to wrap. */
static bool lines_within(const char *text, size_t max)
{
    size_t run = 0;

    for (const char *at = text; *at; at++) {
        if (*at == '\n') {
            if (run > max)
                return false;
            run = 0;
            continue;
        }
        if (*at != '\r')
            run++;
    }

    return run <= max;
}

/* No line ending may be bare: SMTP's lines end CRLF, and a server that meets a
 * lone LF is within its rights to read the message as corrupt. */
static bool crlf_only(const char *text)
{
    for (const char *at = text; *at; at++) {
        if (*at == '\n' && (at == text || at[-1] != '\r'))
            return false;
    }

    return true;
}

static const char *find(const char *hay, const char *needle)
{
    return hay ? strstr(hay, needle) : NULL;
}

/* One send to the end. The module is driven the way the loop drives it: poll
 * until it stops running. */
static knot_tool_rc_t drive(void)
{
    knot_tool_rc_t rc = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && rc == KNOT_TOOL_RUNNING; i++)
        rc = knot_agentmail_poll();

    return rc;
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "agentmail: boot failed\n");
        return 1;
    }

    static const char TEXT[] =
        "Report for the week.\n"
        ".not a terminator, a line that starts with a dot\n"
        "温度 21.4 C, humidity 48%\n";

    static const char FILE_BYTES[] = "col,hits\n/a,3\n/b,11\n";

    if (knot_file_write("notes/report.csv", FILE_BYTES, sizeof FILE_BYTES - 1) !=
        (long)(sizeof FILE_BYTES - 1)) {
        fprintf(stderr, "agentmail: cannot write the attachment\n");
        return 1;
    }

    /* The row exists before the send does: a table without `agentmail` is a model
     * told the board cannot write one. */
    size_t rows = 0;
    const knot_tool_t *table = knot_rows_shared(&rows);
    bool offered = false;

    for (size_t i = 0; i < rows; i++)
        offered = offered || strcmp(table[i].name, KNOT_AGENTMAIL_TOOL_NAME) == 0;

    probe("the table offers agentmail", offered);

    knot_agentmail_msg_t m = {
        .host = "smtp.bench.local",
        .port = 587,
        .user = "bench@test.local",
        .pass = "s3cret",
        .from = NULL,
        .to = "ops@example.com",
        .subject = "会议记录 — the week",
        .body = TEXT,
        .attach = "notes/report.csv",
        .tls = false,
        .starttls = true
    };

    knot_host_net_script(PEER_OK, (int)(sizeof PEER_OK / sizeof PEER_OK[0]));

    probe("start dials", knot_agentmail_start(&m) == KNOT_TOOL_RUNNING);
    probe("the send finishes", drive() == KNOT_TOOL_DONE);
    probe("the answer names the recipient",
          contains(knot_agentmail_result(), "sent to ops@example.com"));

    size_t wlen = 0;
    const char *w = knot_host_net_written(&wlen);

    probe("the transcript is not empty", wlen > 0);
    probe("the first line is the greeting's answer, not something earlier",
          w && w[0] == 'E');
    probe("EHLO comes before STARTTLS", contains(w, "EHLO knot.local\r\nSTARTTLS\r\n"));
    probe("EHLO is asked again after the upgrade",
          contains(w, "STARTTLS\r\nEHLO knot.local\r\nAUTH LOGIN\r\n"));
    probe("the sender is the account", contains(w, "MAIL FROM:<bench@test.local>\r\n"));
    probe("the recipient is the call's", contains(w, "RCPT TO:<ops@example.com>\r\n"));
    probe("DATA opens the message", contains(w, "AUTH LOGIN\r\n") &&
          contains(w, "\r\nDATA\r\n"));
    probe("the message ends with a dot line", contains(w, "\r\n.\r\nQUIT\r\n"));
    probe("no bare line ending", crlf_only(w));

    /* AUTH: the line after AUTH LOGIN is the account, encoded; the one after it
     * is the password. Both are decoded here rather than compared to an encoder
     * this suite does not share. */
    const char *auth = find(w, "AUTH LOGIN\r\n");
    const char *user_line = auth ? auth + strlen("AUTH LOGIN\r\n") : NULL;
    const char *user_end = user_line ? find(user_line, "\r\n") : NULL;
    const char *pass_line = user_end ? user_end + 2 : NULL;
    const char *pass_end = pass_line ? find(pass_line, "\r\n") : NULL;

    char decoded[128];

    size_t n = (user_line && user_end)
        ? b64_decode(user_line, (size_t)(user_end - user_line), decoded,
                     sizeof decoded - 1u)
        : 0;

    decoded[n] = '\0';
    probe("AUTH LOGIN carries the account", n > 0 && strcmp(decoded, "bench@test.local") == 0);

    n = (pass_line && pass_end)
        ? b64_decode(pass_line, (size_t)(pass_end - pass_line), decoded,
                     sizeof decoded - 1u)
        : 0;

    decoded[n] = '\0';
    probe("AUTH LOGIN carries the password", n > 0 && strcmp(decoded, "s3cret") == 0);

    /* The headers a receiving server judges a message by. */
    probe("the message has a From", contains(w, "From: bench@test.local\r\n"));
    probe("the message has a To", contains(w, "To: ops@example.com\r\n"));
    probe("the subject is an encoded word when it is not ASCII",
          contains(w, "Subject: =?UTF-8?B?"));
    probe("the message has a Date", contains(w, "Date: "));
    probe("the message has a Message-ID", contains(w, "Message-ID: <knot."));

    /* The text part: everything between the blank line after its headers and the
     * attachment's boundary, decoded back to what the caller wrote. */
    const char *text_head = find(w, "Content-Transfer-Encoding: base64\r\n\r\n");
    const char *text_body = text_head ? text_head + strlen("Content-Transfer-Encoding: base64\r\n\r\n")
                                      : NULL;
    const char *text_end = text_body ? find(text_body, "--knot-") : NULL;

    char body[1024];
    size_t body_len = (text_body && text_end)
        ? b64_decode(text_body, (size_t)(text_end - text_body), body, sizeof body)
        : 0;

    probe("the text part is there", text_body && text_end);
    probe("the body comes back whole",
          body_len == strlen(TEXT) && memcmp(body, TEXT, body_len) == 0);
    probe("no line in the message is over the limit", lines_within(w, 998));

    /* The attachment: after its own header block, decoded back to the file. */
    const char *att = find(w, "Content-Disposition: attachment; filename=\"report.csv\"");
    const char *att_body = att ? find(att, "\r\n\r\n") : NULL;

    char file[256];
    size_t file_len = 0;

    if (att_body) {
        att_body += 4;
        const char *att_end = strstr(att_body, "\r\n--knot-");

        file_len = att_end ? b64_decode(att_body, (size_t)(att_end - att_body), file,
                                        sizeof file) : 0;
    }

    probe("the attachment is named", att != NULL);
    probe("the attachment comes back whole",
          file_len == sizeof FILE_BYTES - 1 && memcmp(file, FILE_BYTES, file_len) == 0);

    /* A second send: the account is refused, and the server's own words are what
     * the model reads back. */
    knot_host_net_script(PEER_REFUSED, (int)(sizeof PEER_REFUSED / sizeof PEER_REFUSED[0]));

    m.starttls = false;

    probe("a second send starts", knot_agentmail_start(&m) == KNOT_TOOL_RUNNING);
    probe("the refusal is reported", drive() == KNOT_TOOL_FAILED);
    probe("the refusal keeps the server's words",
          contains(knot_agentmail_result(), "535") &&
          contains(knot_agentmail_result(), "Username and Password not accepted"));
    probe("the refusal names the step", contains(knot_agentmail_result(), "auth:"));

    knot_agentmail_cancel();

    /* A third send with nothing attached: one part, no boundary, and the body
     * still the caller's bytes. */
    knot_host_net_script(PEER_SIMPLE, (int)(sizeof PEER_SIMPLE / sizeof PEER_SIMPLE[0]));

    m.attach = NULL;
    m.starttls = false;
    m.from = "bench@test.local";
    m.subject = "plain";

    probe("a plain send starts", knot_agentmail_start(&m) == KNOT_TOOL_RUNNING);
    probe("a plain send finishes", drive() == KNOT_TOOL_DONE);

    w = knot_host_net_written(&wlen);

    probe("a plain message is one part",
          contains(w, "Content-Type: text/plain; charset=UTF-8\r\n") &&
          !contains(w, "--knot-"));

    const char *p_head = find(w, "Content-Transfer-Encoding: base64\r\n\r\n");
    const char *p_end = find(p_head ? p_head : "", "\r\n.\r\n");

    body_len = (p_head && p_end)
        ? b64_decode(p_head + strlen("Content-Transfer-Encoding: base64\r\n\r\n"),
                     (size_t)(p_end - (p_head + strlen("Content-Transfer-Encoding: base64\r\n\r\n"))),
                     body, sizeof body)
        : 0;

    probe("a plain body comes back whole",
          body_len == strlen(TEXT) && memcmp(body, TEXT, body_len) == 0);

    /* The row with nothing provisioned: the host ships pointed at llmworld.net,
     * but a board with no account says where one goes rather than dialling. */
    static const char BARE[] =
        "{\"to\":\"ops@example.com\",\"subject\":\"x\",\"body\":\"y\"}";

    knot_args_t bare = { BARE, sizeof BARE - 1u };

    probe("a send with no account is refused",
          knot_agentmailtool_start(&bare, NULL) == KNOT_TOOL_FAILED);

    /* The account the board keeps: the same call with no server and no
     * credentials, and the settings carry it. This is what the row does when a
     * person has provisioned a mailbox. */
    probe("the mailbox can be provisioned",
          knot_settings_set("agentmail.host", "smtp.bench.local") == KNOT_SET_OK &&
          knot_settings_set("agentmail.port", "587") == KNOT_SET_OK &&
          knot_settings_set("agentmail.user", "board@llmworld.net") == KNOT_SET_OK &&
          knot_settings_set("agentmail.pass", "s3cret") == KNOT_SET_OK);

    static const char ARGS[] =
        "{\"to\":\"ops@example.com\",\"subject\":\"from settings\","
        "\"body\":\"hello\"}";

    knot_args_t a = { ARGS, sizeof ARGS - 1u };

    /* 587 with no `tls` in the call: the port is what asks for the upgrade, so
     * this is the full STARTTLS dialogue rather than the plain one. */
    knot_host_net_script(PEER_OK, (int)(sizeof PEER_OK / sizeof PEER_OK[0]));

    probe("a send reads the mailbox from settings",
          knot_agentmailtool_start(&a, NULL) == KNOT_TOOL_RUNNING);

    knot_tool_rc_t driven = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && driven == KNOT_TOOL_RUNNING; i++)
        driven = knot_agentmailtool_poll(NULL);

    probe("the settings send finishes", driven == KNOT_TOOL_DONE);

    w = knot_host_net_written(&wlen);

    probe("the sender is the provisioned account",
          contains(w, "MAIL FROM:<board@llmworld.net>\r\n"));
    probe("the recipient is still the call's",
          contains(w, "RCPT TO:<ops@example.com>\r\n"));

    /* A scheduled send names a draft on the volume rather than carrying the
     * words: `body_file` reads the file into the body, so a once row points at
     * a message written earlier without a copy of it in the schedule. */
    static const char DRAFT[] = "The words were written ahead of time.\n";

    probe("a draft is written",
          knot_file_write("notes/draft.txt", DRAFT, sizeof DRAFT - 1) ==
          (long)(sizeof DRAFT - 1));

    static const char DRAFT_ARGS[] =
        "{\"to\":\"ops@example.com\",\"subject\":\"draft\","
        "\"body_file\":\"notes/draft.txt\"}";

    knot_args_t da = { DRAFT_ARGS, sizeof DRAFT_ARGS - 1u };

    knot_host_net_script(PEER_OK, (int)(sizeof PEER_OK / sizeof PEER_OK[0]));

    probe("the draft send starts", knot_agentmailtool_start(&da, NULL) == KNOT_TOOL_RUNNING);

    driven = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && driven == KNOT_TOOL_RUNNING; i++)
        driven = knot_agentmailtool_poll(NULL);

    probe("the draft send finishes", driven == KNOT_TOOL_DONE);

    w = knot_host_net_written(&wlen);

    const char *d_head = find(w, "Content-Transfer-Encoding: base64\r\n\r\n");
    const char *d_end = find(d_head ? d_head : "", "\r\n.\r\n");

    char dbuf[512];
    size_t dlen = (d_head && d_end)
        ? b64_decode(d_head + strlen("Content-Transfer-Encoding: base64\r\n\r\n"),
                     (size_t)(d_end - (d_head + strlen("Content-Transfer-Encoding: base64\r\n\r\n"))),
                     dbuf, sizeof dbuf)
        : 0;

    probe("the draft body comes back whole",
          dlen == strlen(DRAFT) && memcmp(dbuf, DRAFT, dlen) == 0);

    /* A path that names nothing is refused in one sentence, not dialled. */
    static const char MISSING_ARGS[] =
        "{\"to\":\"ops@example.com\",\"subject\":\"x\","
        "\"body_file\":\"notes/no-such.txt\"}";

    knot_args_t no_draft = { MISSING_ARGS, sizeof MISSING_ARGS - 1u };

    probe("a missing draft is refused",
          knot_agentmailtool_start(&no_draft, NULL) == KNOT_TOOL_FAILED);

    /* Reading: the same account, listed by IMAP. The newest is named first and
     * its subject comes back as text, not as an encoded word. */
    knot_host_net_script(PEER_IMAP, (int)(sizeof PEER_IMAP / sizeof PEER_IMAP[0]));

    knot_agentmail_inbox_t in = { "mail.bench.local", 993, "board@llmworld.net", "s3cret", 2 };

    probe("the listing starts", knot_agentmail_inbox_start(&in) == KNOT_TOOL_RUNNING);

    knot_tool_rc_t listed = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && listed == KNOT_TOOL_RUNNING; i++)
        listed = knot_agentmail_poll();

    const char *ans = knot_agentmail_inbox_result();

    probe("the listing finishes", listed == KNOT_TOOL_DONE);
    probe("it names the count", contains(ans, "2 in the inbox, newest first"));
    probe("it decodes the encoded subject", contains(ans, "测试"));
    probe("it names the sender", contains(ans, "wang@example.com"));
    probe("it carries the size", contains(ans, "3400 B"));

    const char *newest = find(ans, "2026-11-18");
    const char *older = find(ans, "2026-11-17");

    probe("the newest is named first", newest && older && newest < older);

    /* The same read through the row. The listing is longer than one short
     * buffer, and an answer that does not reach the call is an empty result
     * that reads like a tool which never ran. */
    static char captured[1024];
    static uint16_t captured_len;
    static bool captured_trunc;

    captured_len = 0;
    captured[0] = '\0';
    knot_host_net_script(PEER_IMAP, (int)(sizeof PEER_IMAP / sizeof PEER_IMAP[0]));
    knot_tools_sink(captured, sizeof captured, &captured_len, &captured_trunc, "t0");

    static const char INBOX_ARGS[] = "{\"op\":\"inbox\",\"n\":2}";
    knot_args_t ia = { INBOX_ARGS, sizeof INBOX_ARGS - 1u };

    probe("the row starts the read", knot_agentmailtool_start(&ia, NULL) == KNOT_TOOL_RUNNING);

    knot_tool_rc_t row = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && row == KNOT_TOOL_RUNNING; i++)
        row = knot_agentmailtool_poll(NULL);

    knot_tools_sink(NULL, 0, NULL, NULL, NULL);

    captured[captured_len < sizeof captured ? captured_len : sizeof captured - 1u] = '\0';

    probe("the row answers", row == KNOT_TOOL_DONE);
    probe("the row's answer reaches the call", contains(captured, "2 in the inbox"));
    probe("the row's answer carries the subject", contains(captured, "测试"));

    /* One message, onto the volume: the raw bytes and the decoded text. */
    static const char RETR_ARGS[] = "{\"op\":\"read\",\"n\":2}";
    knot_args_t ra = { RETR_ARGS, sizeof RETR_ARGS - 1u };

    captured_len = 0;
    captured[0] = '\0';
    knot_host_net_script(PEER_READ, (int)(sizeof PEER_READ / sizeof PEER_READ[0]));
    knot_tools_sink(captured, sizeof captured, &captured_len, &captured_trunc, "t1");

    probe("the read starts", knot_agentmailtool_start(&ra, NULL) == KNOT_TOOL_RUNNING);

    knot_tool_rc_t rd = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && rd == KNOT_TOOL_RUNNING; i++)
        rd = knot_agentmailtool_poll(NULL);

    knot_tools_sink(NULL, 0, NULL, NULL, NULL);
    captured[captured_len < sizeof captured ? captured_len : sizeof captured - 1u] = '\0';

    probe("the read finishes", rd == KNOT_TOOL_DONE);
    probe("the read names the raw file", contains(captured, "inbox/agentmail-"));
    probe("the read names the text file", contains(captured, ".txt ("));

    /* The decoded text is what a person reads, so it is what the scan compares:
     * the base64 in the message must come out as the sentence that went in. */
    static const char EXPECT[] = "hello from the board\n";
    char path[96] = "";
    const char *line = find(captured, ".txt (");

    if (line) {
        const char *start = line;

        while (start > captured && start[-1] != '\n')
            start--;

        size_t len = (size_t)((strstr(start, " (") ? strstr(start, " (") : line) - start);

        if (len < sizeof path) {
            memcpy(path, start, len);
            path[len] = '\0';
        }
    }

    probe("the text file is on the volume", path[0] && knot_file_exists(path));

    knot_file_t *tf = path[0] ? knot_file_open(path) : NULL;
    char got[128];
    long got_n = tf ? knot_file_read(tf, 0, got, sizeof got - 1u) : -1;

    if (tf)
        knot_file_close(tf);

    if (got_n < 0)
        got_n = 0;

    got[got_n] = '\0';

    probe("the decoded text is the message", strcmp(got, EXPECT) == 0);

    /* The same read, on a message with a text part and an HTML one. */
    static const char MULTI_ARGS[] = "{\"op\":\"read\",\"n\":3}";
    knot_args_t ma = { MULTI_ARGS, sizeof MULTI_ARGS - 1u };

    captured_len = 0;
    captured[0] = '\0';
    knot_host_net_script(PEER_MULTI, (int)(sizeof PEER_MULTI / sizeof PEER_MULTI[0]));
    knot_tools_sink(captured, sizeof captured, &captured_len, &captured_trunc, "t2");

    probe("a multipart read starts", knot_agentmailtool_start(&ma, NULL) == KNOT_TOOL_RUNNING);

    knot_tool_rc_t mr = KNOT_TOOL_RUNNING;

    for (unsigned i = 0; i < 2000u && mr == KNOT_TOOL_RUNNING; i++)
        mr = knot_agentmailtool_poll(NULL);

    knot_tools_sink(NULL, 0, NULL, NULL, NULL);
    captured[captured_len < sizeof captured ? captured_len : sizeof captured - 1u] = '\0';

    probe("a multipart read finishes", mr == KNOT_TOOL_DONE);

    char mpath[96] = "";
    const char *mline = find(captured, ".txt (");

    if (mline) {
        const char *start = mline;

        while (start > captured && start[-1] != '\n')
            start--;

        size_t len = (size_t)((strstr(start, " (") ? strstr(start, " (") : mline) - start);

        if (len < sizeof mpath) {
            memcpy(mpath, start, len);
            mpath[len] = '\0';
        }
    }

    knot_file_t *mf = mpath[0] ? knot_file_open(mpath) : NULL;
    char mtext[128];
    long mlen = mf ? knot_file_read(mf, 0, mtext, sizeof mtext - 1u) : -1;

    if (mf)
        knot_file_close(mf);

    if (mlen < 0)
        mlen = 0;

    mtext[mlen] = '\0';

    probe("a multipart message yields its text part",
          strcmp(mtext, "multipart text\n") == 0);

    if (g_failures) {
        fprintf(stderr, "agentmail: %u of %u checks failed\n", g_failures, g_checks);
        return 1;
    }

    printf("agentmail: %u checks passed\n", g_checks);
    return 0;
}
