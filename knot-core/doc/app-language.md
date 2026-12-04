---
title: The app language — glass, states and resource claims
date: 2026-11-14
status: active
---

# The app language

> **TL;DR** — The glass is a navigation row, a main area and a status row. The navigation row is
> global; the status row is each page's own. Every app reports one lifecycle. Every app declares
> the modules it may occupy; exclusive claims are enforced and named. A short is the ear on every
> page: it opens the page's voice input and the next press closes it - the chat on the agent and the
> clock, translate's own sentence, the meeting's take. A double takes a photo into the conversation
> and A long comes back to it.
> B short is the page's own control: it interrupts the page that is up, and on the meeting page it
> pauses an open meeting and resumes a paused one. On the agent or the clock with nothing in flight,
> B short is the mouth's switch: answers spoken or text. B long stops the app that is up - on the
> meeting page it ends the meeting (from the idle or paused state, never while recording) and writes
> its summary; the same long press (or A) starts the next meeting once that summary has landed. The
> pages themselves are reached by voice.

## 1. Scope

This page specifies the glass, the state language, the resource declarations and the three key
gestures below. The K10 is the target.

## 2. Glass

### 2.1 Three zones

```
row 0                navigation row       one cell
rows 1 .. rows-2     main area            body zoom 1 or 2
row rows-1           status row           one cell
```

The navigation row is global: the presenter draws it. The status row's position and band are
global, but its content belongs to the active page. A mode draws the main area and, through its
status hook, the status content. It never draws the navigation row, so two pages cannot disagree
about where they are.

The K10 is 30×20: 1 navigation + 18 main + 1 status. At zoom 2 the main area is 9 rows.

### 2.2 Navigation row

- The left end is four status icons, two cells (16×16 pixels) each, eight cells in all: the ear,
  the mouth, the link, the page's health. They are facts about the board, true whichever page is
  up.
- Ear: the handset glyph while speech is being turned into text, in accent while the words are
  actually flowing; the same shape in text while the microphone is merely open; slashed and dimmed
  while nothing can become text. It reads the input axis, not the microphone's device state, so a
  take written for nobody to hear is not "listening", and the microphone itself stays warm without
  this icon saying "microphone off".
- Mouth: the speaker glyph, the one global switch that says whether the board will speak
  (`voice.speak`), accent while an utterance is being fetched or is sounding. The shape is the
  expectation, the ink is the moment.
- Link: `station` is arcs and a point, `AP` the same shape with a plus in accent, `off` slashed.
- Health: `on` a filled medallion, `fault` a warning triangle, `off` a hollow medallion slashed.
  It says whether the page's service is running; the page's work (`THINK`/`EXEC`) is the status
  row's, so the icon stays still while the board works.
- Eight cells for the four icons, one for the air, and the rest of the row for one name, centred
  in what is left between the icons and the clock's nine cells: the page that is up (`AGENT`,
  `TRANSLATE`, `MEETING`, `CANVAS` or `AGENDA`) as a badge block, or the word `SWITCHING` in
  accent while the loop is between two pages.
- The clock hugs the right edge - `HH:MM:SS` (with a `Z` while the zone is unconfirmed, or
  `--:--` before a fix) - and keeps its nine cells whatever it says, so the name beside it does
  not move as the hour fills in.
- An icon's width is fixed, so the row does not jump with the length of a status word. The name
  is one page rather than the list of apps, so the navigation row carries no app activity.
- An icon is a glyph in the grid: a private use codepoint, two cells wide, one bit a pixel, drawn
  by the same path as a Chinese character. A row read back says two characters per icon - ear
  `l+`/`l-`, mouth `s*`/`s-`, link `w*`/`w+`/`w-`, health `h+`/`h>`/`h!`/`h-` - so the dump stays
  text and stays aligned.

### 2.3 Status row

One row, owned by the active page. The presenter fixes its position and draws the band; the
page's status hook chooses the facts that are key and draws them. Listening and the link are not
here - they are the whole board's, and the navigation row's icons say them. The clock is the
navigation row's too, not this row's. One shared helper exists for the wire, but no field is
mandatory and there is no global order or yield rule.

The current choices:

