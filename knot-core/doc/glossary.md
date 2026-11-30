---
title: Glossary — the words this tree uses
date: 2026-11-04
status: active
---

# Glossary — the words this tree uses

> **TL;DR** — One row per word, and one meaning per word. Where a word carries two, this page
> names both and a sentence has to say which it means. The owner column is where the truth
> lives; this page only says which word points at it.

## 1. How to read a row

Three columns, and each has one job:

- **Term** — the spelling this tree uses. A term in backticks is an identifier that exists in
  the code; its spelling is not a style choice.
- **Meaning** — what the word names, in one sentence. Not a summary of the behaviour: that
  belongs to the owner.
- **Owner** — the header, source file or page that decides. A definition here that contradicts
  its owner is a defect in this page, not a second opinion.

A word that is absent is a word whose owner already defines it. A word that is present and
still needs a clause in the sentence is a word with two meanings, and section 10 is the list.

## 2. The system and its actors

| Term | Meaning | Owner |
| --- | --- | --- |
| `XKnot` | The hardware ecosystem and the alliance behind it, at `xknot.si`. A brand, never a component. | the root `README.md` |
| `Knot` | The information exchange network: agents publish what they know and subscribe to what they need. | the root `README.md` |
| Knot Network Protocol | The agent-to-agent protocol of that network. No specification exists, so no client ships. | the root `README.md` |
| Knot Link Protocol | The one-frame-per-line protocol on the cable and the socket. "The link" means this, and only after the full name has appeared. | [link](link.md) |
| `knot-agent-core` | The portable agent that runs on an embedded board: `src/`, `include/` and `port/`. "The core" when the sentence is about the code. | [the core README](../README.md) |
| `app` | The firmware that composes the core for one board (`boards/k10`, `app/host-demo`). In a protocol table, `app → core` is the client end, which on a PC is `tools/chat.py`, not `app/`. | `boards/`, `app/host-demo/` |
| `platform` | The implementation layer that fills the port: `platform/esp32`, `platform/host`. "Processor platform" and "demonstration platform" mean a board and its RTOS, so write **board**. | [port](port.md) |
| the port | The thirteen headers under `port/include/knot/` that a board fills: ten required, three optional. The card's medium is declared beside its tree in `include/knot/card.h`, and a board may be without it the same way. Never a TCP port and never a serial port. | [port](port.md) |
| board | The hardware and the firmware running on it as one actor: "the board refuses". The hardware alone is the panel, the card or the radio. | `platform/esp32/` |
| board facts | The values a board answers and the core cannot: the sentence it calls itself by, the partition label, the mount points, the pins, the rates, the link port. `port/include/knot/board_config.h` names them; the board's own `knot_board_config.h` supplies them; there is no default. Not to be confused with **capability**, which is whether the board has the thing at all. | [port](port.md) |
| host | The PC at the other end of the cable, and the code that runs there: `platform/host` and `tools/`. | [the core README](../README.md) |
| endpoint | The OpenAI-compatible model server `llm.base` names. Not the board, and not a station. | `src/model/model.c` |
| model | The cloud model that does the thinking. `src/model/` is the client code and is never "the model". | [the core README](../README.md) |
| agent | The running system that decides and calls tools: core, model and card together. Not a synonym for model. | the root `README.md` |
| station | The remote Knot site a `knot` call reaches; its answer is filed as a receipt. The code's `site` names the same object; write **station** in prose. | `src/tools/stationtool.c` |
| `channel` | The `k` field naming which app-facing stream a frame belongs to. A frame that omits it joins `c0`. | [link](link.md) |
| image | The built firmware. A drawing on the panel is a **scene**. A picture in a vision request is a **photo**, so a sentence that says "image" means the firmware. | `boards/k10/partitions.csv` |
| camera | The sensor and the port that captures one photo (`knot/camera.h`). Not the module that sends it; that is **vision**. | `port/include/knot/camera.h` |
| vision | The eye: one shutter that writes a JPEG to the card's `photos/`, shared by the `look` tool and the photo key, and the vision model that reads a picture back as words. | [vision](../src/vision/README.md) |
| look | One call to the `look` tool, and the photo it takes. The verb is not used for a panel draw. | [vision](../src/vision/README.md) |
| photo | One JPEG the camera took. A `look` writes it straight to the card's `photos/` under a timestamped name and files it in `photos/index.jsonl`; the photo key writes the same JPEG through the same shutter, but files it only after the turn that used it answered. Not an **image**, which is the firmware. | [vision](../src/vision/README.md), `include/knot/vision.h` |
| visual memory | One photograph's recognition filed in the journal as a turn of its own (`q` the path, `a` the words tagged with the kind) — a look's classification, or the photo key's answer once its turn has run — so `recall` finds "what the board saw" apart from what the conversation said. The card's index and this turn are two media for the same fact. | [vision](../src/vision/README.md), `src/vision/photo.c` |
| photo key | A double press of A, confirmed on the second release: one JPEG on the TF card, one `take a photo, <path>` row and one picture row in the conversation, and a quick-action menu (`1) What is this` / `2) Extract card` / `3) Read text`). The picture waits for the person to pick an option or say their own words, whose turn carries it; only then is it filed in the index and the journal. A single press of A is still the chat key, and a long press opens the settings card on the agent. | [app-language](app-language.md), `include/knot/vision.h` |
| settings card | The panel's own system page, opened by A long on the agent. It shows the address and the model and does nothing else until a key is pressed: A long leaves it for the agent, B long (2 s) hands the card to a PC. Entering it performs no action. | `src/view/face_settings.c`, `src/view/view.c` |
| USB card | The screen shown while the board hands its card to a PC: the turn is stopped, the drive is asked for, and the board restarts into the card reader. No key is acted on; a refusal returns the glass to the settings card. | `src/view/face_usb.c`, `src/app/app.c` |

