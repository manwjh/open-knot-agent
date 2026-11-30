/* L0: what the panel keeps of an answer that was thrown away.
 *
 * A `delta` is provisional: the turn that streamed it may still decide the words
 * are not its answer - a first step that called no tool is asked again, a socket
 * that dies mid-sentence is retried with the same words. The panel is a reader of
 * that stream like any host, so it has to be able to go back to where the
 * fragments began; without that, one question is two answers on the glass.
 *
 * The window is driven directly: no task, no panel, no clock. `knot_view_count`
 * and `knot_view_line` are what the `view` row makes of it, so they are also what
 * a person would read. */

#include "view/key.h"
#include "view/face.h"

#include "canvas/board.h"
#include "knot/display.h"

#include "host.h"
#include "knot/vision.h"

#include "voice/chat.h"

#include "text/text.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static bool newest_is(const char *text)
{
    const char *line = knot_view_count() ? knot_view_line(0, NULL) : NULL;

    return line && strcmp(line, text) == 0;
}

static bool line_has(const char *fragment)
{
    for (size_t i = 0; i < knot_view_count(); i++) {
        const char *line = knot_view_line(i, NULL);

        if (line && strstr(line, fragment))
            return true;
    }
    return false;
}

/* The fragments of a discarded step go, and the question they followed stays:
 * the person asked once and is owed one answer. */
static void a_drop_takes_back_what_was_streamed(void)
{
    knot_view_input("记住三件事", strlen("记住三件事"));
    size_t before = knot_view_count();

    knot_view_frame("delta", "好", strlen("好"));
    probe("view: a fragment is a row of its own",
          knot_view_count() == before + 1 && newest_is("好"));

    knot_view_frame("drop", "", 0);
    probe("view: a drop leaves the rows it found",
          knot_view_count() == before);
    probe("view: a drop leaves the question as the newest row",
          newest_is("> 记住三件事"));
}

/* Fragment by fragment, one row: the drop takes that row and nothing else. */
static void a_drop_takes_back_a_whole_paragraph(void)
{
    knot_view_input("问", strlen("问"));
    size_t before = knot_view_count();

    knot_view_frame("delta", "白", strlen("白"));
    knot_view_frame("delta", "鹭", strlen("鹭"));
    knot_view_frame("delta", "-3", strlen("-3"));
    probe("view: fragments of one answer share a row",
          knot_view_count() == before + 1);

    knot_view_frame("drop", "", 0);
    probe("view: a drop takes the paragraph too",
          knot_view_count() == before);
}

/* The answer that survives is written once. A `say` after a live stream does not
 * repeat it, and a `say` after a drop does: the words on the glass are the words
 * the turn committed, and they are there once. */
static void a_say_after_a_drop_is_the_answer(void)
{
    knot_view_input("q", 1);
    size_t before = knot_view_count();

    knot_view_frame("delta", "not the answer", strlen("not the answer"));
    knot_view_frame("drop", "", 0);
    knot_view_frame("say", "好", strlen("好"));

    probe("view: the committed answer is on the glass once",
          knot_view_count() == before + 1 && newest_is("好"));
}

static void a_say_after_a_live_stream_does_not_repeat_it(void)
{
    knot_view_input("q", 1);
    size_t before = knot_view_count();

    knot_view_frame("delta", "好", strlen("好"));
    knot_view_frame("say", "好", strlen("好"));

    probe("view: a streamed answer is not written twice",
          knot_view_count() == before + 1 && newest_is("好"));
}

/* A streamed answer is provisional and the glass says so in ink. The closing
 * `say` is what makes it the answer: every row the stream opened takes the
 * ordinary answer's ink, not just the last one. */
