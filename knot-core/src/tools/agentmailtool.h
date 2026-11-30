#ifndef KNOT_AGENTMAILTOOL_H
#define KNOT_AGENTMAILTOOL_H

#include "knot/tool.h"

/* The row's two halves: `start` reads the call and dials, `poll` carries the
 * conversation. Both are in `tools.c`'s table under the name above. */
knot_tool_rc_t knot_agentmailtool_start(const knot_args_t *args, void *ctx);
knot_tool_rc_t knot_agentmailtool_poll(void *ctx);

/* Sending a message, as the model asks for it.
 *
 * The server and the account are arguments rather than settings, for the reason
 * the Knot station's site and token are: which mailbox a board speaks for is
 * knowledge that changes without a reflash, and the skill beside the rules for
 * what may be sent is where it lives. What the tool keeps is the conversation.
 */
#define KNOT_AGENTMAIL_TOOL_NAME "agentmail"

#define KNOT_AGENTMAIL_TOOL_SUMMARY \
    "The board's mailbox. op=send sends one email over SMTP; op=inbox names the " \
    "newest messages (sender, date, subject) with IMAP and leaves them on the " \
    "server; op=read fetches one of them onto the volume as .eml, plus decoded " \
    ".txt when it is plain text. The account is provisioned on the Mail account " \
    "page (username is the full address, password is the mail.llmworld.net API " \
    "key) and read from settings (agentmail.host/port/imap/user/pass) unless " \
    "the call names one. One agentmail call at a time."

#define KNOT_AGENTMAIL_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\",\"enum\":[\"send\",\"inbox\",\"read\"]}," \
    "\"to\":{\"type\":\"string\",\"description\":\"send: recipient address\"}," \
    "\"subject\":{\"type\":\"string\",\"description\":\"send: subject\"}," \
    "\"body\":{\"type\":\"string\",\"description\":\"send: UTF-8 text\"}," \
    "\"body_file\":{\"type\":\"string\",\"description\":\"send: volume path " \
    "whose file is the body; overrides body\"}," \
    "\"n\":{\"type\":\"integer\",\"description\":\"inbox: how many newest, up " \
    "to 8; read: the number the listing named\"}," \
    "\"server\":{\"type\":\"string\",\"description\":\"SMTP host (send) or " \
    "IMAP host (inbox/read)\"}," \
    "\"port\":{\"type\":\"integer\",\"description\":\"default agentmail.port " \
    "(send) or agentmail.imap (read)\"}," \
    "\"user\":{\"type\":\"string\",\"description\":\"the full mailbox address " \
    "(also the From address when it is one)\"}," \
    "\"pass\":{\"type\":\"string\",\"description\":\"the mail.llmworld.net " \
    "API key\"}," \
    "\"from\":{\"type\":\"string\",\"description\":\"From address\"}," \
    "\"tls\":{\"type\":\"string\",\"enum\":[\"starttls\",\"implicit\",\"none\"]," \
    "\"description\":\"default starttls\"}," \
    "\"attach\":{\"type\":\"string\",\"description\":\"volume path to attach\"}}," \
    "\"required\":[]}"

#endif