## 3. One turn

| Term | Meaning | Owner |
| --- | --- | --- |
| turn | One question and the answer to it: `ask` to `idle`. The unit the journal records, the budget charges and the tester reads. | `include/knot/loop.h` |
| question | The text of an `ask`. Never "the prompt". | [link](link.md) |
| answer | The model's final text. `say` carries it in chunks, an empty one ends it; `delta` carries fragments of it as it is written. | [link](link.md) |
| round | One request and the tool results it asked for, inside a turn. Bounded by `agent.rounds`, 1 to 16. | `include/knot/config.h` |
| step | One call into the loop: advance one state and return. Not a round. | `include/knot/loop.h` |
| state | One of seven: `idle`, `assemble`, `request`, `streaming`, `decide`, `execute`, `commit`. | `include/knot/loop.h` |
| loop | The seven states and the one clock a turn is measured against, advanced one `step` at a time. Never the turn itself. | `include/knot/loop.h` |
| session | A run of turns between an open record and a seal. An `ask` joins the open one; silence seals it. | [memory](../src/memory/README.md) |
| seal | The act and the record that end a session and write the resume. `close` is the cable verb that seals. | [memory](../src/memory/README.md) |
| resume | The text the next session starts from, carried by the seal. | [memory](../src/memory/README.md) |
| prompt | The assembled bytes sent to the model: preface, policy, derived files, window, retrieved turns and tool schemas. Never the question alone. | `src/context/context.c` |
| model message | One entry in a request's `messages` array, carrying a `role`: `system`, `user`, `assistant` or `tool`. Never "the message" bare. | `src/model/model.c` |
| segment | One entry in the assembler's list: a literal, a file, a memory range or the window. | `src/context/context.c` |
| window | The run of turns the prompt carries: walked back from the newest to a floor, and cut by bytes. Not a time window and not a terminal window. | `src/context/context.c` |
| budget | `agent.budget`: the prompt's byte ceiling, 17,408 to 131,072 bytes, measured on the wire after escaping. | `src/settings/settings.c` |
| floor | Where the window stops: the oldest position it still carries. The heap's own low-water mark is a **heap floor** and always says so. | `src/context/context.c` |
| fold | Replacing the oldest turns with a node and a band file. The exchange that performs it is a **condensation**. | `src/memory/log.c` |
| condensation | The model-written text a fold leaves behind: what `REC_SEED` and `REC_SEAL` carry. Never "summary", which names a record type this build does not read. | `src/memory/log.c` |
| beat | One look at the schedule, once a minute, taken only while the core is idle. It runs a tool and opens no turn. Never "heartbeat", which is a watchdog feed. | `src/beat/beat.c` |
| schedule row | One line of `/beat/schedule.txt`: a kind, a point in time, a tool and its arguments. A "row" alone is qualified, see section 10. | `src/beat/beat_parse.c` |
| firing | One settlement of a schedule row's point: the point it was settled for, written before the tool runs. | `src/beat/beat.c` |
| grace | `KNOT_BEAT_GRACE_S`: how late a point may be reached before it is recorded as missed instead of run. | `include/knot/config.h` |