static void a_stream_is_dim_until_it_settles(void)
{
    uint8_t ink = 0;

    knot_view_input("问", strlen("问"));
    knot_view_frame("delta", "答", strlen("答"));
    (void)knot_view_line(0, &ink);
    probe("view: a streaming answer is dim", ink == INK_DIM);

    knot_view_frame("say", "答", strlen("答"));
    (void)knot_view_line(0, &ink);
    probe("view: a settled answer is text", ink == INK_TEXT);

    /* A stream that opens more rows than one frame holds: the turn commits the
     * same sentence whole, and every row the answer takes is the answer's ink
     * rather than the fragments' count. */
    static char long_answer[40 * 3 + 1];

    long_answer[0] = '\0';
    for (unsigned i = 0; i < 40u; i++)
        strcat(long_answer, "好");

    knot_view_input("长问", strlen("长问"));
    size_t before = knot_view_count();

    for (unsigned i = 0; i < 40u; i++)
        knot_view_frame("delta", "好", strlen("好"));

    size_t rows = knot_view_count() - before;

    knot_view_frame("say", long_answer, strlen(long_answer));

    bool all = rows > 0;
    for (size_t i = 0; i < rows; i++) {
        uint8_t one = 0;

        (void)knot_view_line(i, &one);
        if (one != INK_TEXT)
            all = false;
    }
    probe("view: every row a stream opened settles", all);
}

/* The turn's process is not a row: a note takes the body's first line while it
 * is current, and the conversation keeps every row it had. The first token of
 * the answer, the closing answer, the failure's own row and the next question
 * each clear it. */
static void a_note_is_not_a_row(void)
{
    knot_view_input("问", strlen("问"));
    size_t before = knot_view_count();

    knot_view_note("waiting...");
    probe("view: a note does not take a row", knot_view_count() == before);
    probe("view: the note is the board's line",
          view_note_line() && strcmp(view_note_line(), "waiting...") == 0);

    knot_view_frame("delta", "答", strlen("答"));
    probe("view: the first token clears the note", view_note_line() == NULL);

    knot_view_note("retrying");
    knot_view_frame("say", "答", strlen("答"));
    probe("view: the closing answer clears the note", view_note_line() == NULL);

    knot_view_note("failed");
    knot_view_frame("err", "offline", strlen("offline"));
    probe("view: the failure's own row clears the note",
          view_note_line() == NULL);
}

/* A cable refusal arrives as `err` too, and its text is not a failure kind.
 * Drawing it would fill the glass with "this turn didn't finish" every time a
 * call lands while a turn is already running. A named failure is one row, and
 * the fragment it interrupted is not left up as the answer. */
static void a_cable_refusal_is_not_a_turn(void)
{
    size_t before = knot_view_count();

    knot_view_frame("err", "voice: busy", strlen("voice: busy"));
    knot_view_frame("err", "cancelled", strlen("cancelled"));
    knot_view_frame("err", "busy", strlen("busy"));
    knot_view_frame("err", "empty question", strlen("empty question"));
    probe("view: a cable refusal takes no row", knot_view_count() == before);

    knot_view_frame("delta", "半", strlen("半"));
    knot_view_frame("err", "busy", strlen("busy"));
    knot_view_frame("err", "empty question", strlen("empty question"));
    probe("view: a refusal leaves the answer in place",
          newest_is("半"));

    knot_view_input("问", strlen("问"));
    before = knot_view_count();
    knot_view_frame("delta", "在", strlen("在"));
    knot_view_frame("err", "stall the peer stopped",
                    strlen("stall the peer stopped"));
    probe("view: a failed turn drops the fragment",
          !line_has("在") && line_has("The server didn't answer") &&
          knot_view_count() > before && knot_view_count() <= before + 2);

    before = knot_view_count();
    knot_view_frame("err", "internal the prompt was refused",
                    strlen("internal the prompt was refused"));
    probe("view: a named internal failure is one row",
          line_has("Something went wrong") &&
          knot_view_count() > before && knot_view_count() <= before + 2);

    before = knot_view_count();
    knot_view_frame("err", "busy the endpoint asked the board to wait",
                    strlen("busy the endpoint asked the board to wait"));
    probe("view: a rate limit is one row",
          line_has("Too many requests") &&
          knot_view_count() > before && knot_view_count() <= before + 2);
}

