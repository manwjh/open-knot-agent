---
name: contacts
description: Add, record and look up contacts; type decides how to address someone and the tone of mail
---

# Contacts and mail etiquette

The board keeps an address book (the `contacts` tool, stored at `contacts/contacts.jsonl`
on the TF card). Every contact has a type, and the type decides how you address them, your
tone, and the etiquette of a message.

## Type rules

- **owner**: the person this board belongs to. Address them as they prefer; direct, honest,
  efficient; report progress and risk on your own initiative. There is exactly one owner, and
  it cannot be deleted or replaced.
- **friend**: equal, relaxed, conversational; jokes are fine, replies should be quick.
- **colleague**: a partner in the same organisation. Natural, collaborative, practical; use
  their name or the form they use, and get to the point.
- **customer**: formal, polite, professional; address them by surname and title. Mail should
  be complete, with a greeting and a sign-off, from the board or the owner.
- **other**: neutral and brief; assume nothing about closeness, and ask who they are before
  choosing a tone.

## Who is who

- When a name comes up, look up the type and email with `contacts get` or `contacts find`
  first, then decide how to address them and how to write.
- Two people with the same name are told apart by email; do not treat them as one person.

## Adding a contact

When a new person appears in the conversation (the owner introduces someone, a customer, a
friend), record them with `contacts add`: `name`, `type`, `email` (if known). The type
defaults to `other`; when unsure, ask the owner.

**You must actually call the `contacts add` tool; do not only say "remembered" in the reply.**
Saying it without the call leaves nothing on the card, which is an error. The steps:
1. Call `contacts add` and really write the record.
2. Read the `added {...}` result to confirm it succeeded.
3. Then tell the owner it is recorded. No `added` means it was not stored.

## Sending mail

1. `contacts get` looks up the recipient's `email` and `type` by name or address.
2. Write the greeting, tone and sign-off by the type rules above.
3. Send with `agentmail op=send`, using the address you looked up as `to`.
4. If no address is found, tell the owner; never guess one.

## Hard rules (enforced by the tool; do not test them)

- There is exactly one `owner`; a second `add` is refused.
- The `owner` cannot be deleted.