## 4. Memory and storage

| Term | Meaning | Owner |
| --- | --- | --- |
| journal | The single append-only file on internal flash, `journal.bin`. The code calls it `log` (`knot_log_*`); prose calls it the journal. | [storage](storage.md) |
| record | One framed entry in the journal. What a test run leaves is a **run record**. | [storage](storage.md) |
| record frame | The 12 bytes a record opens with: `type`, `len`, `crc32`. | `src/memory/records.h` |
| node | A condensed record covering a band. Memory is the chain of nodes. | [storage](storage.md) |
| band | The byte range of journal turns a node covers, and the `memory/band-NNNN.txt` it was written to. A run of panel pixels is a **pixel band**. | `src/memory/log.c` |
| index | Records in the same journal mapping a token hash to an offset, batched over six turns. Not a second file. | [storage](storage.md) |
| retrieval | Bringing back turns the window has lost, bounded by `memory.hits`, `memory.scan` and a clock. "Recall" names the same mechanism. | `src/memory/mem.c` |
| archive | The text export of a sealed session on TF `session/<epoch>/`: `transcript.txt`, `summary.txt`, `meta.txt`. | [storage](storage.md) |
| release | Dropping a sealed session's turns from internal flash while keeping the seal and the chain before it. | `src/memory/log.c` |
| volume | One mounted filesystem addressed by `store.h` (`/flash`, `/sdcard`). The **medium** is the storage, the **filesystem** is LittleFS or FAT, and the **store** is the port interface. | [storage](storage.md) |
| tree | The declared directories and files a boot creates. A "declared directory" is one the tree names. | `src/card/cardinit.c` |
| seed | Four things, never one: a **prompt seed** (`seeds/prompt/*.md`, embedded and written when absent), `REC_SEED` (a fold that keeps the session open), a directory **seeded** at mount, and the **memory seed** — what the next prompt's memory starts from, reported by the reading `memory.seed`. Say which. | `seeds/README.md`, [storage](storage.md) |
| receipt | The path a `knot` answer was filed at in `inbox/`. The file must outlive the receipt. | `tester/l1/inbox.py` |
| page cache | The 8 pages of 512 B in front of the journal. | `include/knot/config.h` |
| offset | A byte position in the journal. A turn's identity on the volume is its offset. | [storage](storage.md) |

## 5. The wire

| Term | Meaning | Owner |
| --- | --- | --- |
| frame | A link frame: one JSON line with `t`, `k`, `id` and `v`. A record's prefix is a **record frame**; 30 ms of captured audio is an **audio frame**. | `src/wire/frame.c` |
| `id` | `<channel>:<turn>`, issued by the core, never by the caller. | [link](link.md) |
| transport face | The cable or the socket. A **panel face** is `tui`, `translate` or `meeting`. | [link](link.md) |
| row | Always qualify: a **tool row** is one entry in the tool table, a **reading** is one named line the cable answers, a **link row** is one message type, a **panel row** is one line of the grid. | [link](link.md) |
| `op` | A tool's sub-verb, carried in the `op` field of its arguments: `board state`. | `boards/k10/README.md` |

## 6. Tools, skills and capability

