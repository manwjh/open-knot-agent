---
title: What the board promises
date: 2026-11-03
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# What the board promises

> **TL;DR** — One row per behaviour a person could notice breaking, and the third column says
> what would notice. Where that column is empty, nothing would.

## A note on the third column

The board-level black-box harness (`tester/l1`, `tester/l2`) is not part of this
repository. Where a row used to name it, the column now reads `—`: the promise is
still made, and nothing in this tree watches it. The host suite in `tests/` and
the Python invariants in `tests/python/` are what this repository runs.

## 1. Why this page exists

This page is an inventory of *what the board does*, in the words of the person standing at the
board, and it pairs every answer with what would catch it going away.

It serves one moment in particular: **retiring a stack**. When a body of code leaves the
tree, the code is read against this page and every row it carried is answered for: built again,
written down as deferred, or dropped on purpose. A promise that lives only inside an unread
file leaves the tree with that file.

An empty third column records that nothing watches that promise yet, and therefore where the
next regression will land.

## 2. Joining a network

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| The board joins the network that answered last, and rejoins after a router reboot without being asked | `platform/esp32/board.c` — `knot_board_join`, `knot_board_poll` | — |
| Five networks it has joined are remembered, most recent first, and the sixth evicts the one that has not answered in the longest | `src/settings/credlist.c` | `make check` |
| The front of the remembered list is tried first; the provisioned pair is the fallback for a name never joined, and a copy identical to one in the list is skipped | `credlist.c` — `knot_cred_pick` | `make check` |
| A network can be added or forgotten from the cable without joining it first, and the board rejoins at once | `src/settings/console.c` — `on_ap`, `main.c` — `networks` | `make check` |
| One name failing is one name: the next is tried at once, and only a whole round that found nothing waits — 1 s doubling to 60 s | `board.c` — the disconnect handler, `knot_board_poll` | — |
| A link that drops after an address was reached goes back to the name that was working, because that name is now at the front of the list | `board.c` — `remember_joined` | — |
| An association that never gets an address is left after 15 s rather than sat on | `board.c` — `DHCP_GRACE_MS`, `begin_attempt` | — |
| Exactly one copy of a credential exists, in NVS; the driver keeps none, so a rollback cannot win with an older network | `board.c` — `WIFI_STORAGE_RAM` | — |
| A wipe forgets the list and takes the station down with it | `boards/k10/main/main.c` — `wiped`, `knot_wifi_forget_all` | — |

## 3. Being configured over the cable

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| A value is judged where it is written, and a stored value this firmware would not accept is refused at boot rather than half-applied | `src/settings/settings.c` — `value_ok`, `load` | — |
| A table written by a newer schema is refused whole and says so, instead of being read with defaults | `settings.c` — `KNOT_READY_FOREIGN` | — |
| `get`, `set`, `reset`, `wipe`, `format`, `ap`, `call` and `view` answer on the cable that already carries the logs | `src/settings/console.c` | `tests/python/link_test.py`, — |
| A write takes effect on the next turn, with no reboot in between | `main.c` — `applied` | — |

## 4. Answering a turn

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| One turn at a time; a finished turn returns to idle, and a turn in flight refuses a reset rather than racing it | `src/loop/loop.c` | — |
| The prompt budget is a setting — 17,408 to 131,072 bytes — and the window is cut by bytes, never by slots | `settings.c`, `src/memory/` | — |
| The round cap is a setting, 1 to 16; a turn that reaches it answers from what it has, with the tool table left out of that request, rather than going quiet or ending empty | `settings.c`, `loop.c` | `tests/turn_test.c` |
| A tool call is answered by the rows this build offers, and a name it does not offer is refused by that name | `src/tools/tools.c` | — |
| A tool call is one log line naming the row and the redacted arguments, and one at its boundary naming done or failed, the result bytes and the time it took | `loop.c` — `exec_step` | — |
| The table a request carries is bounded: when the build's table is wider than one request, the shared rows and a `tool` row that lists the rest are offered, and a row the model asks for by name is carried from the next round | `src/tools/tools.c`, `src/tools/metatool.c`, `src/loop/loop.c` | `tests/turn_test.c` |
| A turn whose answer claims a call it never made has that receipt dropped and is asked once more; a wordless answer is retried rather than nudged | `loop.c` — `decide` | `tests/turn_test.c` |
| A turn that produced no answer names what ended it | `loop.c` | — |
| A turn the board already knows it cannot send — no key, no link, no handshake buffers — is refused before its prompt is built, and the words are kept for a retry | `loop.c` — `turn_block`, `knot_net_block` | `tests/turn_test.c` |

