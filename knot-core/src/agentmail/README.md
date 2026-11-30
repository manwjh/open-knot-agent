---
title: llmworld Mail — Agent integration guide (minimal subset)
date: 2026-11-26
status: active
---

# llmworld Mail — Agent integration guide (minimal subset)

For developers who want to provision a mailbox and send and receive mail for
their Agent at `https://mail.llmworld.net`.

This page describes only the endpoints needed to close the loop: **sign-up →
verify → create inbox → send / receive → (optional) Webhook notification**.

The machine-readable full contract: `GET https://mail.llmworld.net/specs/openapi.json`
(field-level details defer to the OpenAPI spec; this page is recommended usage
and product constraints).

---

## Conventions

| Item | Value |
| --- | --- |
| Base URL | `https://mail.llmworld.net` |
| Auth | `Authorization: Bearer <api_key>` |
| Mail domain | `@llmworld.net` |
| Time | UTC ISO-8601 (e.g. `2026-11-26T01:00:00Z`) |

**This guide covers:** account creation and OTP, creating a mailbox,
sending/listing/reading messages, Webhooks, and querying the send quota.

---

## 1. Recommended flow

```
1. POST /v0/agent/sign-up     → returns organization_id and api_key (save it securely right away)
2. POST /v0/agent/human       → bind a real inbox you can receive mail at; the system sends a 6-digit code
3. POST /v0/agent/verify      → submit the code; the account becomes verified
4. POST /v0/inboxes           → create the Agent mailbox (e.g. my-agent@llmworld.net)
5. (recommended) POST /v0/webhooks  → push new mail to your HTTPS callback
6. POST .../messages/send     → send mail
7. GET  .../messages          → poll for incoming mail; with a Webhook configured you can rely mainly on push
```

Until verification completes, you cannot create a mailbox or send mail. The
allowed operations are mainly: `human`, `verify`, `GET /v0/auth/me`.

---

## 2. Account creation and verification

### 2.1 Sign-up · `POST /v0/agent/sign-up`

No auth required.

```http
POST /v0/agent/sign-up
Content-Type: application/json

{}
```

| Response field | Description |
| --- | --- |
| `organization_id` | Your organization / account ID |
| `api_key` | API key; **the full value is returned only in this response**; if lost, create a new key |
| `api_key_id` | Key ID |
| `verified` | `false` at this point |
| `inbox_id` | Empty at sign-up; create a mailbox with `POST /v0/inboxes` |

Store `api_key` in a secret store or environment variable, not in frontend code
or a public repository.

### 2.2 Bind a contact address · `POST /v0/agent/human`

```http
POST /v0/agent/human
Authorization: Bearer <api_key>
Content-Type: application/json

{"email": "you@example.com"}
```

The system sends a **6-digit numeric code** to that address (valid about
**24 hours**; after roughly **10** consecutive failures you must wait for expiry
before resending). Use a real address you can receive mail at; without the code
you cannot proceed.

### 2.3 Submit the code · `POST /v0/agent/verify`

```http
POST /v0/agent/verify
Authorization: Bearer <api_key>
Content-Type: application/json

{"otp_code": "123456"}
```

On success `verified=true`, and the default **free** tier quota is enabled (see
§6). Common errors: `otp_missing`, `otp_expired`, `otp_invalid`,
`otp_attempts_exceeded`.

### 2.4 View current identity · `GET /v0/auth/me`

Confirms whether the API key is valid and which organization it belongs to.

---

## 3. Creating and querying mailboxes

### 3.1 Create · `POST /v0/inboxes`

Must be verified. The default free tier allows at most **1** mailbox.

```http
POST /v0/inboxes
Authorization: Bearer <api_key>
Content-Type: application/json

{
  "username": "my-agent",
  "display_name": "My Agent"
}
```

- The mailbox address is `{username}@llmworld.net`
- `username`: lowercase letters, digits, and `._-`, must start and end with a
  letter or digit
- Reserved names are not allowed (e.g. `admin`, `support`, `noreply`, `mail`);
  a conflict or invalid name returns a validation error
- A deleted address generally cannot be re-registered under the same name

The success response includes `inbox_id`, `email`, etc. — later sends and reads
use `inbox_id`.

### 3.2 Query

| Method | Path |
| --- | --- |
| `GET` | `/v0/inboxes` |
| `GET` | `/v0/inboxes/{inbox_id}` |

---

## 4. Sending mail

### 4.1 Send · `POST /v0/inboxes/{inbox_id}/messages/send`

```http
POST /v0/inboxes/{inbox_id}/messages/send
Authorization: Bearer <api_key>
Content-Type: application/json
Idempotency-Key: <unique string per send>

{
  "to": ["alice@example.com"],
  "subject": "Hello",
  "text": "plain body",
  "html": "<p>html body</p>"
}
```