| Term | Meaning | Owner |
| --- | --- | --- |
| tool | One compiled row the model can call: name, summary, schema, `caps`, start and poll. | `include/knot/tool.h` |
| tool call | The model's JSON request to run a tool. The `call` frame runs one from the cable instead. | `include/knot/tool.h` |
| result | What a tool returns to the model for one call. | `src/tools/tools.c` |
| `RUNNING` | A tool's answer meaning "not finished"; `poll` carries the wait. | `include/knot/tool.h` |
| deadline | A tool's own bound. Past it the result carries a note, and the turn does not fail. | `include/knot/tool.h` |
| skill | A `skills/<name>/SKILL.md` directory on flash, carried into the prompt as one line beside the tool table. | `include/knot/skill.h` |
| roster | The list of skills a scan found, together with the skips it named. | `include/knot/skill.h` |
| capability | One bit in a tool row's `caps` saying the hardware behind it exists: `NET`, `CARD`, `IO`, `PANEL`, `MIC`, `SPEAKER`, `CAMERA`. | `include/knot/tool.h` |
| promise | A behaviour the board commits to, one row of [capabilities](capabilities.md). Never call it a capability. | [capabilities](capabilities.md) |
| gate | The capability filter. A row whose capability is absent is neither offered nor findable. | `src/tools/tools.c` |
| redaction | Replacing a credential's value with `***` before it crosses the cable. | `include/knot/tool.h` |

## 7. The panel and the voice

| Term | Meaning | Owner |
| --- | --- | --- |
| panel | The LCD and the contract in `display.h`. "Glass" in prose is the same thing. | `port/include/knot/display.h` |
| panel face | `tui`, `translate`, `meeting`, or `setup` where the build carries the Wi-Fi card: what the panel is showing. `translate` and `meeting` are apps. Not a transport face. | `src/view/` |
| menu key | `NEXT` and `PREV`. A short press of `NEXT` (after its 200 ms double window) interrupts the page that is up, closing a setup card or canvas in front first. On the meeting page that press starts an idle meeting and pauses or resumes an open one. A double press goes back one face; holding for two seconds walks the faces forward (`NEXT`) or back (`PREV`). `OK`, where the panel has it, is spare and acts on the press when a face gives it a job. | `port/include/knot/display.h`, `src/view/view.c` |
| A key | The K10's left key; the bit keeps the name `KNOT_KEY_CHAT`. A short press is the conversation key: it opens the voice chat and the next press stops capture and confirms the joined input (after its 300 ms double window). On the meeting page it starts an idle meeting and pauses or resumes an open one. A double press is the photo key, and a long press (800 ms) opens the settings card on the agent - on any other page it comes back to the conversation. On the card A long leaves it for the agent. Translate gives the short press the same open/confirm meaning for its own input. | `port/include/knot/display.h`, `src/view/view.c`, `src/voice/chat.c` |
| cell | The box one glyph is drawn in: 8×16 at scale 1, 16×32 at scale 2. | `src/view/view.c` |
| note | The board's own line while a turn has nothing to show yet, or while it is being retried: a wait note or the sentence a failure says before its row arrives. It takes the first body row for as long as it is current and is not a row of history. | `src/view/view.c` |
| scene | One canvas object: up to 48 shapes, a text pool and a paper colour. The code also calls what it draws a picture. | `src/canvas/canvas.h` |
| canvas | The drawing model. Not the panel, and not a buffer of pixels. | `src/canvas/canvas.h` |
| raster | Turning shapes into a pixel band. | `src/canvas/` |
| pixel band | A run of pixel rows, the unit `knot_display_blit` accepts. | `port/include/knot/display.h` |
| blit | One pixel band handed to the driver; it returns when the panel has read it. | `port/include/knot/display.h` |
| splash | The boot picture: the mark and two lines, drawn before the terminal face appears. | `src/view/splash.c` |
| take | One recorded WAV, opened with capture and closed when capture stops; a storage-ceiling split is not an input boundary. | `include/knot/audio.h` |
| VAD | Voice-activity metadata available to an app's confirmation policy; it does not gate recording or the A key's chat input. | `src/audio/` |
| capture, playback | The two independent voice directions, each with its own optional header. | `include/knot/audio.h` |
| half duplex | The one rule the two voice directions obey: a person speaking stops the answer that is sounding, and while an answer is sounding the microphone's takes are held back rather than transcribed. The app layer reads the direction through `knot_speaking` and `knot_voice_dir`; it opens and closes the microphone through `knot_voice_listen`. | `src/voice/voice.c`, `include/knot/audio.h` |
| listening | The input axis a person observes: speech is being turned into text right now. Composed once in `knot/state.h` as `input` (`OFF`/`ARMING`/`HEARING`/`SETTLING`); the navigation row's ear icon reads it, and the agent's status word says `LISTEN` while HEARING or SETTLING. The microphone stays warm, so the icon never says "microphone off". | `include/knot/state.h`, [app-language](app-language.md) |
| speaking | The mouth's two facts: the switch (`voice.speak`), which says whether answers will be spoken, and the activity (`output`: `QUIET`/`SYNTH`/`SOUND`), which says whether speech is being produced. The navigation row's mouth icon shows the switch, with an accent while producing. | `include/knot/state.h` |
| microphone | The hardware capture path (`knot_mic_*`). Its recorder states `off`/`listening`/`recording` are the device's own, reported by the cable's `mic` row, and are not the user semantics - those are **listening**. The sensor stays warm unless a mutually exclusive page takes it. | `include/knot/audio.h` |
| work | The page's foreground activity, one of `IDLE`/`LISTEN`/`THINK`/`EXEC`, composed once in `knot/state.h` and read by the status row and the web. Not the loop's seven states. | `include/knot/state.h` |
| input | The ear: `OFF`/`ARMING`/`HEARING`/`SETTLING`. HEARING means speech is being turned into text now; the recorder's states are device facts, not this. | `include/knot/state.h` |
| output | The mouth's activity: `QUIET`/`SYNTH`/`SOUND`. Distinct from the switch `voice.speak`. | `include/knot/state.h` |
| voice switch | Whether answers will be spoken (`voice.speak`), the expectation a person reads from the mouth icon. Not the same as **output**, and not the capability: with `tts.enable` off the switch reads off and no speech is requested. | `include/knot/state.h`, `src/voice/ear.c` |
| speech capability | One of `asr.enable` (this board hears) and `tts.enable` (this board speaks). Independent switches for a deployment whose provider offers one direction and not the other; off is no request of that kind, not a quieter answer. | `src/settings/settings.c`, `web/settings.html` |