/* The sentence being recognised is the gray note, not a line of the
 * conversation. A later snapshot replaces it, and the question takes it down. */
static void a_heard_draft_is_the_gray_note(void)
{
    size_t before = knot_view_count();

    knot_view_hear("今天", strlen("今天"));
    probe("view: a draft is the gray note",
          view_note_line() && strcmp(view_note_line(), "今天") == 0 &&
          !view_note_strong() && view_note_live());
    probe("view: a draft takes no row", knot_view_count() == before);

    knot_view_hear("今天天气", strlen("今天天气"));
    probe("view: the next draft replaces the note",
          view_note_line() && strcmp(view_note_line(), "今天天气") == 0);

    knot_view_input("今天天气", strlen("今天天气"));
    probe("view: the question takes the draft down", view_note_line() == NULL);
}

/* Two exchanges are two turns: a blank row opens the next question, and the
 * first question of a session needs none. */
static void a_question_opens_a_new_turn(void)
{
    knot_view_input("第一问", strlen("第一问"));
    knot_view_frame("say", "第一答", strlen("第一答"));

    size_t before = knot_view_count();
    knot_view_input("第二问", strlen("第二问"));

    probe("view: the next question opens with a blank row",
          knot_view_count() == before + 2 &&
          knot_view_line(1, NULL) && knot_view_line(1, NULL)[0] == '\0');
    probe("view: the question follows the gap", newest_is("> 第二问"));
}

/* A photograph is a row of the conversation: the ring holds where it is, and
 * the accessor hands the pixels to the face that draws it. A picture whose pool
 * slot is gone still reads as its path rather than as a wrong photograph. */
static void a_photograph_joins_the_conversation(void)
{
    static uint16_t px[8 * 8];
    knot_view_row_t row;

    for (int i = 0; i < 8 * 8; i++)
        px[i] = (uint16_t)(i * 17u);

    size_t before = knot_view_count();

    probe("view: a picture joins the conversation",
          knot_view_photo("photos/1763292312-1.jpg", px, 8, 8) == 0 &&
          knot_view_count() == before + 1);

    probe("view: it is the newest row, drawn as a picture",
          knot_view_item(0, &row) && row.kind == 1 && row.rgb != NULL &&
          row.id > 0 && row.w > 0 && row.h > 0);

    probe("view: the row carries its path",
          knot_view_item(0, &row) &&
          strcmp(row.text, "photos/1763292312-1.jpg") == 0);

    /* The newest picture is also the reference the loop reads to write the raw
     * copy beside the JPEG. */
    int id = 0, w = 0, h = 0;

    probe("view: the newest picture is the reference",
          knot_view_photo_pinned(&id, &w, &h) && id > 0 && w > 0 && h > 0);

    /* A later question leaves the picture in the history - it scrolls like any
     * row - and clears only the reference. */
    knot_view_input("下一个问题", strlen("下一个问题"));
    probe("view: the picture row stays in the conversation",
          knot_view_count() == before + 3);
    probe("view: a question clears the reference",
          !knot_view_photo_pinned(NULL, NULL, NULL));
}

/* A double press is two click pairs, not one press held through both: the photo
 * is confirmed on the second release, and the first click is spent by it. */
static void a_double_press_asks_for_a_photo(void)
{
    knot_view_keys(KNOT_KEY_CHAT, KNOT_KEY_CHAT);
    knot_view_keys(0, 0);
    knot_host_clock_advance(50);
    knot_view_keys(KNOT_KEY_CHAT, KNOT_KEY_CHAT);
    knot_view_keys(0, 0);

    probe("view: a second press inside the window is a photo",
          knot_vision_photo_pending());
    probe("view: a double press is not a chat toggle", !knot_chat_on());

    knot_host_clock_advance(350);
    knot_view_keys(0, 0);

    probe("view: a double press leaves no single behind", !knot_chat_on());

    knot_vision_photo_poll();
    probe("view: the ask is taken or refused, and not left waiting",
          !knot_vision_photo_pending());
}