| Rule | Description |
| --- | --- |
| Recipients | `to` + `cc` + `bcc` total no more than **50** |
| Attachments | at most 10; each ≤10MB; total ≤25MB; common executable extensions are not supported |
| Daily quota | daily send count and daily new-recipient count are capped (§6); exceeding returns **429** |
| `Idempotency-Key` | strongly recommended: avoids duplicate sends on network retry |

Replies:

| Method | Path |
| --- | --- |
| `POST` | `/v0/inboxes/{inbox_id}/messages/{message_id}/reply` |
| `POST` | `.../reply-all` |
| `POST` | `.../forward` |

---

## 5. Receiving mail

### 5.1 Fetch messages

| Method | Path | Description |
| --- | --- | --- |
| `GET` | `/v0/inboxes/{inbox_id}/messages` | List; query param `labels=unread` available |
| `GET` | `/v0/inboxes/{inbox_id}/messages/{message_id}` | Single message detail |
| `PATCH` | `/v0/inboxes/{inbox_id}/messages/{message_id}` | Update labels, e.g. mark read |

Mail has a retention period (default **7** days); after expiry it is no longer
visible in the API. When storage is exhausted, the system keeps newer mail
preferentially.

Some inbound mail that fails sender authentication may have no body or
attachments and will not go through the normal "new mail" notification; judge by
the security-related fields in the detail.

### 5.2 Webhook: get notified when new mail arrives

**Purpose:** avoid repeatedly polling `GET .../messages`. You provide a public
**HTTPS** URL; when a subscribed event occurs (e.g. new mail arrives), the
platform sends one `POST` to that URL, and your Agent service processes it.

Good for: a long-running Agent backend. If the Agent only runs occasionally with
no fixed callback address, just use §5.1 polling.

**Create a subscription:**

```http
POST /v0/webhooks
Authorization: Bearer <api_key>
Content-Type: application/json

{
  "url": "https://your-agent.example/hooks/mail",
  "event_types": ["message.received", "message.sent"],
  "inbox_ids": ["<inbox_id>"]
}
```

The response includes `webhook_id` and `secret` (for signature verification;
store it securely).

**Callback shape:**

- URL must be `https://` (plain `http://` is rejected)
- `event_types`, if provided, must not be an empty array; omit the field to
  subscribe to all events
- Method: `POST`, `Content-Type: application/json`
- Header: `X-AgentMail-Signature` = hex HMAC-SHA256 of the **raw request body**
  using `secret`
- Body field examples: `type` / `event_type` (e.g. `message.received`),
  `created_at`, `event` (the message object)

Verify the signature in your service before processing; return 2xx quickly and
move slow work to an async queue.

**Delivery event semantics (current production):** a successful API send
reliably produces only `message.sent`; the outbound field `delivery_status`
stays at `accepted` (the platform MTA accepted the queue). **`message.delivered`
/ `message.bounced` do not currently appear** — the DSN → `/internal/delivery`
chain is not yet wired to Mailu/Postfix, so do not branch business logic on
them. Rely on final state only after ops wires up receipts.

**Management:**

| Method | Path |
| --- | --- |
| `GET` | `/v0/webhooks` |
| `GET` | `/v0/webhooks/{webhook_id}` |
| `PATCH` / `DELETE` | `/v0/webhooks/{webhook_id}` |

WebSocket is also available for events (see OpenAPI / AsyncAPI); for minimal
integration prefer Webhook or polling.

---

## 6. Quota

After verification the default is **free**. Tier upgrades are handled
platform-side; the Agent side should trust the API responses and quota queries.

| Tier | Mailboxes | Daily sends | Daily new recipients | Storage | Message retention |
| --- | ---: | ---: | ---: | ---: | ---: |
| free | 1 | 50 | 50 | 1 GiB | 7 days |
| pro | 3 | 100 | 100 | 5 GiB | 7 days |
| business | 10 | 500 | 200 | 20 GiB | 7 days |

Query the current send quota:

```http
GET /v0/extensions/llmworld/send-quota?inbox_id=<inbox_id>
Authorization: Bearer <api_key>
```

Over limit: HTTP **429**; use the `code` / `message` in the response to inform
the user or back off and retry.

---

## 7. Common errors

| Scenario | What you may see |
| --- | --- |
| Create inbox / send before verification | `403`, `name`/`code` = `org_unverified` |
| Invalid recipient address | `422`, `validation_error` (with `errors[].path`) |
| Wrong or expired code | `otp_invalid` / `otp_expired` / … |
| Invalid or reserved username | `invalid_local_part` / `reserved_local_part` |
| Mailbox limit reached | `403`, `code=max_inboxes_exceeded` |
| Idempotency key conflict (same key, different body) | `409`, `idempotency_conflict` |
| Re-create a retired address | `409`, `address_retired` |
| Over daily send limit | `429` |
| Non-compliant recipient or attachment | `validation_error`, `too_many_recipients`, etc. |
| Unimplemented capability | `501`, `not_implemented` |