## 5. Remembering

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| Every turn is appended to the journal with a checksum, and a record is verified on read rather than trusted | `src/memory/log.c` | — |
| The window folds by bytes; a fold writes `memory/band-NNNN.txt` to flash and a node naming it | `src/memory/log.c` | — |
| Retrieval brings back turns the window has lost, bounded by `memory.hits`, `memory.scan` and a clock, and the reading says which bound stopped it | `src/memory/mem.c` | — |
| A session idle for `session.idle` minutes seals and writes the resume the next session starts from; the seal is taken while the board is idle, not in front of the next question | `loop.c`, `src/memory/` | — |
| The memory's whole loop — journal, turns, bands, nodes, last lookup — is answered in one reading, `memory.cycle` | `src/knot_core.c`, `src/memory/` | — |
| A session can be sealed on demand with `close`, the same seal a silence performs | `src/wire/session.c`, `loop.c` | — |
| `prompt/SOUL.md`, `prompt/AGENTS.md` and `prompt/USER.md` on internal flash are read when a turn's system message is built; a board with external RAM builds it once and serves the turns that follow while the files, the remembered bands and the clues hold | `src/prompt/prompt.c`, `src/context/context.c`, `src/loop/loop.c` | — |
| A skill is a `skills/<name>/SKILL.md` on internal flash; the roster is read from it, and the model can author one when `skill.author` is on | `src/skills/`, `src/tools/skilltool.c` | — |