/* The recognizer on its own, with a clock the test owns: the view's 20 ms task
 * is too coarse to prove a window of 300 ms at the edges. */
static void keys_confirm_each_gesture_once(void)
{
    static const knot_key_profile_t prof = { .long_ms = 800u, .double_ms = 300u };
    knot_key_state_t st = { 0 };
    knot_key_event_t ev;

    probe("keys: a press is held",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 0, 7, &ev));
    probe("keys: the release opens the window",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 100, 7, &ev));
    probe("keys: inside the window is no click",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 399, 7, &ev));
    probe("keys: the window closes into a click",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 401, 7, &ev) &&
              ev.gesture == KNOT_KEY_CLICK && ev.at == 401 && ev.epoch == 7);

    knot_key_reset(&st);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 0, 7, &ev);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 100, 7, &ev);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 200, 7, &ev);
    probe("keys: the second release is the double",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 250, 7, &ev) &&
              ev.gesture == KNOT_KEY_DOUBLE && ev.at == 250);

    knot_key_reset(&st);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 0, 7, &ev);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 100, 7, &ev);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 200, 7, &ev);
    probe("keys: a held second press is no double yet",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 999, 7, &ev));
    probe("keys: it becomes the long",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 1000, 7, &ev) &&
              ev.gesture == KNOT_KEY_LONG);
    probe("keys: the release of that long is spent",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 1100, 7, &ev));

    knot_key_reset(&st);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 0, 7, &ev);
    probe("keys: a hold is no click yet",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 799, 7, &ev));
    probe("keys: the threshold is the long",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 800, 7, &ev) &&
              ev.gesture == KNOT_KEY_LONG);
    probe("keys: the release of a long is spent",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 900, 7, &ev));

    /* A press that arrives after the window belongs to the next gesture; the
     * click it follows is still one event. */
    knot_key_reset(&st);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 0, 7, &ev);
    (void)knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 100, 7, &ev);
    probe("keys: the late press confirms the click first",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 500, 7, &ev) &&
              ev.gesture == KNOT_KEY_CLICK);
    probe("keys: the press is recorded on the next sample",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, true, 520, 7, &ev));
    probe("keys: its release starts its own window",
          !knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 560, 7, &ev));
    probe("keys: and it becomes its own click",
          knot_key_sample(&st, &prof, KNOT_KEY_CHAT, false, 900, 7, &ev) &&
              ev.gesture == KNOT_KEY_CLICK);
}

/* The picture is scaled to the body it is a row of. The first cut used the
 * pixel y the body starts at as if it were the body's height, and a 320x204
 * frame became eight pixels tall; this is the arithmetic that caught it. */
static void a_photograph_is_scaled_to_the_body(void)
{
    static uint16_t px[320 * 204];

    for (size_t i = 0; i < sizeof px / sizeof px[0]; i++)
        px[i] = (uint16_t)(i * 13u);

    knot_host_display_attach(true);
    probe("view: the host panel starts for the picture",
          knot_view_start(NULL) == 0);
    probe("view: the terminal takes the panel",
          knot_view_face_set("tui") == 0);
    knot_view_present();

    probe("view: a full frame is inserted",
          knot_view_photo("photos/scaled.jpg", px, 320, 204) == 0);

    int id = 0, pw = 0, ph = 0;

    probe("view: the pin carries the picture",
          knot_view_photo_pinned(&id, &pw, &ph));
    probe("view: the picture is scaled to the body, not to a corner",
          ph >= 80 && ph <= SCREEN_PANEL_SHORT);
}

static bool glass_has(const char *fragment)
{
    char row[160];

    for (int i = 0; i < 40; i++) {
        if (knot_view_row(row, sizeof row, i) < 0)
            break;
        if (strstr(row, fragment))
            return true;
    }
    return false;
}

/* The draft is a strip on the picture, not a shape and not a row of the
 * conversation. When the draft goes, the strip goes with it. */