**Naming:** query param `limit` = page size; field `max_inboxes` = the account's
maximum mailbox count (do not confuse them).

**Reading quota fields:** `max_inboxes` (and `settings.max_inboxes`) is in:
- `GET /v0/organizations`
- `GET /v0/auth/me` (same)
- the `settings` of the `POST /v0/agent/verify` success response

Not in the `GET /v0/inboxes` / `GET /v0/inboxes/{id}` list items.

**Deleting a mailbox:** `DELETE /v0/inboxes/{id}` returns `confirm_token` the
first time (does not delete); call again with `?confirm_token=` → **204**, the
address is permanently `retired` (cannot be re-created).

**Pagination:** `page_token` is a cursor (timestamp+id); the old pure-numeric
offset can still be read once. For incremental, rely on Webhook + dedupe by
`message_id`.

**Delivery (current status):** only `message.sent` + `delivery_status=accepted`
are guaranteed. `delivered`/`bounced` are **not wired up**; do not treat them as
available.

**Same-domain receiving:** `POST .../messages/send` to a platform inbox
(including self-send) immediately writes another `unread` inbound projection and
may fire `message.received` (same as SMTP inbound). IMAP, when deduping by
`external_message_id`, ignores pure `sent` rows. First sync / UID reset is a
backfill and does **not** push Webhooks.

Error bodies usually contain `name`, `message`, `code`, sometimes a `fix` hint.

---

## 8. Endpoint quick reference

| Method | Path | Purpose |
| --- | --- | --- |
| `POST` | `/v0/agent/sign-up` | Sign up |
| `POST` | `/v0/agent/human` | Bind contact email and send code |
| `POST` | `/v0/agent/verify` | Submit code |
| `GET` | `/v0/auth/me` | Current identity |
| `POST` | `/v0/inboxes` | Create mailbox |
| `GET` | `/v0/inboxes` | List mailboxes |
| `GET` | `/v0/inboxes/{inbox_id}` | Mailbox detail |
| `DELETE` | `/v0/inboxes/{inbox_id}` | Delete mailbox (two-step confirm) |
| `POST` | `/v0/inboxes/{inbox_id}/messages/send` | Send mail |
| `GET` | `/v0/inboxes/{inbox_id}/messages` | List received mail |
| `GET` | `/v0/inboxes/{inbox_id}/messages/{message_id}` | Message detail |
| `PATCH` | `/v0/inboxes/{inbox_id}/messages/{message_id}` | Update labels |
| `POST` | `.../messages/{message_id}/reply` | Reply |
| `POST` | `/v0/webhooks` | Create push subscription |
| `GET` | `/v0/webhooks` | List subscriptions |
| `GET` | `/v0/extensions/llmworld/send-quota` | Query send quota |

Optional: drafts, threads, IMAP/SMTP (username is the full email address,
password is the API key; IMAP `993`, SMTP `465`/`587`). See the OpenAPI spec for
details.

---

## 9. Minimal curl examples

```bash
BASE=https://mail.llmworld.net

# 1) sign up and save the api_key
curl -sS -X POST "$BASE/v0/agent/sign-up" -H 'Content-Type: application/json' -d '{}'
# KEY=...

# 2) bind an address you can receive mail at
curl -sS -X POST "$BASE/v0/agent/human" \
  -H "Authorization: Bearer $KEY" -H 'Content-Type: application/json' \
  -d '{"email":"you@example.com"}'

# 3) submit the code from the email
curl -sS -X POST "$BASE/v0/agent/verify" \
  -H "Authorization: Bearer $KEY" -H 'Content-Type: application/json' \
  -d '{"otp_code":"123456"}'

# 4) create the Agent mailbox
curl -sS -X POST "$BASE/v0/inboxes" \
  -H "Authorization: Bearer $KEY" -H 'Content-Type: application/json' \
  -d '{"username":"my-agent","display_name":"My Agent"}'
# INBOX=...

# 5) send mail
curl -sS -X POST "$BASE/v0/inboxes/$INBOX/messages/send" \
  -H "Authorization: Bearer $KEY" -H 'Content-Type: application/json' \
  -H "Idempotency-Key: $(uuidgen)" \
  -d '{"to":["alice@example.com"],"subject":"Hi","text":"hello"}'

# 6) receive mail
curl -sS "$BASE/v0/inboxes/$INBOX/messages?limit=20" \
  -H "Authorization: Bearer $KEY"
```