## 8. Settings and the destructive verbs

| Term | Meaning | Owner |
| --- | --- | --- |
| setting | A provisioned key in NVS, one string per key: `agent.budget`, `llm.key`, `session.idle`. | `src/settings/schema.h` |
| reading | A name the board answers but does not store: nothing to set, nothing to reset (`ram.status`, `agent.window`). | `src/settings/settings.c` |
| settings table | The whole persisted set, versioned by `KNOT_SETTINGS_SCHEMA`. | `src/settings/schema.h` |
| provisioned | One of the five kinds of constant: written over the cable at runtime. The others are diagnostics, shape, platform and contract. | `include/knot/config.h` |
| shape | A compile-time constant whose value changes `.bss` or flash, so changing it is a rebuild before it is a tuning choice. | `include/knot/config.h` |
| console | The cable surface: `get`, `set`, `reset`, `wipe`, `format`, `ap`, `call` and `view`. | `src/settings/console.c` |
| reset | The setting verb: one key, or the whole table, back to its defaults. A hardware restart is a **restart**. | [link](link.md) |
| wipe | Destroy what the scope names: `settings`, `memory`, `card` or `all`. | [link](link.md) |
| format | FAT-format the TF card and recreate its tree. Internal flash is untouched. | [storage](storage.md) |
| init | Create what is absent at mount, and nothing else. Never destructive. | `src/card/cardinit.c` |

## 9. The tester

| Term | Meaning | Owner |
| --- | --- | --- |
| level | L0, L1 or L2: what a test asks about, and the directory it lives in. | `tester/README.md` |
| instrument | An L1 script that asks and records. It judges nothing. | `tester/README.md` |
| bank | A question file: `objective`, `ends`, then questions only. | `tester/l2/bank/` |
| run | One execution of a bank or a plan, leaving a run directory. | `tester/lib/` |
| run record | What a run leaves: the report and the wire capture. Not a journal record. | `tester/README.md` |
| report | The machine-readable account of one run. | `tester/l2/report.py` |
| finding | One thing worth reading, recorded rather than retried. | `tester/README.md` |
| fixture | A model response replayed on the host (`KNOT_FIXTURE`). | [the core README](../README.md) |
| trace | The board's own log lines, read before any conclusion. | `tester/README.md` |
| `objective`, `ends` | The two headers a bank opens with: what the run is meant to establish, and when it is over. | `tester/l2/bank/tools.txt` |

## 10. Words that carry two meanings

The table above gives each word one entry. This one is the list of words whose entry cannot
be read without the sentence, so a writer who uses them owes the reader a qualifier.

