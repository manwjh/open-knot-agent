---
title: TTS: speech, on its own
date: 2026-11-15
status: active
---

# TTS: speech, on its own

> **TL;DR** — Two modes, one player. A whole block is posted once to
> `POST /v1/tools/tts`. A stream feeds text as it arrives on a WebSocket of
> the same path (`text`, then `finish_text`) and plays binary PCM frames.
> Full queues apply backpressure; they do not drop the tail. `voice.save`
> can keep the same samples as a WAV.

The caller may hand over at most `KNOT_TTS_QUEUE_MAX` bytes. The text is copied,
so its buffer is free when `knot_tts_say` returns. Another block is accepted
only after this one is released. Cancel stops the request and playback at once.

A stream is the same cap, filled by `knot_tts_feed` and closed by
`knot_tts_finish`. The socket URL is the TTS URL (`tools.base` plus
`/v1/tools/tts`) with `http` rewritten to
`ws` (and `https` to `wss`), plus `voice_id`, `format=pcm`,
`filter_markdown=true` and `language`. A complete sentence starts audio
before `finish_text`; an unfinished clause stays with the service until the
next boundary or `finish_text`. PCM is sent at 24 kHz, and the board reads
the next frame only while the samples not yet played fit the speaker's
cushion plus one 60 ms slice. The session is refused when the socket is
already open. `knot_tts_finish` cancels the session when the final prose is
not the bytes that were fed, so the caller can speak that prose as one
whole block instead.

`voice.speak` is answer policy and lives in [`voice`](../voice/README.md). A
direct `knot_tts_say` speaks either way. `tts.enable` is the capability beneath
both: off, `knot_tts_say`, `knot_tts_feed` and the poll refuse before a request
is built, so a deployment whose provider has no synthesis answers in text and
never spends the wire. A block queued before the switch moved is taken back by
the next poll.

## Request and response

The default TTS URL is:

```
https://llmworld.net/v1/tools/tts
```

The JSON body uses the `/v1/tools` field names:

```json
{
  "text": "Hello, I am XKnot.",
  "voice_id": "vivian",
  "format": "pcm",
  "filter_markdown": true,
  "language": "Chinese"
}
```

`tools.key` supplies `Authorization: Bearer <tools.key>`. The public service
requires it; provisioning writes it to NVS rather than compiling it into the
image.

A 200 response must be `audio/pcm`: header-free, little-endian, 16-bit mono PCM
at 24 kHz. Other media types and empty audio are errors. Samples are consumed as
the body arrives. The speaker opens after the player's 400 ms cushion and keeps
playing while later bytes arrive; a shorter block is committed when the body
closes. A single byte left between two transport slices does not block the next
read; an incomplete trailing byte at EOF is ignored. A chunked body that ends
before its terminal chunk is a truncated transfer, not a successful utterance.
A non-200 response, a player refusal, a full input queue, or the utterance
deadline leaves a reason in `knot_tts_last` and frees the block after already
queued audio drains.

The request shares the turn's HTTP transport. If that transport is busy, the
block stays queued and the next poll tries again.

## States

| State | Meaning |
| --- | --- |
| idle | no block owned |
| queued | words accepted; no request on the wire |
| open | whole-block request in flight |
| stream | socket open; text may still arrive, or `finish_text` is in flight |
| drain | body ended; input or PCM is still held |
| closing | request failed; decoded samples are playing out |

`knot_tts_busy` is true in `open` and `stream`. `knot_tts_waiting` is 1 in `queued`,
`drain` and `closing`. Once pending input and the sample hold are empty, the
block is released; ownership of the player stream remains until its queued
samples finish so a later cancel can still stop them.

## WAV copy

With `voice.save` on, the same samples are written to `/voice/play/tts.wav` in
bounded pieces from `poll`. A full copy queue pauses consumption instead of
truncating audio. The header names 24 kHz and is patched with the exact data
length on a clean close. Cancel, failure, or an unwritable card removes the
partial copy; a card failure never stops playback.

## Settings

| Key | Default | Meaning |
| --- | --- | --- |
| `tools.base` | `https://llmworld.net` | the XKnot `/v1/tools` facade; the TTS endpoint is its host plus `/v1/tools/tts` |
| `tts.enable` | `on` | whether this board speaks at all. Off refuses every caller — the answer, a chosen `say`, a stream — with `the TTS service is not configured or unavailable` in `knot_tts_last`, and the poll takes back a block already queued. Independent of `asr.enable` |
| `voice.format` | `pcm` | the only response encoding |
| `voice.voice` | `vivian` | sent as `voice_id` |
| `owner.lang` | empty | the language an answer is spoken in; empty follows the language the last finished take named (`Chinese` when no take named one). The person's own language, set on the about-you page |
| `tools.key` | empty | Bearer key provisioned locally; required by the public service |
| `voice.save` | `off` | also write `/voice/play/tts.wav` |
| `voice.volume` | `100` | the speaker's digital gain, 0..100; 100 is unity, 0 mutes. The amplifier's gain is fixed at the schematic, so this is the one knob playback has, applied by the player to every source |

## Files

| File | What it is |
| --- | --- |
| `tts.h` | say, cancel, poll, queue state and status |
| `tts.c` | whole-block POST, streaming session, PCM backpressure, playback and optional WAV |
| `none.c` | the build with `KNOT_SPEECH` off |
| `../../tests/tts_test.c` | request fields, PCM playback, saving, backpressure and cancel |
