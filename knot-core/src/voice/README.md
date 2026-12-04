---
title: Voice: the answer's policy
date: 2026-11-13
status: active
---

# Voice: the answer's policy

A turn leaves as `say` frames (the text). Whether that text is also spoken is
this module's decision. The request, the decode and the playback live in
[`tts`](../tts/README.md), which will speak for any caller, including one that
arrives while the mouth is closed.

The model composes the verbs. Two of them hold past the turn, because the room
will not wait for the next one: `hear` chooses where the next sentence goes
(`turn`, `keep`, or a path), and `speak` chooses whether later answers are
said. Both are one slot. The cable's `asr.on` and `voice.speak` write that
slot when it is loaded and when they change, and the chat key writes it while
the key is down. A call overwrites it until power-off, or until the call asks
for the cable back. A meeting is the same speech path with the minutes as the
place the words go.

## The answer

```
commit ──say text──▶ link [say]
   │
   └─ knot_voice_say     only when the mouth is open
                         replaces whatever a document left waiting
                                  │
loop idle ── knot_voice_poll ──▶ tts
```

While a turn is still writing, `knot_voice_feed` offers each new piece of
prose to a streaming session. `commit` finishes that session when the prose
is unchanged. A tool round, a dropped receipt or a cut envelope cancels it,
and the words that remain are spoken as one block. No speaker, a closed
mouth, a socket already in use, or words the turn already chose all leave
the stream unopened; `commit` then speaks the whole answer, or nothing.

- `voice.speak` off returns false and does not cancel a request someone else
  already queued. Turning it off while the automatic answer is still being
  said stops that answer.
- The loop asks `knot_voice_chosen` at commit and skips the answer when a call
  already chose the words. The assemble that carries a tool result back is the
  same turn, so it leaves those words queued. `knot_voice_unchoose` at commit
  forgets the flag; the next question may then interrupt them.

## Words a call chose

`voice say text=...` hands over one block and sets the chosen flag. The next
block is submitted after that conversion finishes. The answer is the
exception. It replaces the block in flight, because it is the whole of what
the speaker should say next.

`voice.speak` does not apply to words a call chose. A refused call, including
one that arrives while a block is already in flight, decides nothing.

## Settings this module reads

| Key | Default | Meaning |
| --- | --- | --- |
| `tts.enable` | `on` | whether this board speaks at all. Off folds `voice.speak`, refuses a call's chosen words and a stream, and takes back a block already queued. Independent of `asr.enable` |
| `asr.enable` | `on` | whether this board hears at all. Off closes `knot_voice_listen`, so no chat, translate, meeting or `hear` press opens the microphone for speech, and folds `asr.on`. Independent of `tts.enable` |
| `voice.speak` | `on` | whether a committed answer is read aloud; `off` is text alone, and turning it off mid-answer stops that answer. Reads off while `tts.enable` is off |
| `asr.on` | `off` | the always-listening policy: a finished recording becomes the next question. Reads off while `asr.enable` is off |

The two capability switches are what a deployment sets when its provider offers
one direction and not the other: `asr.enable` off is a board that answers in
text and still speaks, `tts.enable` off is a board that hears and answers on the
glass. Both are on in the factory.

`voice stop` ends the speech queue and whatever the speaker is playing. The
`speak:` line in `voice status` reports the switch and the speech module's
own line.

## Half duplex

The two voice directions never run together: a person speaking stops the answer
that is sounding, and while an answer is sounding the microphone's takes are
held back rather than transcribed. That rule is the one invariant the app layer
does not assemble for itself. Three reads in `knot/audio.h` state the direction
as one fact:

- `knot_speaking()` — true while a file or a stream is sounding, the mirror of
  `knot_listening()`. It is the user-visible "speaking", distinct from
  `knot_voice_busy` (the transport is still fetching, true before the first
  sample) and `knot_play_answering` (the answer specifically, for echo
  suppression).
- `knot_voice_dir()` — `KNOT_VOICE_IDLE`, `KNOT_VOICE_LISTENING` or
  `KNOT_VOICE_SPEAKING`. Speaking is checked first, so a board still sounding
  its answer is not "listening" even though the microphone stays warm.
- `knot_voice_quiet()` — the one "nothing is on the wire" predicate a seal or a
  probe waits on.

The write side is one entry, `knot_voice_listen(on)`: opening the microphone
stops the answer that is sounding (`knot_voice_barge_in` is inside it, so the
rule cannot be missed), and then asks the recorder to open. The chat key, the
translate page and a meeting all open the ear through it, and close it with
`knot_voice_listen(false)`. Each app's own extras - where the ear goes, the
resource claim, the meeting's continuous mode - stay with the app, around that
one call.

## The chat key

The same directory holds the one piece of voice state a key owns: `chat.h` and
`chat.c`. A press starts listening: the microphone opens and the ear is written
to a turn. The next press stops new capture and explicitly confirms the whole
input; settled sentences and the last draft are joined in arrival order, the
ASR session drains, and only then is the question submitted. VAD silence does
not confirm or close this key-owned session. Leaving or cancelling the chat
uses the separate cancel path and drops the unconfirmed words. The ear the key
interrupted is restored in either case.

The panel's A key is wired to this state: a short press calls
`knot_chat_toggle`, and the interrupt that used to sit on A is now the short
press of B (routed through `knot_app_key_b`: the agent cancels the turn, and
translate's own B key arms the spoken translation). The meeting page keeps the
same A semantic over its own sink: an open take pauses, a closed one starts or
resumes, and only B long ends the meeting. B short there is the page's pause and
resume. The ear is also armed by `voice hear` and by `asr.on`; `knot_chat_set`
remains the callable form of the same slot, and the tests drive it directly as
well as through a key.

It is not a setting: the state dies with the power, because a board that starts
talking to a room nobody is in after a reboot is the wrong kind of helpful. It
refuses while no volume can take a take, while the build has no microphone, and
while a meeting owns the same microphone - a key that did nothing silently
would be the one fault a person cannot read off the glass, so each refusal is a
log line naming which of the three it was. Opening the microphone barges in on
the answer that is sounding: half duplex means the two directions never run
together, so a person who presses to talk stops the answer and is heard at once.
A refused press stops nothing.

The status line says where the arming came from: `asr: on, agent` is a call,
`asr: on, chat key` is the key, `asr: on` is `asr.on` in the table, and
`asr: keep, agent` is a call that left the takes as files.

## Files

| File | What it is |
| --- | --- |
| `voice.h` | the loop's verbs (`say`, `poll`), the chosen flag, interruption and status |
| `voice.c` | the answer's policy over `tts` |
| `ear.h`, `ear.c` | where the next sentence goes, and whether later answers are spoken |
| `chat.h`, `chat.c` | the chat key's state: one flag, the listening switch, the refusals |
| `../../src/loop/loop.c` | `knot_voice_say` at commit, `knot_voice_poll` in idle, interruption at assemble |
| `../../src/tools/voicetool.c` | the `speak:` line in `voice status`, `voice stop` |