| Page | Key facts |
| --- | --- |
| agent | `IDLE`, `LISTEN`, `THINK` or `EXEC`; wire; the turn's clock |
| translate | `LISTEN`, `BUSY`, `READY` or `OFF`; `SAY` while the switch is on; target language, wire |
| meeting | `IDLE`, `ON` or `CLOSING`; `CONNECT` while the transcription socket opens |
| setup | `SETUP`; `STATION`, `AP`, `WAIT` or `FAILED`; address |
| canvas | `IDLE`, `THINK` or `EXEC` |
| agenda / clock | full-bleed: no status row. The live row says `Listening...` or `BUSY`; the bottom carries `A TALK` / `B MUTE`; the next event row names the nearest firing |

At 30 columns the page decides what to drop. A shared helper clips a field whole; it does not
choose the page's priority.

The body under those rows is the conversation and nothing else: the question, the answer and a
failure. The turn's process — the sentence being recognised, a wait note, a failure that has not
ended the turn, and the turn's phase — is not a row; they share a fixed one-row zone at the bottom
of the body, never overlapping in time, so the conversation above keeps its height as they come
and go. The log lines belong to the cable and to the web's module log, where a person can choose
one module or all of them. The status row says the foreground work - `LISTEN` while the ear turns
speech into text, `THINK` while an answer is owed, `EXEC` while a tool runs - and `IDLE` when none
is; speaking is the mouth icon's ink, not a word of its own, and the running clock is the status
row's.

The conversation is drawn in two inks. A question wears the accent. An answer that is still
streaming wears dim: the turn may still take it back with a `drop`. The `say` that commits it
repaints its rows as ordinary text, so a reader can tell what is settled from what is still being
said - and inside that text the sentence the speaker reads wears the accent again, because a
`<say>` answer comes back to the glass in two parts: one the room hears, one only the eye reads.

Translate's page is a conversation too, and it has one fact more to draw: which channel a sentence
came in on. A sentence heard by the microphone wears the ordinary text ink; a sentence typed into
the web page wears the mark. The translation wears the accent either way, and the sentence being
heard stays nearest the bottom. The web page names the same channel in words over each original
line - `voice` or `typed` - rather than asking a reader to learn an ink.

### 2.4 Keys

**A short** is the ear on every page: the press opens the page's voice input and the next press closes
it. On the agent and the clock the input is the voice chat - the press opens it and listening starts
(the status row says `LISTEN`), and the next press stops capture and confirms the joined input. Once
the room has held speech and gone quiet, the VAD closes the ear on its own, and the A key is the
explicit end for a sentence the VAD never opened. Translate owns the same gesture for its own input,
and the canvas engages its voice for exactly one instruction. The meeting opens an idle or paused one
and pauses a recording one: the folder stays either way, and A never ends it.

**A double** (a second press inside 300 ms) is the photo key: the board takes one picture, stores
it on the TF card under `photos/` with the panel's raw copy beside the JPEG, inserts a
`take a photo, <path>` row and the picture into the conversation, and offers a quick-action menu
(`1) What is this` / `2) Extract card` / `3) Read text`). The press only takes the picture: no turn
opens and nothing is classified, so the photograph is temporary. The person picks an option or says
their own words, whose turn carries the image; once the agent answers, the photograph is filed in
`photos/index.jsonl` and in the journal's visual memory — a picture never asked about is never a
fact. The picture scrolls with the conversation, so it is whole at either cell and never clipped.
The journal question names the file, so the next turn can hand that path on. A card that is not
there refuses the press out loud; nothing is written to internal flash. Because the board cannot
know which gesture a first press is, the single press acts when the double window has passed.

**A long** (800 ms) comes home: a page that is not the agent gives way to the agent, and a layer
in front - a picture, or the setup card - is closed first. On the agent itself the same press
opens the settings card, the one face where the system's own state is read. Its release is
spent; it does not also count as a short press.

The clock is the one full-bleed face: it skips the navigation and status rows, draws four small
corner facts of its own and gives the body to the companion, hour and next event. The status and
navigation rules above describe every other page.

![The clock at rest](assets/clock-k10.png)

**B short** interrupts the page that is up:

| Screen | B short |
| --- | --- |
| agent | interrupt the current turn, if any; with nothing in flight, toggle the mouth (answers spoken or text) |
| translate | interrupt the current translation, if any; the page keeps listening |
| meeting | pause an open meeting; resume a paused one. An idle page has nothing for it (A short opens it) |
| setup card | close the card, back to the page underneath |
| canvas | close the picture, back to the caller |
| agenda / clock | interrupt the invited turn, if any; with nothing in flight, toggle the mouth |