## 6. The tree

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| The tree is internal `journal.bin`, `prompt/`, `skills/`, `notes/`, `memory/`, `beat/`, `logo.hex`, `boot.log` and `boot.prev.log`, plus on TF `voice/`, `voice/rec`, `voice/play`, `inbox/`, `session/<epoch>/`, `tmp/` and `photos/`. A missing declared directory is seeded at mount; a missing `logo.hex` is seeded from the built-in mark when the boot picture binds | `src/card/cardinit.c`, `src/view/splash.c` | — |
| `fs` lists, finds, reads, writes, appends and removes inside the tree, and refuses a path that leaves it | `src/tools/fstool.c` | `make check`; L1 `protocol.py` |
| `fs` refuses to write or remove `memory/`, `skills/`, `voice/`, `session/`, `photos/`, the journal at the root, and the root itself | `fstool.c` | `make check`; L1 `protocol.py` |
| A wipe clears the declared directories, seeds them again, and says how many names went and what would not | `src/settings/reset.c` | — |
| A sealed session is exported to the card as text under `session/<epoch>/`: `transcript.txt` (the turns, in the band's own shape), `summary.txt` (the resume) and `meta.txt` (format, epoch, sealed, turns, bytes, crc32). Each file is written as `.tmp` and renamed, and a name already taken gets a suffix instead of overwriting the session before it | `src/memory/log.c` | `tests/archive_test.c` |
| The archive is the memory's, not the file tool's: `fs` refuses to write or delete `session/`, and `wipe memory` removes the bands, the journal and the card's archives together and opens a fresh session | `src/tools/fstool.c`, `src/memory/report.c` | `tests/archive_test.c` |
| A boot without the TF card runs with less: it names the missing card and runs turns. The prompt and the skills are on flash; the session export, the station's receipts, the scratch tree and the voice tree are the card's | `board.c`, `boards/k10/main/main.c` | L1 `nocard.py` |
| The TF card is mounted at boot when one answers, and on demand afterwards: there is no card-detect line, so a card put in later is made visible by `board op=card`, which mounts it and answers the clock it settled on. A mount offers 20 MHz and steps down to 4, so a card that will not run at the top speed is slower rather than absent | `platform/esp_common/sdcard.c` | L1 `protocol.py`; `make check` |
| The TF card can be lent as a block device: `knot_sd_hold` unmounts the volume (refusing while a file is open), keeps the card initialised, and publishes its own geometry and 512-byte sectors. While it is out `knot_sd_mount`, `unmount` and `format` all refuse, so there is one owner at a time; `knot_sd_release` puts it back and the next mount re-reads whatever the borrower wrote. This is the half a USB drive needs, and it is the only path where the card exists without a FAT | `platform/esp_common/sdcard.c`, `include/knot/card.h` | `make check`; `board op=card q=hold` |
| The settings card's long B spends one boot as a card reader: it writes the USB intent and names the provisioning slot, the board restarts into the provisioning image, and that image hands the TF card to the PC; RST brings the cable back. The agent image links no TinyUSB | `boards/k10/main/boot_switch.c` — `knot_board_usb_request`, `platform/esp32s3/usb_storage.c` — the drive | `make check`; `board op=card q=hold` |
| A chip whose panel shares the card's SPI controller takes one card step at a time, and no file holds the bus whole. The K10 gives the card its own controller, so the panel and the card do not wait on each other | `platform/esp32/store.c`, `platform/esp32s3/store.c`, `knot_board_config.h` | — |

## 7. Time and place

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| The clock is asked of a server at boot rather than trusted from flash, and checked again once a day | `board.c`, `platform/esp32/clock.c` | — |
| The moment is written every 30 s, so a reset costs that interval rather than everything since the last correction | `clock.c` | — |
| `time.utc_offset` moves the local hour shown in the prompt and on the glass; with nothing set the board's own default (+08) is used without claiming a fix | `settings.c`, `src/context/now.c` | — |
| The board's place is the owner's `city`; there is no network location lookup, so a board that was never told a city reads `place unknown` | `settings.c`, `src/prompt/owner.c`, `boards/k10/main/board_tools.c` | `make check` |
| A schedule row runs its tool within a minute of its point, once, and only while the board is idle and knows the hour — a point already recorded is never run twice, and a backlog of periods is one firing | `src/beat/` | `tests/beat_test.c` |
| The agenda page is the clock: a full-bleed face with the companion centred, the hour in the top-right, the date under it, the nearest next firing and the two key hints; its four corner icons carry ear, mouth, link and page. It declares only the panel and holds nothing on entry. A may invite an ordinary chat: the live row carries the recognised sentence, B mutes when idle or interrupts an invited turn, and leaving closes the chat, playback and turn. Waiting-for-clock, empty and parse-error states are distinct. Forward beat queries skip points already fired and collapse a period backlog to the newest due point | `src/app/app_agenda.c`, `src/view/face_agenda.c`, `src/view/clock_digits.c`, `src/beat/beat.c`, `src/beat/beat_math.c` | `tests/beat_test.c`, `tests/app_test.c`, `tests/view_agenda_test.c` |
| A reminder is one call, not a schedule line written by hand: `remind add` takes a gap (`when "+10m"`), a local hour (`at "2026-11-24 09:00"`, turned into an epoch second with the board's offset, so the hour a person reads is the hour that fires), or an hour every day (`daily "09:00"`, with an optional day mask), and writes the `voice` row behind it; `remind list` reads them back and `remind cancel id` drops exactly one, moving the state file's anchors with it so later rows keep their firings. The id is the tool's own, carried in the row's arguments, not the schedule's row number | `src/tools/remindtool.c`, `src/tools/rows.c` | `tests/remind_test.c` |

## 8. Hands and senses

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| `board` reports what only the hardware knows: settings, readings, resources, the clock, a skill rescan | `boards/k10/main/board_tools.c` | — |
| What the model is told the board is and what `board op profile` answers are one line, read from the same assembled block — a board answering something the prompt never told it is the failure this prevents | `boards/<board>/seeds/prompt/env.md` (first line), `boards/k10/main/board_tools.c` | `make check` — a core seed that names a board, a board without a hardware half; — |
| `screen` is the canvas app's own tool, offered on the canvas page and never to the agent: `draw` composes and edits the picture, `stat` reads it back, and `clear` empties it. A simple named shape is drawn straight from the words; anything else opens the canvas app with the sentence as its first question. The whiteboard is an app, not the conversation's layer, and `translate` and `meeting` leave the agent too - the page is not a turn. A picture brought out by a verb nobody knew is a picture nobody saw: drawing raises it by itself | `src/canvas/screentool.c`, `src/canvas/canvasapp.c`, `src/tools/tools.c`, `src/view/view.c` | —, `tests/health_test.c` — `scan_the_whiteboard_draw_and_clear`, `tests/rows_test.c`, `tests/app_test.c` |
| The cell the terminal body is drawn at is remembered, a no-op does not spend a commit on the medium, and the settings reset puts the glass back to one | `src/view/view.c` — `knot_view_scale_*` | `tests/health_test.c` — `scan_view` |
| Translate takes a sentence from the microphone or one typed into the web page; both are one row in the same one-at-a-time chat, and the glass draws a typed sentence in the mark ink and a heard one in ordinary text while the web page names the channel `voice` or `typed` | `src/translate/translate.c` — `knot_translate_type`, `knot_translate_source`; `src/view/face_translate.c`; `boards/k10/main/web.c` — `/api/translate/say`; `knot-core/web/chat.html` | `tests/app_test.c` — `translate_is_its_own_chat`; `tests/view_translate_test.c` — `a_typed_sentence_joins_the_chat` |
| The terminal body is the conversation and nothing else: the question, the answer and a failure. The turn's process — the sentence being recognised, a wait note, and the turn's phase — lives in a fixed one-row zone at the bottom of the body, never a row of the conversation, and the conversation above keeps its height as they come and go; the log lines are the cable's and the web module log's | `src/view/view.c` — `knot_view_note`, `knot_view_hear`, `view_note_line`; `src/view/face_tui.c` | `tests/view_test.c` — `a_note_is_not_a_row`, `a_heard_draft_is_the_gray_note`; `tests/health_test.c` — `scan_view` |
| Every key is one gesture machine: a click after its double window, a double on the second release, a long at its threshold. A short is the ear on every page: it opens the page's voice input and the next press closes it - the chat on the agent and the clock, translate's own sentence, the meeting's take; on the meeting page a closed ear starts or resumes and an open one pauses, and A never ends the meeting. A double takes a photo (on the agent page), and a long (800 ms) opens the settings card on the agent (on any other page it comes back to the conversation); the card shows the board's address and model and does nothing until a key is pressed - A long leaves it for the agent, B long (2 s) hands the card to a PC with the USB card up on the way. B short interrupts the page that is up - agent, translate, setup or canvas; on the agent or clock with nothing in flight it toggles the mouth, the one global speaker switch the navigation row reports. On the meeting page it pauses a take or resumes a paused one, and only B long ends the meeting. B double is reserved; B long (2 s) stops the app's work, the page staying up - on the meeting page it ends the take (never while recording) and leaves the summary page, from which the next meeting starts once the summary has landed. The single action waits its own window: 300 ms for A, 200 ms for B | `src/view/key.c` — `knot_key_sample`; `src/view/view.c` — `view_key`, `key_action`, `page_home`; `src/view/face_settings.c`, `src/view/face_usb.c`; `src/app/app.c` | `tests/view_test.c` — `keys_confirm_each_gesture_once`, `a_double_press_asks_for_a_photo`; `tests/app_test.c` |
| A closed meeting leaves no history: ending it (B long, or the cable's `meeting_off`) asks the model once for a short, one-screen professional summary shown on the meeting page, and then the folder and its state file are removed from the card. No clue, no index and no search | `src/meeting/meeting.c`, `src/view/face_meeting.c` | `tests/meeting_summary_test.c` |
| `voice` continuously captures PCM+VAD frames, records every frame from capture start to stop (VAD is app-level confirmation metadata, not a take gate), and speaks one back; a committed answer splits on `<say>…</say>` — the say is returned as 24 kHz PCM and played as it arrives when `voice.speak` is on and `tts.enable` is on, and the panel shows the whole answer with the tag stripped, one newline where the say ends, and the say itself in the speaking ink; `voice.save` may also write the same samples, at the rate that was played, to `/voice/play/tts.wav`; off is text alone, and a direct speech request still speaks | `src/audio/` — `capture.c`, `recorder.c`, `player.c`; `src/voice/`; `src/tts/`; `src/text/text.c`; `src/view/screen.c`, `src/view/face_tui.c`; `src/tools/voicetool.c` | `tests/view_test.c` — `the_spoken_sentence_wears_its_own_ink`; —; —; `tests/recorder_test.c`; `tests/vad_test.c`; `tests/asr_test.c`; `tests/asr_live_test.c`; `tests/meeting_voice_test.c`; `tests/tts_test.c`; `tests/text_test.c` |
| Speech in and speech out are two capabilities, switched separately: `asr.enable` off refuses every session — live, file, meeting, translate, `voice asr` — and no microphone opens for speech; `tts.enable` off takes back the answer, a call's chosen words and a stream, and no request reaches the service. The two are independent, so a board whose provider offers only one direction runs with the other off. A page that is speech first still opens and names the missing capability on its glass; a session that was already armed is refused at the next open. | `src/settings/settings.c` — `knot_settings_asr_enabled`, `knot_settings_tts_enabled`; `src/asr/asr.c`; `src/tts/tts.c`; `src/voice/`; `src/app/app.c` — `res_available`; `web/settings.html` | `make check`; `tests/asr_test.c` — `a_capability_off_opens_no_session`; `tests/tts_test.c` — `a_capability_off_is_no_request`; `tests/health_test.c` — `scan_settings` |
| A build with `KNOT_SPEECH` off offers no `voice` row, has no chat session, and a turn is text alone; the six modules are replaced by absent backends that answer the whole header, so the loop's idle hook is the same code either way | `src/asr/none.c`, `src/voice/none.c`, `src/transform/none.c`, `src/meeting/none.c`, `src/tts/none.c`, `src/translate/none.c`, `src/tools/rows.c`, `components/knot_core/Kconfig` | `make check` and `make check-absent` — `tests/rows_test.c` asserts the row is offered exactly when the path is built |
| `look` is one tool call that photographs, keeps, reads and remembers in one pass: it writes the JPEG straight to the card's `photos/`, indexes it in `photos/index.jsonl`, inserts the frame into the conversation, and has a vision model classify it — the classified words are the tool's answer, so the turn's prompt never carries a photo. The same words are filed in the journal as a visual memory of their own (`knot_vision_photo_remember`), so `recall` finds "what the board saw" apart from the conversation. With `photo` naming a card file it describes that photograph again without a shutter, so a found original has an action behind it | `src/vision/`, `src/tools/rows.c` | `tests/vision_test.c` — `scan_a_stored_photo` |
| The photo key (double-press) only takes the picture: the shared shutter (`knot_vision_photo_capture`) writes the JPEG to the TF card, writes the panel's raw RGB565 copy beside it, refuses out loud when no card is there (nothing is written to internal flash), inserts a `take a photo, <path>` row and the picture into the conversation, and offers a static quick-action menu (`1) What is this` / `2) Extract card` / `3) Read text`). No turn opens and no vision call is spent yet — the photograph is a temporary file until the person picks an option or says their own words, whose turn carries the picture. A bare number maps to that option's vision question and its instruction (`knot_vision_option`), so `Extract card` and `Read text` read the picture with their own question rather than the default description. When the turn answers, the answer is filed in `photos/index.jsonl` and in the journal as the visual memory (`knot_vision_photo_remember`); a picture never asked about is never a fact. The picture is scaled to the panel width and capped at eight text rows and scrolls with the conversation like any row | `src/vision/photo.c` — `knot_vision_photo_capture`, `knot_vision_photo_pin`, `knot_vision_photo_poll`, `knot_vision_options`, `knot_vision_option`, `knot_vision_photo_remember`, `include/knot/vision.h`; `src/loop/loop.c` — `knot_loop_photo_hold`; `src/view/view.c` — `knot_view_photo`, `knot_view_menu`; `src/view/face_tui.c` | `tests/vision_test.c`, `tests/view_test.c` — `a_photograph_joins_the_conversation` |
| Every photograph is on the card under `photos/`, with `photos/index.jsonl` holding its path, hour and the board's words about it — a look's classification (extracted fields or a short description) or the photo key's answer. Those words are also a journal turn of their own, so `recall` finds "what the board saw"; `board op=photos q=...` answers the files whose content (or path) matches, newest first, and either names the path for `look photo=...` | `src/vision/photo.c` — `knot_vision_photo_index_add`, `knot_vision_photo_remember`, `knot_vision_photo_record`, `knot_vision_photo_find`; `boards/k10/main/board_tools.c` | `tests/vision_test.c` |
| The camera is a build choice: `CONFIG_KNOT_CAMERA=n` links the absent backend, never notes the capability and never offers `look`, so a board without a sensor carries neither the driver nor the request buffers | `components/knot_core/Kconfig`, `platform/absent/camera.c`, `src/vision/none.c` | `make check`; `tests/vision_test.c` |
| `vision on` / `vision off` is asked at the shutter: off refuses the look in one sentence and takes no picture, and a write over the cable governs the next look, not the next boot | `src/vision/vision.c`, `src/settings/settings.c` | `tests/vision_test.c` |
| A look reads the `llm` account — its base (`https://api.deepseek.com/chat/completions`), model (`deepseek-flash`) and key — never a separate vision row, so one account describes the conversation and the photo alike | `settings.c` — `knot_settings_vision_*` | `tests/vision_test.c` |
| The JPEG is checked before the request is built — at least 512 bytes, at most 128 KiB — and a frame that fails either bound is refused with the bound named | `src/vision/vision.c`, `include/knot/config.h` | `tests/vision_test.c` |
| A vision answer arrives as SSE; each `data:` delta is appended to one page, and a response that ends without a description is refused rather than read as an empty picture. A failed request names the HTTP status and the endpoint's own words | `src/vision/vision.c` | `tests/vision_test.c` |
| An RGB565 image is published under a name and drawn as a canvas shape: the canvas keeps the pointer, not a copy, so a 320×240 frame costs no second buffer; the screen script's `image name x1,y1 x2,y2` places it, any UI can call the API, and the camera's last frame is `camera` | `src/canvas/image.c`, `src/canvas/raster.c`, `include/knot/view.h` | `tests/canvas_test.c` |
| `knot` delivers a request to a station and leaves the answer in `inbox/` on the TF card, naming the file, so a feed of any size costs the prompt nothing | `src/tools/stationtool.c` | — |
| `agentmail` sends one message over SMTP: STARTTLS or implicit TLS, AUTH LOGIN, and an attachment read from the volume as the socket takes it. The server's own refusal (`535 …`, `550 …`) is the answer, so a model can tell a wrong password from a wrong address. The body and the attachment go up as base64, so no line of a message can be read as the DATA terminator | `src/agentmail/agentmail.c`, `src/tools/agentmailtool.c`, `port/include/knot/net.h` | `tests/agentmail_test.c` |
| The mailbox is device configuration: `agentmail.host` (SMTP), `agentmail.port`, `agentmail.imap` (IMAP host), `agentmail.user` and `agentmail.pass` live in settings, so the account does not travel in a prompt and the password is masked on the cable like any other secret. A call that names a server or an account wins for that send; the port decides the encryption (465 implicit, 25 none, anything else STARTTLS) unless the call says `tls`. With neither a setting nor an argument the send is refused in a sentence that names the setting | `src/settings/settings.c`, `src/tools/agentmailtool.c` | `tests/agentmail_test.c` |
| `agentmail op=inbox` reads the mailbox with IMAP as the AgentMail standard spells it - `agentmail.imap` (993 over TLS): the newest messages' sender, date and subject, with encoded words decoded and folded headers joined. The messages stay on the server - the answer is a listing. A server that refuses the login answers in its own words, and a literal that arrives in one segment is counted rather than dropped | `src/agentmail/agentmail.c` (`imap_poll`), `src/tools/agentmailtool.c` | `tests/agentmail_test.c` |
| `agentmail op=read n` fetches that message whole with IMAP onto the volume: `inbox/agentmail-<time>-<n>.eml` holds the bytes the server sent, and when the message is one plain part `inbox/agentmail-<time>-<n>.txt` holds it decoded (base64 and quoted-printable). The bytes are appended as they arrive, so a 12 KB message costs no 12 KB buffer, and a `multipart/*` body gives its first `text/plain` part, so the HTML copy a mail client sends beside the text is not what lands in the `.txt`. A part that is neither is named as such rather than written out as an empty page | `src/agentmail/agentmail.c` (`S_IMAP_FETCH`), `port/include/knot/store.h` | `tests/agentmail_test.c` |

## 9. Saying what is wrong

| Promise | Where it lives | What would catch it breaking |
| --- | --- | --- |
| `wifi.status` names the reason the last association ended in words a person uses, not a driver code | `board.c` — `ROWS[]` | — |
| `wifi.ping` sends three ICMP echoes to the gateway and answers how many returned and the mean time. A turn that is open is refused | `board.c` — `ping_text` | — |
| `wifi.saved` reads the list in the order it is tried, names only | `board.c` — `row_wifi_saved` | `make check` |
| `ram.status` ends with the boot reason — `power-on`, `panic`, `brownout`, `task watchdog` | `board.c`, `platform/esp32/bootlog.c` | — |
| The boot's account reaches flash as `boot.log`, and a boot that died leaves the last one as `boot.prev.log` | `platform/esp32/bootlog.c` | — |
| A boot's account outlives the RAM ring: when the boot opens `boot.log` the platform copies this boot's reset header and the tail of the boot before it, and the page reads that copy, so the lines before a reset are readable without a cable | `platform/esp32s3/bootlog.c` — `snapshot`, `header`, `knot_bootlog_tail`; `board_settings.c` — `boot_log_get` | L1 `page.py` — `the_boot` |
| The web's module log is one stream in the order it was written; every line carries the board's clock and its level, and a tab filters that stream by module rather than reading a second ring, so no line is drawn twice | `boards/k10/main/agentlog.c`, `board_settings.c`, `web/chat.html` | L1 `page.py` — `the_log` |
| The playback rhythm is beside the log: the ring against its budget, the underruns, the samples passed over, the frames dropped and the largest jump | `board_settings.c` — `tts_log_get`, `web/chat.html` | — |
| The heap is reported in stages, so a phase that costs a kilobyte is named rather than averaged into the total | `board.c` — `knot_board_heap_stage` | — |

## 10. Not promised on purpose

- **A network chosen by signal strength.** The list is tried in order, the network that answered
  last first; `wifi.scan` is a question a person asks, not a decision the board makes. Choosing for
  the person would make `wifi.status` a report about a network nobody asked for.
- **A second copy of a credential, anywhere.** One answer to "which network is this board on", and
  the settings reset is the way to change it.

## 11. Keeping this page

1. **A promise is added in the commit that adds the behaviour**, in the same table as its
   neighbours. A page that is filled in at the end is a page nobody trusts.
2. **A stack on its way out is read against this page.** That reading is the only moment the
   inventory is cheap, because the code is still in the tree.
3. **A deferred promise is written here, in the row it concerns.** This page is what a person
   consults at a board that is failing, so the row is where the answer has to be.
4. **An empty third column is worth more than a covered one.** Filling it is a suite or a bank;
   repeating a row that is already covered buys nothing.
