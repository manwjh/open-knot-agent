---
title: The meeting — what the microphone said, kept
date: 2026-11-15
status: active
---

# The meeting — what the microphone said, kept

> **TL;DR** — A meeting is a folder and a state file. One continuous PCM take
> runs from start to stop, independent of VAD silence. Audio streams to XKnot
> `/v1/tools/asr`; each `text` snapshot draws the current sentence, each
> `finish_text` settles one and is written as its own line, and stop sends one
> `finish_audio`. The lines are written under `/voice/meet/`. No turn is
> opened, because a board that answered every sentence would be a participant.
> A meeting leaves no history: ending it asks the model once for a one-screen
> summary shown on the page, then the folder is removed.

## 1. Why it is not a turn

A turn is one question and one answer, held in RAM, over in a sentence. A
meeting can run for an hour and is read while it happens. The loop transcribes
in `idle`, just as it does for a short take; the difference is that meeting words
land in a file rather than becoming a question.

## 2. What carries it

A live meeting puts the recorder in continuous mode, intake owns the one ASR
session, and this module keeps the words. The card holds both audio and text:

```
/voice/rec/20261112/103012.wav
/voice/meet/20261112/103000/103012.txt   103012  the room agreed
```

One live meeting is one continuous take, written as a line per sentence the
service settles; a draft that never settled is written when the person stops. A
sentence longer than its buffer is flushed in bounded chunks, so `ls` on the
meeting folder shows the transcript in order. A live take with no words is left
out.

A line is a file, and a file is not cut to a buffer: the words are handed to the
card in pieces, so a sentence has no length of its own to be truncated at. The
meeting has no total of its own either - the folder grows one file per settled
sentence and is bounded by the card. The page has two areas: the content window
is the last part of the record, ten rows at most, and the live row is the bottom
two lines showing the sentence being recognized now (reserved even when nothing
is being said, so the window does not jump). A settled sentence
leaves the live row and takes its place at the bottom of the window; the live
row is dim, and every settled line opens with a two-cell indent. The indent is
what separates one line from the next on a 16 px font at a 16 px pitch, where a
blank row between paragraphs would cost more than the screen has. The window is
a view of the record, not
the record; the web face keeps every numbered row it receives, so its transcript
grows past the window while it is open.

## 3. What a reboot believes

`/voice/meet/state` holds the open meeting's folder, or nothing. It is written
when a meeting opens and emptied when it closes. `knot_meeting_resume` restores
the meeting the file names when the meeting page is entered. The folder name is
accepted only under the meeting root. The page opens on the folder's newest
lines, read back into the glass, so a resumed meeting does not start on an empty
screen. A paused meeting keeps the same file, so a pause survives a reboot the
way an open meeting does - but the board itself always boots on the agent, and
the meeting page is what resumes it.

## 4. One continuous take

The live meeting uses one binary-PCM WebSocket from start to stop. The recorder
is continuous, so silence closes neither the WAV take nor the ASR session:

- intake opens `/v1/tools/asr` and begins without waiting for speech;
- two 30 ms capture frames are sent as one 60 ms binary message;
- each `text` snapshot replaces the current sentence on the open line;
- each `finish_text` is written as a line at once, including across quiet gaps;
- closing drains the tail and sends one `{"event":"finish_audio"}`, which
  settles any draft that never settled; `finish` closes the take.

There is no client-side periodic commit. The WAV split every four seconds is
storage only and does not reopen the WebSocket. A paused meeting closes its wire
and keeps its folder; no audio is uploaded until resume, which opens a fresh
session. A session that never began ends as an empty utterance rather than
sending `finish_audio`.

A finished WAV can also be transcribed through `knot_asr_open_file`; that is
intake's closed-take path, not the live meeting line.

## 5. Start, pause and end

Entering the meeting page resumes a paused meeting named by the state file; a
fresh page is idle. A short is the ear: on an idle or paused page it opens
(starts or resumes), on an open one it closes (pauses). B short is the page's
own pause and resume. B long ends a meeting, but only when it is not recording -
a meeting still on must be paused first, so a stray hold never deletes the
room's words. Ending closes the folder, asks the model once for a one-screen
summary, and then removes the folder. The ended meeting gets a page of its own -
a title, the summary, and a hint naming A or B long as the gestures that start
the next meeting, once the summary has landed. While the summary is still being
written a start is refused, so the page is not cleared under it. Leaving the
page pauses, never ends.

- entering the page resumes a paused meeting; a fresh page is idle;
- A short opens the ear: an idle page starts, a paused one resumes, and an open
  meeting pauses. A never ends the meeting;
- B short pauses an open meeting and resumes a paused one; an idle page has
  nothing for it (A short opens it);
- B long ends the meeting and leaves the ended page, which shows the summary
  (`WRITING` while it is owed, `SUMMARY` once it lands) and then removes the
  folder - but only from the idle/paused state, never while recording;
- on the ended page A short or B long starts the next meeting once the summary
  has landed; while it is still being written both are refused;
- leaving the page pauses it;
- a cable `meeting_off` ends the folder, recording or paused.

| Face | Request |
| --- | --- |
| A short, idle or paused meeting page | start or resume (`knot_app_meeting_start`) |
| A short, open meeting | pause (`knot_meeting_pause`) |
| A short, ended page, summary writing | refused, page left alone |
| A short, ended page, summary landed | start the next meeting (`knot_app_meeting_start`) |
| B short, open meeting | pause (`knot_meeting_pause`) |
| B short, paused meeting page | resume (`knot_app_meeting_start`) |
| B short, idle meeting page | nothing (A short opens it) |
| B short, ended page | nothing |
| B long, open meeting | nothing (pause first) |
| B long, paused meeting page | end and summarize (`knot_app_meeting_stop`) |
| B long, ended page, summary landed | start the next meeting (`knot_app_meeting_start`) |
| B long, ended page, summary writing | refused, page left alone |
| page control | `POST /api/meeting` with `start`, `stop` or `toggle` |
| page switch | `/api/app`, or leaving the page, pauses it |
| Knot Link | `meeting` frame with `on`, `off`, `toggle` or `status` |

While stop waits for the final words, link status reads `, closing`; while start
has not been entered it reads `, starting`.

## 6. What it is not

- **Not a memory.** The minutes are what was said; a meeting writes no clue, no
  index and no searchable summary. What the model writes at the end is shown on
  the page for the person in the room, then the folder is removed.
- **Not speaker separation.** Nothing identifies voices on a line.

## 7. Files

| File | What it is |
| --- | --- |
| `meeting.c` | folder, state file, line, poll, and the end-of-meeting summary |
| `none.c` | the absent backend a speech-off build links |
| `../../include/knot/meeting.h` | public meeting contract |
| `../tools/voicetool.c` | `meeting_on`, `meeting_off`, `meeting` |
| `../app/app.c` | page start/stop and shared toggle |
| `../../src/wire/session.c` | the `meeting` frame |
| `../../../boards/k10/main/web.c` | `POST /api/meeting` |
| `../asr/asr.c` | continuous binary-PCM session |
| `../voice/intake.c` | starts the session and ends it at stop |
| `../../tests/meeting_test.c` | folder, line and state without a microphone |
| `../../tests/meeting_voice_test.c` | continuous capture, quiet gaps and close |
| `../../tests/meeting_summary_test.c` | the end-of-meeting summary and folder removal |