static void a_draft_sits_on_the_picture(void)
{
    char why[96];
    char before[240];
    char after[240];
    size_t lines;

    knot_host_display_attach(true);
    probe("view: the panel is up for the draft", knot_view_start(NULL) == 0);
    probe("view: the conversation is the face", knot_view_face_set("tui") == 0);
    knot_view_present();

    probe("view: the picture comes forward",
          knot_view_canvas_front(why, sizeof why) == 0);
    probe("view: a circle is the picture",
          knot_canvas_board_script("clear; paper w; circle 500,420 180 r", 0,
                                   NULL, why, sizeof why) >= 0);
    knot_canvas_board_stat(0, 0, before, sizeof before);
    knot_view_present();

    lines = knot_view_count();
    knot_view_hear("正在说", strlen("正在说"));
    knot_view_present();
    probe("view: the draft is on the picture", glass_has("正在说"));
    probe("view: the draft is not a line of the conversation",
          knot_view_count() == lines);
    knot_canvas_board_stat(0, 0, after, sizeof after);
    probe("view: the draft is not a shape",
          strstr(before, "1 circle") && strstr(after, "1 circle") &&
          strstr(after, "1 shapes"));

    knot_view_note("waiting");
    knot_view_present();
    probe("view: a wait is not the draft", !glass_has("waiting"));

    knot_view_hear("正在说", strlen("正在说"));
    knot_view_present();
    knot_view_hear(NULL, 0);
    knot_view_present();
    probe("view: the draft leaves the picture", !glass_has("正在说"));
    knot_canvas_board_stat(0, 0, after, sizeof after);
    probe("view: the circle is still the picture",
          strstr(after, "1 circle") != NULL && strstr(after, "1 shapes") != NULL);
}

/* The first row on the glass that holds `fragment`, or -1 when none does. */
static int row_with(const char *fragment)
{
    char row[160];

    for (int i = 0; i < 40; i++) {
        if (knot_view_row(row, sizeof row, i) < 0)
            break;
        if (strstr(row, fragment))
            return i;
    }
    return -1;
}

/* The canvas page's committed question is the line the draft used, frozen solid
 * once the sentence is confirmed. It survives the answer - the picture is the
 * answer, so the words stay for the person to check the drawing against - and
 * it clears on demand. */
static void a_held_question_stays_on_the_picture(void)
{
    char why[96];

    knot_host_display_attach(true);
    probe("view: the panel is up for the held question", knot_view_start(NULL) == 0);
    probe("view: the conversation is the face", knot_view_face_set("tui") == 0);
    knot_view_present();

    probe("view: the picture comes forward",
          knot_view_canvas_front(why, sizeof why) == 0);
    probe("view: a circle is the picture",
          knot_canvas_board_script("clear; paper w; circle 500,420 180 r", 0,
                                   NULL, why, sizeof why) >= 0);

    knot_view_canvas_question("画一个小猫", strlen("画一个小猫"));
    knot_view_present();
    probe("view: the held question is on the picture", glass_has("画一个小猫"));

    /* Frozen is solid, where the draft still being heard is gray. */
    {
        const int r = row_with("画一个小猫");

        probe("view: the held question is solid",
              r >= 0 && knot_view_cell_ink(r, 0) == INK_TEXT);
    }

    /* The picture is the answer, so the instruction stays while it streams. */
    knot_view_frame("delta", "答", strlen("答"));
    knot_view_present();
    probe("view: the answer does not take the held question down",
          glass_has("画一个小猫"));

    knot_view_canvas_question(NULL, 0);
    knot_view_present();
    probe("view: clearing the held question leaves the picture",
          !glass_has("画一个小猫"));

    knot_host_display_attach(false);
}

/* The sentence the speaker reads is painted apart from the detail the eye
 * gets, so the glass shows the split the room hears. The frame carries the
 * answer with its tag already stripped; the run is the one fact the writer
 * tells the face just before it, and an answer with no tag marks nothing. */
