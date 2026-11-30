---
title: ASR: speech in, words out
date: 2026-11-15
status: active
---

# ASR: speech in, words out

> **TL;DR** — Every session uses XKnot `WS /v1/tools/asr`. The board sends
> header-free 16 kHz mono PCM as binary WebSocket messages and reads
> `session.created`, `text`, `finish_text` and `finish` JSON events. The key
> that opens a session starts the upload at the current sample; the server's
> `finish_text` settles each sentence, and the turn or meeting decides when the
> session ends.

The audio path has two halves. `knot_asr_write` is the microphone's side: the
capture task calls it with every frame and the VAD's judgement, and it writes an
always-on pool. `knot_asr_begin`/`knot_asr_end` are the socket's side: a session
is a read window on that pool, and `knot_asr_poll` sends the window to the
service. Nothing is copied between sessions, and the card is never in the
uplink: the capture task calls the pool writer on the fast side of the
recorder, so a FAT write or a panel band can only delay the WAV, never the
microphone or the socket feed.

```
capture task ──write──▶ pool (10 s PCM + VAD flags) ──read──▶ loop ──▶ WS
open ──▶ connect ──▶ session.created
begin ──▶ the read window starts at the current sample
          text ──▶ on_text(false), the current sentence, replaced by the next
          finish_text ──▶ on_text(true), one settled sentence
read ──▶ binary PCM, two 30 ms capture frames per send
end ────▶ drain to the end marker, then {"event":"finish_audio"}
finish ─▶ on_end
```

## Wire contract

The default URL is:

```
wss://llmworld.net/v1/tools/asr?format=pcm&rate=16000
```

`https` deployments use `wss`. When `tools.key` is provisioned, the upgrade sends
`Authorization: Bearer <tools.key>`. The K10 provisioning script writes the same
XKnot key to `tools.key`; no key is compiled into the firmware.

With `asr.enable` off, `knot_asr_open`, `knot_asr_open_file` and the begin of a
live window all answer false with `the ASR service is not configured or
unavailable` in `knot_asr_note()`, before a socket or a read window exists.
That is the deployment whose provider has no recogniser: the board still
records, answers and serves its other pages.

Audio is 16-bit, little-endian, mono PCM at 16 kHz. Two 30 ms capture frames are
sent as one 60 ms binary message. There is no session update, base64 envelope,
client-side periodic commit, codec header, or model field. Unknown JSON events
are ignored so the service can grow additively.

The service sends the current sentence as a `text` snapshot while audio
continues: a later `text` replaces it, it is not another piece. `finish_text`
settles a sentence and goes to `on_text(final=true)`; one take may settle
several. The board does not rewrite either string. A successful `finish` closes
the session.
`finish.code` other than `success`, a cut event, a socket failure, or a deadline
ends with `on_end(-1, ...)` and a useful note.

## Live takes and meetings

The pool is the microphone's timeline, not a session's. The capture task writes
every frame into it with the VAD's boolean beside the samples, whether a
session is open or not, so the audio before `begin` and a take that starts while
the previous one drains are both already there. The writer and the reader meet
at the **audio lock**, never at the core lock the card and the panel hold.

A session begins where the caller says. The key that opens a chat, translate
or ear session calls `knot_asr_begin`, which starts the read at the current
sample and uploads from there; a meeting begins at its open; a file begins at
its first PCM byte. There is no VAD gate and no pre-roll in the uplink.

`finish_text` is the server's sentence; only `knot_asr_end` drains to the
pool's write at that moment and sends the one `finish_audio`.

A take that reads past the writer - the loop or the socket is more than ten
seconds behind - skips to the oldest safe sample, counts the lost frames, and
fails the live session. The WAV on the card is the durable copy of the same
take, so intake transcribes that file instead of asking a question with a hole
in it. The tail of the timeline is the next session's beginning.

`interrupt` and `end` also have async forms (`knot_asr_interrupt_async`,
`knot_asr_end_async`) for a caller on another task, such as the panel's key.
They set one flag; `knot_asr_poll` applies it on the loop that owns the socket
and the sink, so the WebSocket is never closed from under a send and `on_end`
is never called twice.

A meeting opens `KNOT_ASR_PCM_STREAM` and begins immediately. Quiet gaps stay in
the same take; only pause, stop, a service failure, or an interrupt closes it.
Each `text` snapshot replaces the current sentence on the meeting line; each
`finish_text` is written as its own line of minutes. The next take opens a new
session.

The pool is ten seconds (334 frames). `knot_asr_status` names the frames lost
by a reader that fell behind.

## WAV files

`knot_asr_open_file` uses the same WebSocket and binary PCM contract. It reads
only the WAV `data` chunk, accepts 16-bit mono PCM at 16 or 24 kHz, and decimates
24 kHz three samples to two. A file is one utterance: it begins at open and
finishes after its last PCM bytes. The file is never copied whole into memory.
There is no multipart upload in this module. A trailing group shorter than three
24 kHz samples (under a tenth of a millisecond) is dropped with a debug line. A
`data` chunk that promises more bytes than the file holds ends the session with
the bytes that are there and a warning, rather than waiting for the deadline.

## Settings

| Key | Default | Meaning |
| --- | --- | --- |
| `tools.base` | `https://llmworld.net` | the XKnot `/v1/tools` facade; the ASR socket is its host plus `/v1/tools/asr?format=pcm&rate=16000`, `ws://` for `http://` and `wss://` for `https://` |
| `tools.key` | empty | Bearer key provisioned locally; carried by both speech directions |
| `asr.enable` | `on` | whether this board hears at all. Off refuses every session — live, file, meeting, translate, `voice asr` — with `the ASR service is not configured or unavailable`, and the microphone does not open for speech. Independent of `tts.enable`: a board may hear without speaking |
| `asr.format` | `pcm` | the only uplink encoding |
| `asr.on` | `off` | the always-listening policy: whether a finished recording becomes a question by itself. Reads off while `asr.enable` is off |

The public default uses plain `ws://`; room audio is not confidential on that
wire. A deployment that requires transport confidentiality should provision a
`wss://` endpoint.

## Files

| File | What it is |
| --- | --- |
| `asr.h` | session open, begin, the pool feed, end, poll and interrupt |
| `asr.c` | the uplink pool, the session reader, binary PCM socket, WAV reader and event parsing |
| `none.c` | the build with `KNOT_SPEECH` off |
| `../voice/intake.c` | feeds the pool from the microphone and turns a take into a question |
| `../meeting/meeting.c` | the meeting's ASR take and its minute lines |
| `../../port/include/knot/ws.h` | text and binary WebSocket contract |
| `../../tests/asr_test.c` | WAV intake, 24→16 kHz conversion and question creation |
| `../../tests/asr_live_test.c` | pool anchoring, overrun, live PCM and service events |
| `../../tests/meeting_voice_test.c` | continuous meeting capture and close |