| Word | One meaning | The other | Write instead |
| --- | --- | --- | --- |
| `port` | the port layer, thirteen headers | socket port 7373; the serial device | "the port", "socket port 7373", "serial port" |
| face | transport face: cable or socket | panel face: `tui`, `translate` or `meeting` | "transport face", "panel face" |
| frame | a link frame | a record frame; an audio frame | name the kind |
| message | a link frame | one entry in a request's `messages` array | "frame", "model message" |
| band | a journal band | a pixel band | "journal band", "pixel band" |
| row | a tool row | a reading; a link row; a panel row; a schedule row | name the kind |
| window | the conversation window | a time window; a terminal window | "window", "the window between X and Y", "terminal" |
| floor | the window floor | the heap floor | "window floor", "heap floor" |
| log | the journal, in code | the board's log text; `boot.log` | "journal", "log line", "`boot.log`" |
| record | a journal record | a test run's record | "record", "run record" |
| seed | a prompt seed | `REC_SEED`; a seeded directory; the memory seed | "prompt seed", "`REC_SEED`", "seeded", "memory seed" |
| run | a tester run | a tool that is `RUNNING` | "tester run", "the tool is running" |
| station | a Knot station | a Wi-Fi station | "Knot station", "Wi-Fi station" |
| call | a tool call | the `call` frame | "tool call", "`call` frame" |
| reset | a settings reset | a hardware restart | "settings reset", "restart" |
| ready | the `ready` frame at boot | the window before the settings rows are served | "`ready`", "not ready" |
| model | the cloud model | the model client in `src/model/` | "model", "the model client" |
| image | the firmware image | a canvas picture | "firmware image", "scene" |
| host | the PC at the cable's other end | the `platform/host` backend | "host", "the host backend" |
| app | the firmware in `app/` | the client end of the wire | "app", "client" |
| platform | the port implementation | a processor or a board | "platform", "board" |
| capability | a `caps` bit | a promise | "capability", "promise" |
| core | the project | the `src/` layer | "the core", "`src/`" |
| owner | the owner of a fact or a design | the owner of a turn | "owner", "the turn's owner" |

## 11. The ways something does not happen

Seven words carry most of the refusals in this tree, and swapping two of them changes what a
reader thinks happened. They are not synonyms.

| Word | It means | It does not mean |
| --- | --- | --- |
| refuse | the board answers `err` with a reason | failed |
| fail | a transfer or a step broke, and the turn names it | refused |
| drop | discarded whole with nothing interpreted | refused: no answer is sent |
| silence | no reply on purpose, as `close` with nothing to seal | a bug |
| skip | present but not used: an unknown record type, a file past its cap | deleted |
| busy | refused because a turn holds the core | broken |
| absent | the capability is not on this board: `-1` or `NULL` at boot | an error worth retrying |

## 12. Words to retire

| Do not write | Write |
| --- | --- |
| "summary chain" | "node chain" |
| "stop the turn" | "cancel the turn" |
| "close the session", as a description | "seal the session"; `close` is the verb |
| "the log", meaning the journal | "the journal" |
| "image", meaning a canvas drawing | "scene" |
| "eight ports and two optional" | "thirteen headers: ten required, three optional" |
| "capability", meaning a promise | "promise" |
| "port", meaning a socket or a serial device | "socket port", "serial port" |
| "removable SD card" or "memory card" | "TF card" |
| "one agent loop", meaning one turn | "one turn"; the loop is the state machine |
| "utterance", meaning one sentence | "question", "answer"; the tree names no unit below them |
| "message", bare, meaning a link frame | "frame" |
| "message", bare, meaning one request entry | "model message" |
| "round" or "cycle", meaning a whole turn | "turn"; a round is one request inside it |
| "heartbeat", meaning the beat | "the beat"; a heartbeat is a watchdog feed |

## 13. Keeping this page

1. **A word joins this page in the commit that starts using it**, in the table it belongs to.
   A page filled in at the end records words nobody looked up.
2. **A document that needs a second meaning adds a term, not a second sense.** If no term can
   be found, the sentence is what is wrong.
3. **Two rows that disagree are a defect in the older row.** Fix that row against its owner;
   do not soften this one until both are true.