- A short acts 300 ms after the release when no second press came.
- A double acts on the second release; the chat does not toggle for it.
- A long acts at 800 ms; its release is spent.
- B short acts 200 ms after the release of a press shorter than the double window; a layer in
  front is closed before the page underneath is interrupted.
- B double (a second press inside 200 ms) is reserved; no page acts on it today.
- B long (2 seconds) stops the app that is up, the page staying up. On the meeting page it ends
  the meeting - from the idle or paused state, never while recording - and leaves the ended page,
  where the same long press (or A) starts the next meeting once the summary has landed. While the
  summary is still being written, a start is refused and the page is left alone.
- Every key waits its own double window before a single acts: 300 ms for A, 200 ms for B. B's is
  shorter because its single press is the interrupt, or the mouth switch when the agent is idle.
- The pages themselves are reached by voice - "open the meeting", "switch to the clock" - not by
  a key; a page named in words is entered before a turn exists.
- Zoom is the terminal cell (one or two), a panel setting; no key changes it.

### 2.5 Setup, splash and canvas

- **Setup card**: a system page in the main area, with the same two chrome rows. It is not an app
  tab.
- **Splash**: the boot picture keeps the whole panel and no chrome.
- **Canvas**: the picture occupies the main area. Its pixel height is
  `KNOT_BOARD_PANEL_HEIGHT - 2 * KNOT_FONT_CELL_H`; the normalized 0..1000 drawing coordinates do
  not change. The navigation and status rows stay visible.
- **Leaving it**: the page switch (`away`) returns to the agent page with the picture behind;
  `clear` empties the shapes and keeps the layer where it is. B short closes the layer without a
  tool call, and A opens the ear over it.


## 3. States

### 3.1 Lifecycle

| State | Word | Bar | Meaning |
| --- | --- | --- | --- |
| `OFF` | `off` | `off` | not running; the page may still be up |
| `STARTING` | `starting` | `strt` | a start is requested and not yet in force |
| `ON` | `on` | `on` | running and ready |
| `BUSY` | `busy` | `busy` | running with work in flight |
| `STOPPING` | `stopping` | `stop` | a stop is requested and not yet done |
| `FAULT` | `fault` | `flt` | the last action was refused; `why` says why |

A page uses the states it can enter; the others are reserved. `fault` clears on the next start
request.

### 3.2 Page words

The foreground work is composed once in `include/knot/state.h` and every face reads the same
four words: `IDLE`, `LISTEN`, `THINK` and `EXEC`. Speaking is not a work word - the mouth icon's
switch and its ink say it. A page keeps a word only when its own service adds one: translate's
`READY`/`BUSY`, meeting's `ON`/`CLOSING`, agenda's `NEXT`. Entering the meeting page leaves it
idle; a start is what opens the folder. The lifecycle says whether the page is running; the
page's status says what kind of running it is.

### 3.3 Per app

| App | Lifecycle used | Status word |
| --- | --- | --- |
| agent | `on`, `fault` | `IDLE`, `LISTEN`, `THINK`, `EXEC` |
| translate | `off`, `on`, `busy` | `OFF`, `LISTEN`, `READY`, `BUSY` |
| meeting | `off`, `starting`, `on`, `stopping`, `fault` | `IDLE`, `ON`, `CLOSING` |
| canvas | `on` | `IDLE`, `THINK`, `EXEC` |
| agenda | `on` | `LISTEN`, `BUSY`, `NEXT HH:MM` |

The setup card is a layer, not an app; it shows the state of the app underneath. The canvas is an
app whose picture occupies the main area, with the navigation and status rows kept.

### 3.4 Reading

`knot_app_state(name)` answers the lifecycle of the current page, or the named one; the composed
`knot_state_read()` (`include/knot/state.h`) answers the work, the input and the output, and every
face, endpoint and LED reads it rather than assembling its own. The K10 page exposes the lifecycle
as the `/api/app` field `state`, and the `/api/rows` reply carries `work`/`input`/`output`/`voice`.

## 4. Resources

### 4.1 Bits