static void the_spoken_sentence_wears_its_own_ink(void)
{
    static const char raw[] = "<say>三点二十。</say>还有两件事：四点评审，六点健身。";
    char buf[96];
    size_t at = 0, n = 0;
    int row, plain;

    knot_host_display_attach(true);
    probe("view: the panel is up for the answer", knot_view_start(NULL) == 0);
    probe("view: the conversation is the face", knot_view_face_set("tui") == 0);
    knot_view_present();

    strcpy(buf, raw);
    size_t len = knot_text_say_strip_marked(buf, strlen(buf), &at, &n);

    probe("view: the strip finds the spoken run", len > 0 && n > 0 && at == 0);

    knot_view_input("现在几点？", strlen("现在几点？"));
    knot_view_say_mark(at, n);
    knot_view_frame("say", buf, len);
    knot_view_present();

    row = row_with("三点二十");

    /* The strip stands one newline where the say ends, so the spoken sentence
     * has a row of its own and the detail starts on the next one: the run's
     * own row is accent where the words are and paper where they stop. */
    probe("view: the answer is on the glass", row >= 0);
    probe("view: the tag itself never reaches the glass", !glass_has("<say>"));
    probe("view: the spoken run wears the speaking ink",
          row >= 0 && knot_view_cell_ink(row, 0) == INK_ACCENT);
    probe("view: the run stops where the sentence does",
          row >= 0 && knot_view_cell_ink(row, 10) == INK_PAPER);
    probe("view: the detail keeps the answer's ink",
          row >= 0 && knot_view_cell_ink(row + 1, 0) == INK_TEXT);

    knot_view_input("还有呢？", strlen("还有呢？"));
    knot_view_say_mark(0, 0);
    knot_view_frame("say", "没有标签。", strlen("没有标签。"));
    knot_view_present();

    plain = row_with("没有标签");

    probe("view: an answer with no tag paints nothing apart",
          plain >= 0 && knot_view_cell_ink(plain, 0) == INK_TEXT);
}

/* The USB card is the drive's three-state face. On the host there is no drive,
 * so the card's two later states are reached by attaching the backend's facts -
 * a host has enumerated the drive, and A or B has asked to leave - rather than
 * by a real cable. All three must enter and draw: naming itself, then the
 * waiting, connected, or ejecting card. */
static void the_usb_card_draws_each_state(void)
{
    knot_host_display_attach(true);
    probe("view: the panel is up for the usb card", knot_view_start(NULL) == 0);
    probe("view: the usb card is the face", knot_view_face_set("usb") == 0);
    knot_view_present();

    probe("view: the usb card names itself", glass_has("USB DRIVE"));
    probe("view: the usb card is waiting", glass_has("Waiting for a PC"));
    probe("view: the usb card says how to leave", glass_has("Press A/B"));

    knot_host_usb_attach(true, false);
    knot_view_present();
    probe("view: the connected card says so", glass_has("Connected"));
    probe("view: the connected card offers files", glass_has("Ready for files"));

    knot_host_usb_attach(true, true);
    knot_view_present();
    probe("view: the ejecting card says so", glass_has("Ejecting"));
    probe("view: the ejecting card holds the cable", glass_has("Keep the cable in"));

    knot_host_usb_attach(false, false);
}

int main(void)
{
    a_drop_takes_back_what_was_streamed();
    a_drop_takes_back_a_whole_paragraph();
    a_say_after_a_drop_is_the_answer();
    a_say_after_a_live_stream_does_not_repeat_it();
    a_stream_is_dim_until_it_settles();
    a_note_is_not_a_row();
    a_cable_refusal_is_not_a_turn();
    a_heard_draft_is_the_gray_note();
    a_question_opens_a_new_turn();
    a_double_press_asks_for_a_photo();
    keys_confirm_each_gesture_once();
    a_photograph_joins_the_conversation();
    a_photograph_is_scaled_to_the_body();
    a_draft_sits_on_the_picture();
    a_held_question_stays_on_the_picture();
    the_spoken_sentence_wears_its_own_ink();
    the_usb_card_draws_each_state();

    if (g_failures) {
        fprintf(stderr, "view: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("view: %u checks passed\n", g_checks);
    return 0;
}
