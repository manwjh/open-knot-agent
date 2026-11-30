---
title: vision
date: 2026-11-08
status: active
---

# vision: photograph, keep, read and remember

> **TL;DR** — `look` is one tool call that does the whole job in one pass: it
> wakes the camera, writes the JPEG to the card's `photos/`, inserts the frame
> into the conversation, and has a vision model classify it — the classified words are the
> tool's answer, so the main model reads a description and never carries a
> picture into a prompt. The same words are filed in the journal as a visual
> memory of their own, so a later `recall` finds "what the board saw" apart from
> what the conversation said. The double-press photo key only takes the picture:
> it shows the frame, waits for the person's next question, and files the
> photograph in the index and the journal once that question's turn answers. A
> board without a camera compiles the port's absent backend and does not offer
> the row.

## The two faces: the tool and the key

`look` and the photo key share one shutter but not one shape:

- **`look`** is the model's tool: capture, classify and remember in one call, the
  classified words as the tool's answer.
- **the photo key** is the board's own: a double press takes one picture and
  shows it, with a quick-action menu (`1) What is this` / `2) Extract card` /
  `3) Read text`), and that is all. No turn opens and nothing is classified. The
  photograph is temporary until the person picks an option or says their own
  words, whose turn carries the picture; when that turn answers, the picture is
  filed in `photos/index.jsonl` and in the journal. A picture taken and never
  asked about is never a fact.

## The loop: record, process, remember, recall

A look is not a one-off. Four steps close it into a loop a later turn can walk:

1. **record** — the shutter writes one JPEG to the card's `photos/`;
2. **process** — the vision model classifies the frame (a card's fields, a
   scene's sentence, or "invalid");
3. **remember** — the classified words are filed in the journal
   (`knot_vision_photo_remember`) as a turn of their own, `q` the photograph's
   path and `a` the words tagged with the kind, so `recall` finds "what the
   board saw";
4. **recall / re-read** — a later `recall` returns that turn's path, and
   `look photo=...` reads the original again without a shutter.

The journal turn and the card's `photos/index.jsonl` are two media for the same
fact: the card's index is what `board op=photos` searches, the journal turn is
what the conversation's memory `recall` searches. Both name the path, so either
leads back to the file.

## Looking at a photograph the card already holds

`look` takes one optional `photo` argument, a name on the card
(`photos/....jpg`). With it the tool does not wake the sensor: it sends the file
the photo key wrote, so a later turn can ask a second question about the same
picture - read the label, look again at the corner - and the index's promise
that a description leads back to the original has an action behind it. The
request, the answer and the file checks are the ones below; only the shutter is
skipped.

## Why a tool, and not an image in the prompt

The board's prompt is a byte budget assembled from text segments; a JPEG does not
fit that shape, and the model that carries the conversation may be text-only. The
tool is the seam that keeps both true:

- the picture is captured, encoded and sent **inside one tool call**, on the
  request the tool owns;
- the main model receives one page of text as the tool's answer, so the turn's
  prompt budget is untouched;
- a look asks the same account a turn asks — one base, model and key — so the
  eye and the conversation never disagree about who answers.

The request buffers are about 7 KiB and idle between looks. A board may place
them in an external segment by defining `KNOT_EXT_RAM_BSS` in its
`knot_board_config.h` (the K10 defines `.ext_ram.bss`, which its
`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` puts in PSRAM); without it they are
ordinary `.bss`. The buffers are only touched with the cache on, so the external
placement is safe even on a board whose loop stack must stay internal.

The cost is one extra request per look. That is the price of not making every
prompt multimodal, and it is paid only when the model decides the answer depends
on something visible.

## The model this ships against

The default model is `deepseek-flash`. DeepSeek's API documentation states that
`deepseek-flash` accepts images alongside text in the OpenAI-compatible Chat
Completions shape: `content` becomes an array, and the image is an `image_url`
block whose URL is either a public `https` link or a `data:image/jpeg;base64,...`
URL. The request body may be up to 48 MiB, an inline image up to 32 MiB, and an
image is resized to roughly a 1300×1300 pixel budget before inference (at most
1024 tokens). Images are accepted in `user` messages only.

Sources:

- [DeepSeek API — Vision](https://api-docs.deepseek.com/guides/vision/)
- [DeepSeek API — Chat Completions](https://api-docs.deepseek.com/api/create-chat-completion)

The board sends a QVGA (320×240) JPEG, well inside every limit. The encoded body
is streamed, not held, so the 48 MiB ceiling is not the board's constraint; the
tool's own `KNOT_VISION_FRAME_MAX` is.

## The request

```json
{
  "model": "<llm.model>",
  "stream": true,
  "thinking": {"type": "disabled"},
  "max_tokens": 512,
  "messages": [
    {"role": "system", "content": "You are the camera of a small embedded device. ..."},
    {"role": "user", "content": [
      {"type": "text", "text": "<the question>"},
      {"type": "image_url", "image_url": {
        "url": "data:image/jpeg;base64,<the frame>",
        "detail": "low"
      }}
    ]}
  ]
}
```

`thinking` is off for the same reason the main turn turns it off: the board wants
the answer, not a chain of thought it cannot keep. `stream` is true because the
transport already negotiates SSE for the main model, and the endpoint used on
the bench closed a non-streaming request without a response. Each `data:` line
carries a `choices[].delta.content` piece; the pieces are appended, and the
joined text is the tool's answer. Only the line in flight and the page being
built are kept, so a long answer costs the result buffer rather than the stream.

`detail` is `low`, `high` or `auto`. The K10's frame is below the model's
downscale threshold, so `low` is not a fidelity loss there; it is what tells the
service not to spend tokens on a larger copy.

## The frame

The camera port (`port/include/knot/camera.h`) gives the core four answers:
`present`, `open`, `capture` and `name`. `capture` writes one JPEG to a VFS path;
the core never sees a sensor, a pin or a driver. The board's implementation is
what turns a sensor's native format into JPEG - the K10's GC2145 has no hardware
JPEG, so its driver takes RGB565 and encodes with `frame2jpg`.

The file is `photos/<timestamp>.jpg` on the TF card, written by the shutter. It
is **not** indexed the moment it lands: the shutter only writes the JPEG. The
photo key's photograph stays a temporary file until a turn the agent answers
carries it, which is when `photos/index.jsonl` and the journal gain the line.
The card must answer before the shutter fires; there is no copy on internal
flash, so a capture without a card is refused in one sentence.

It is deliberately a file rather than a RAM buffer:

- the request reads it back a slice at a time and base64-encodes on the way out,
  so a frame larger than the free heap is still sendable;
- the JPEG is kept under a timestamped name a person can read from the cable, and
  `photos/index.jsonl` holds that path with the board's description beside it;
- the JPEG encoder's temporary buffer is freed before TLS starts, when the heap
  is about to need it.

The frame's size is checked before the request is built: at least 512 bytes (a
JPEG header alone is not a picture), at most `KNOT_VISION_FRAME_MAX` (128 KiB).
The lower bound catches a sensor that returned a truncated buffer; the upper
bound keeps one look from becoming a minute of upload.

## The switch

`vision.on` is a setting, read at the start of every look, not at boot. It ships
`on` for a board built with `CONFIG_KNOT_CAMERA`: the compile-time choice is
where a product decides whether it has an eye, and the runtime switch is where a
person turns that eye off without a reflash. Off, the row is still offered - a
model that asks gets the reason in one sentence, and a person at the cable can
see why - and no frame is taken.

A look reads the `llm` account: `llm.base`, `llm.model` and `llm.key`. There is
no separate `vision.base`, `vision.model` or `vision.key` — the account that
describes the conversation describes the photo, so provisioning the account
provisions the eye, and changing the conversation model changes the model a look
asks. The key is a secret like any other: `get llm.key` reads `***` when set,
and `vision off` does not erase it.

## Build shape

| Build | What is linked | What is offered |
| --- | --- | --- |
| `CONFIG_KNOT_CAMERA=y` + a board port | `src/vision/vision.c` and `src/vision/photo.c`, the request buffers (~7 KiB `.bss`) | `look`, gated on `KNOT_CAP_CAMERA`; the photo key and the card's photograph index |
| `CONFIG_KNOT_CAMERA=n` | `src/vision/none.c`, no buffers | nothing; the row is filtered by the capability, and no photograph is taken |
| host (`make check`) | `src/vision/vision.c`, `src/vision/photo.c` and `platform/host/camera_fake.c` | the row is offered only after `knot_host_camera_attach(true)` |

The core notes `KNOT_CAP_CAMERA` once in `knot_init`, from the port's `present`.
That is why a board with the option off never pays for the request buffers and
never advertises a row it cannot serve.

## Tests

`tests/vision_test.c` attaches the fake camera and answers the request from an
SSE fixture. It checks the row's gate, the switch, the account, the `data:` URL
and its base64 padding, the classification question, the classified words coming
back as the tool's answer, and the refusals (off, a text-only model, no card, a
name too long for its buffer). The fake frame is 601 bytes on purpose: the final
base64 group is one byte, so the padding path is exercised.

A board test is what proves the sensor, the pins and the panel's shared I2C bus.
That is `boards/k10`: see its README for the camera facts and the sources
they came from. On the K10 the first board run captured a QVGA GC2145 frame,
streamed it to `deepseek-flash` through the configured endpoint, and the model's
description came back as the tool's answer in a full turn. The frame is a
fixed-focus, low-light sensor's; a dim room reads as noise, which is a scene
fact rather than a request one.