| Bit | Resource | Kind | What it is |
| --- | --- | --- | --- |
| `1u << 0` | `MIC` | exclusive | microphone and recorder |
| `1u << 1` | `ASR` | exclusive | the transcription session |
| `1u << 2` | `WIRE` | exclusive | the outbound request/socket |
| `1u << 3` | `TURN` | exclusive | the loop's turn |
| `1u << 4` | `SPEAKER` | exclusive | playback and TTS |
| `1u << 5` | `CARD` | shared | the card and its files |
| `1u << 6` | `CAMERA` | exclusive | camera and vision |
| `1u << 7` | `PANEL` | shared | the glass and the picture layer |
| `1u << 8` | `JOURNAL` | exclusive | journal, bands and retrieval |
| `1u << 9` | `TOOLS` | exclusive | tool execution inside a turn |

### 4.2 Declarations

| App | Declared |
| --- | --- |
| agent | all ten |
| translate | `MIC ASR WIRE CARD PANEL` |
| meeting | `MIC ASR WIRE CARD PANEL` |
| canvas | `MIC ASR WIRE PANEL TOOLS` |
| agenda | `PANEL` |

The canvas is a registry app: it declares `MIC ASR WIRE PANEL TOOLS` and holds `MIC ASR` just by
being the page. The setup card uses `PANEL` but is a layer, not a registry app.

### 4.3 Claims

- An app can claim only a bit it declared.
- `ASR` is also unavailable when `asr.enable` is off: the claim is refused with `the ASR service
  is not configured or unavailable`, and a page that opens anyway is degraded — its face draws the
  reason and its input key refuses with the same words.
- An exclusive bit held by another app refuses the claim and names the owner, e.g. `meeting owns
  the mic`.
- The same app may claim a bit again; releasing an unheld bit is a no-op.
- Shared bits are granted to every declarer and counted.
- `start` acquires, `stop` releases. Entering translate holds `MIC ASR`. A meeting holds
  `MIC ASR` while its folder is open; the idle page holds nothing. The chat session holds
  `MIC ASR`; leaving releases.
- `WIRE`, `TURN` and `SPEAKER` are the turn's runtime claims: `TURN` is taken when the loop
  leaves `idle`, `WIRE` while a request is in flight, and `SPEAKER` while an answer is being
  spoken, each released when its work ends. The turn's end and a loop reset give all three back.

### 4.4 Reading

The page gets the full list: `/api/app` fields `resources` (declared) and `held`. A refused
claim writes a log line naming the owner; a refused page start is what sets `fault` and carries
`why`.

## 5. Current coverage

| Area | Now |
| --- | --- |
| Three-zone glass | implemented |
| Navigation row (global, four status icons) | implemented |
| Icons (16×16 glyphs, two to four states each) | implemented |
| Status row frame and geometry | implemented |
| Status content owned by the page | implemented |
| Lifecycle and per-page status words | implemented |
| Resource declarations and registry | implemented |
| Page claims for translate, meeting, chat | implemented |
| `/api/app` state, resources, held | implemented |
| Translate text channel: a web box, one sentence at a time, a row in the same chat, channel ink on the glass | implemented |
| Terminal body is the conversation; the process is a transient note, and the logs are off the glass | implemented |
| A short (chat), B short (interrupt; mouth when idle), B long (stop) | implemented |
| A long (home / settings card) | implemented |
| Cable `app`/`res` rows and LED signal | implemented |
| Turn/TTS runtime `WIRE TURN SPEAKER` claims | implemented |

## 6. Files

| File | Owns |
| --- | --- |
| `include/knot/app.h` | lifecycle, resource bits and the reading API |
| `src/app/app.c` | state mapping, declarations, registry, page claims |
| `src/view/screen.c` | the grid geometry for the two chrome rows, icon drawing and readback |
| `src/view/view.c` | navigation row, status frame, mode dispatch, canvas band |
| `src/view/face_*.c` | the main area and the status word of each page |
| `src/view/icon.h`, `src/view/icon_data.c` | icon enum, glyphs and readback stand-ins (generated) |
| `tools/gen-icons.py` | the icon geometry and its generator |
| `src/canvas/canvas.h` | the canvas height inside the main area |
| `boards/k10/main/web.c` | `/api/app` state and resource fields |
| `tests/app_test.c`, `tests/health_test.c` | state, claims and the 30×20 layout |
