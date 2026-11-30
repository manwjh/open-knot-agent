#include "app_def.h"

#include "knot/app.h"

#include "canvas/board.h"

#include "knot/config.h"
#include "knot/log.h"
#include "knot/time.h"
#include "knot/view.h"

#include <stdio.h>
#include <string.h>

/* The glass a person named, decided from the sentence itself.
 *
 * A tool call is how a model draws or reads. It is not how the glass changes:
 * a model that answers "already there" without a call leaves the panel where
 * it was. The words move it here, before a turn exists. The pages are the
 * conversation, translate, meeting, the agenda's clock, and the whiteboard -
 * `canvas` - as its own app, not a layer of the conversation. A drawing the
 * words do not name stays a question, so the canvas's own turn may still draw
 * on the page that is already up. */

static bool contains(const char *s, const char *needle)
{
    return needle[0] != '\0' && strstr(s, needle) != NULL;
}

/* The recognizer closes a Chinese sentence with a full stop of its own, and
 * puts its own comma between two clauses. Neither mark is a word: left in
 * place, an utterance that is only "clear the canvas" stops being only that,
 * becomes a question, and the turn closes the live socket. */
static size_t mark_len(const unsigned char *s, size_t left)
{
    static const unsigned char marks[][3] = {
        { 0xE3, 0x80, 0x82 }, /* ideographic full stop */
        { 0xE3, 0x80, 0x81 }, /* ideographic comma */
        { 0xE3, 0x80, 0x80 }, /* ideographic space */
        { 0xEF, 0xBC, 0x8C }, /* fullwidth comma */
        { 0xEF, 0xBC, 0x8E }, /* fullwidth full stop */
        { 0xEF, 0xBC, 0x81 }, /* fullwidth exclamation mark */
        { 0xEF, 0xBC, 0x9F }, /* fullwidth question mark */
        { 0xEF, 0xBC, 0x9B }, /* fullwidth semicolon */
        { 0xEF, 0xBC, 0x9A }, /* fullwidth colon */
        { 0xE2, 0x80, 0xA6 }, /* … */
        { 0xE2, 0x80, 0x94 }, /* — */
    };

    if (left == 0)
        return 0;
    if (s[0] == '.' || s[0] == ',' || s[0] == '!' || s[0] == '?' ||
        s[0] == ';' || s[0] == ':' || s[0] == '\'' || s[0] == '"' ||
        s[0] == '(' || s[0] == ')' || s[0] == '[' || s[0] == ']' ||
        s[0] == '~')
        return 1;
    if (left < 3)
        return 0;
    for (size_t i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        if (memcmp(s, marks[i], 3) == 0)
            return 3;
    }
    return 0;
}

static void fold(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n = 0;

    if (cap == 0)
        return;

    for (size_t i = 0; i < len && n + 1 < cap; ) {
        const unsigned char *s = (const unsigned char *)src + i;
        size_t skip = mark_len(s, len - i);
        unsigned char c;

        if (skip) {
            i += skip;
            continue;
        }
        c = s[0];
        i++;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c - 'A' + 'a');
        dst[n++] = (char)c;
    }
    dst[n] = '\0';
}

size_t knot_page_span(const char *text, size_t len)
{
    size_t n = 0;

    if (!text || len == 0)
        return 0;

    for (size_t i = 0; i < len; ) {
        const unsigned char *s = (const unsigned char *)text + i;
        size_t skip = mark_len(s, len - i);
        size_t w;

        if (skip) {
            i += skip;
            continue;
        }
        if (s[0] == ' ' || s[0] == '\t' || s[0] == '\n' || s[0] == '\r') {
            i++;
            continue;
        }
        w = 1;
        if (s[0] >= 0x80u) {
            if ((s[0] & 0xE0u) == 0xC0u)
                w = 2;
            else if ((s[0] & 0xF0u) == 0xE0u)
                w = 3;
            else if ((s[0] & 0xF8u) == 0xF0u)
                w = 4;
        }
        if (i + w > len)
            w = 1;
        i += w;
        n++;
    }
    return n;
}

static void cut_all(char *s, const char *token)
{
    size_t n = strlen(token);
    char *p;

    if (n == 0)
        return;

    while ((p = strstr(s, token)) != NULL)
        memmove(p, p + n, strlen(p + n) + 1);
}

/* A stroke, not the name of the layer. The perfective particle the recognizer
 * inserts after the verb does not make a different verb, and the two words that
 * name the layer contain the verb - the part inside them is not a stroke. */
static bool drawing(const char *s)
{
    const char *p = s;

    if (contains(s, "draw"))
        return true;

    while (p && (p = strstr(p, "画")) != NULL) {
        if (strncmp(p, "画板", strlen("画板")) != 0 &&
            strncmp(p, "画面", strlen("画面")) != 0)
            return true;
        p += strlen("画");
    }
    return false;
}

static bool only_that_page(const char *folded, const char *const *also, size_t nalso);

/* The sentence was the stroke and nothing else: the verb with a particle, or
 * the verb with "once". A shape is handled before this is asked. What remains -
 * the verb plus an object - is still a question. */
static bool only_a_stroke(const char *s)
{
    static const char *const verbs[] = {
        "帮我画", "给我画", "我要画", "我想画", "请画",
        "画一下", "画一个", "画了个", "画了一个", "画出", "画上",
        "画个", "画画", "画了", "画过", "画",
        "一下", "一个", "了", "过", "吧", "啊", "呢",
        "draw",
    };

    return only_that_page(s, verbs, sizeof verbs / sizeof verbs[0]);
}

/* The sentence was one shape and nothing else: the verb, a shape and optionally
 * a colour. `compile_picture` places a single shape, so a sentence that names
 * more than that - a second shape joined by "and", or a request after the
 * stroke - is not a picture the board can place by itself: it is a question for
 * the canvas app. The connecting words that signal the extra content are
 * deliberately left out of the list, so they are what send the sentence on. */
static bool only_a_picture(const char *s)
{
    static const char *const words[] = {
        /* The verbs of drawing. */
        "帮我画", "给我画", "我要画", "我想画", "请画",
        "画一下", "画一个", "画了个", "画了一个", "画出", "画上",
        "画个", "画画", "画了", "画过", "画",
        /* The shapes `compile_picture` can place, long words first. */
        "正方形", "长方形", "圆圈", "方块", "圆形", "条形", "柱状",
        "圆", "圈", "方", "框", "条", "线",
        /* The colours, long words first. */
        "红色", "绿色", "蓝色", "黄色", "橙色", "青色", "紫色", "黑色", "白色",
        "红", "绿", "蓝", "黄", "橙", "青", "紫", "黑", "白",
        /* Size, measure and the trailing particles. */
        "大", "小", "一个", "一条", "一张", "个", "条", "张", "块",
        "在", "上", "下", "里", "中", "的",
        "一下", "了", "过", "吧", "啊", "呢",
        /* The English words, and the article `a` last: a single letter would
         * otherwise eat the `a` inside `draw`, `bar` or `small` before those
         * words had their own cut. */
        "draw",
        "circle", "bar", "box",
        "green", "blue", "yellow", "orange", "cyan", "purple", "black", "white",
        "red",
        "big", "small",
        "a",
    };

    return only_that_page(s, words, sizeof words / sizeof words[0]);
}

/* The first colour the sentence names, as the script's one-letter name.
 * Black when it names none: a white board still shows the shape. */
static char picture_colour(const char *s)
{
    struct {
        const char *word;
        char name;
    } cols[] = {
        { "红色", 'r' }, { "红", 'r' }, { "绿色", 'g' }, { "绿", 'g' },
        { "蓝色", 'b' }, { "蓝", 'b' }, { "黄色", 'y' }, { "黄", 'y' },
        { "橙色", 'o' }, { "橙", 'o' }, { "青色", 'c' }, { "青", 'c' },
        { "紫色", 'p' }, { "紫", 'p' }, { "黑色", 'k' }, { "黑", 'k' },
        { "白色", 'w' }, { "白", 'w' },
        { "red", 'r' }, { "green", 'g' }, { "blue", 'b' },
        { "yellow", 'y' }, { "orange", 'o' }, { "cyan", 'c' },
        { "purple", 'p' }, { "black", 'k' }, { "white", 'w' },
    };
    const char *at = NULL;
    char name = 'k';
    size_t len = 0;

    for (size_t i = 0; i < sizeof cols / sizeof cols[0]; i++) {
        const char *p = strstr(s, cols[i].word);
        size_t n = strlen(cols[i].word);

        if (!p)
            continue;
        if (!at || p < at || (p == at && n > len)) {
            at = p;
            name = cols[i].name;
            len = n;
        }
    }
    return name;
}

/* A circle, a box or a bar, written as one script. The colour is one letter
 * the board already draws with. -1 when the shape or the colour is not. */
static int place(const char *shape, char colour, bool big, bool small,
                 char *script, size_t cap)
{
    if (!shape || !script || cap == 0)
        return -1;
    if (colour == '\0' || strchr("rgbyocpkw", colour) == NULL)
        return -1;

    if (strcmp(shape, "circle") == 0) {
        const int r = big ? 240 : small ? 100 : 180;

        snprintf(script, cap, "clear; paper w; circle 500,420 %d %c", r, colour);
    } else if (strcmp(shape, "bar") == 0) {
        const int y0 = big ? 340 : small ? 450 : 400;
        const int y1 = big ? 620 : small ? 530 : 580;

        snprintf(script, cap, "clear; paper w; rect 80,%d 920,%d %c", y0, y1, colour);
    } else if (strcmp(shape, "box") == 0) {
        const int m = big ? 60 : small ? 300 : 160;

        snprintf(script, cap, "clear; paper w; rect %d,%d %d,%d %c",
                 m, m, 1000 - m, 1000 - m, colour);
    } else {
        return -1;
    }
    return 0;
}

int knot_page_picture(const char *shape, char colour, bool big, bool small,
                      char *script, size_t cap)
{
    return place(shape, colour, big, small, script, cap);
}

/* A circle, a box or a bar, written as one script. -1 when the sentence asks
 * for a picture this board does not know how to place by itself. */
static int compile_picture(const char *s, char *script, size_t cap)
{
    const char colour = picture_colour(s);
    const bool big = contains(s, "大") || contains(s, "big");
    const bool small = contains(s, "小") || contains(s, "small");
    const char *shape = NULL;

    if (contains(s, "圆") || contains(s, "圈") || contains(s, "circle"))
        shape = "circle";
    else if (contains(s, "条") || contains(s, "线") || contains(s, "bar"))
        shape = "bar";
    else if (contains(s, "方") || contains(s, "框") || contains(s, "box"))
        shape = "box";
    if (!shape)
        return -1;

    return place(shape, colour, big, small, script, cap);
}

static bool only_that_page(const char *folded, const char *const *also, size_t nalso);

/* The page words, in one place. A page is named by any of its words; `name` is
 * what the face or app is actually called. `other_page`, `count_pages` and
 * `only_that_page` all derive from here, so a new page or a new synonym is one
 * edit. A longer word sits before the short word it contains, because
 * `only_that_page` cuts them out in order: the long word for "schedule" must
 * leave before the short word it contains, or the tail is left behind. */
static const struct page_word {
    const char *name;
    const char *const *words;   /* NULL-terminated */
} PAGE_WORDS[] = {
    { "meeting",   (const char *[]){"会议", "meeting", NULL} },
    { "translate", (const char *[]){"翻译", "translate", NULL} },
    { "agenda",    (const char *[]){"日程安排", "日程", "待办", "agenda", NULL} },
    { "clock",     (const char *[]){"时间", "时钟", "clock", NULL} },
    { "tui",       (const char *[]){"对话", "聊天", "tui", NULL} },
};

#define PAGE_WORD_COUNT (sizeof PAGE_WORDS / sizeof PAGE_WORDS[0])

static bool other_page(const char *s)
{
    for (size_t i = 0; i < PAGE_WORD_COUNT; i++) {
        /* The conversation words name the leave's own target, not another
         * page: asking to go back to the conversation is not asking for a
         * page. */
        if (strcmp(PAGE_WORDS[i].name, "tui") == 0)
            continue;
        for (size_t w = 0; PAGE_WORDS[i].words[w]; w++)
            if (contains(s, PAGE_WORDS[i].words[w]))
                return true;
    }
    return false;
}

static bool clear_sentence(const char *s)
{
    static const char *const verbs[] = {
        "清空", "清掉", "擦掉", "擦除", "擦干净",
        "画板", "白板", "画面", "一下", "全部",
    };

    if (other_page(s))
        return false;
    if (!contains(s, "清空") && !contains(s, "清掉") &&
        !contains(s, "擦掉") && !contains(s, "擦除"))
        return false;
    return only_that_page(s, verbs, sizeof verbs / sizeof verbs[0]);
}

/* The leave verbs leave the picture. A sentence that also names meeting or
 * translate is that page's business, not the layer's. */
static bool leave_sentence(const char *s)
{
    static const char *const verbs[] = {
        "退出", "返回", "回去", "回到", "对话", "聊天",
        "画板", "白板", "页面", "模式",
    };

    if (other_page(s))
        return false;
    if (!contains(s, "退出") && !contains(s, "返回") &&
        !contains(s, "回去") && !contains(s, "回到"))
        return false;
    return only_that_page(s, verbs, sizeof verbs / sizeof verbs[0]);
}

static int count_pages(const char *s, const char **mode)
{
    int n = 0;

    *mode = NULL;

    for (size_t i = 0; i < PAGE_WORD_COUNT; i++) {
        for (size_t w = 0; PAGE_WORDS[i].words[w]; w++) {
            if (contains(s, PAGE_WORDS[i].words[w])) {
                n++;
                *mode = PAGE_WORDS[i].name;
                break;
            }
        }
    }
    return n;
}

static bool names_whiteboard(const char *s)
{
    return contains(s, "画板") || contains(s, "白板") ||
           contains(s, "canvas") || contains(s, "whiteboard");
}

/* The canvas app's handover: the sentence with the app words and the verbs that
 * ask for the page taken out. What is left is what the person wants drawn, and
 * it is the one sentence the canvas opens on. Empty means the sentence was the
 * page and nothing else. The verbs are removed whole, so "open the whiteboard
 * and draw a cat" leaves "and draw a cat" - the word that asked for the page
 * is not part of the request it handed over. */
static size_t canvas_input(const char *text, size_t len, char *out, size_t cap)
{
    static const char *const gone[] = {
        "画板", "白板", "canvas", "whiteboard",
        "切换到", "切换", "切到", "换成", "换到", "打开", "进入", "回到", "返回",
        "switchto", "switch", "goto", "open", "page", "mode", "页面", "模式",
    };
    char buf[KNOT_Q_MAX];
    size_t n;
    size_t at;
    size_t used;

    if (!text || len == 0 || !out || cap == 0)
        return 0;

    if (len >= sizeof buf)
        len = sizeof buf - 1u;
    memcpy(buf, text, len);
    buf[len] = '\0';

    for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++)
        cut_all(buf, gone[i]);

    /* Trim the marks and spacing the sentence left in front of the request:
     * "open the whiteboard, draw a cat" becomes ", draw a cat" once the page
     * words go, and the comma is not part of what is to be drawn. */
    n = strlen(buf);
    at = 0;
    while (at < n) {
        size_t skip = mark_len((const unsigned char *)buf + at, n - at);

        if (skip) {
            at += skip;
            continue;
        }
        if (buf[at] == ' ' || buf[at] == '\t' ||
            buf[at] == '\r' || buf[at] == '\n') {
            at++;
            continue;
        }
        break;
    }

    used = n - at;
    if (used >= cap)
        used = cap - 1u;
    if (used > 0)
        memcpy(out, buf + at, used);
    out[used] = '\0';
    return used;
}

static bool hiding_whiteboard(const char *s)
{
    static const char *const marks[] = {
        "关掉画板", "关掉白板", "关闭画板", "关闭白板",
        "收起画板", "收起白板", "退出画板", "退出白板",
    };

    for (size_t i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        if (contains(s, marks[i]))
            return true;
    }
    return false;
}

/* What is left once the page, the verb that asks for it, and the word "mode"
 * are gone. Empty means the sentence was that page and nothing else. A tail
 * such as the minutes of a meeting is a different request and stays one. */
static bool only_that_page(const char *folded, const char *const *also, size_t nalso)
{
    static const char *const gone[] = {
        "切换到", "switchto", "切换", "切到", "换成", "换到",
        "打开", "进入", "回到", "返回", "goto", "open",
        "whiteboard", "canvas",
        "画板", "白板",
        "页面", "模式", "mode", "page", "the", "页",
    };
    char rest[KNOT_Q_MAX];

    snprintf(rest, sizeof rest, "%s", folded);

    for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++)
        cut_all(rest, gone[i]);
    for (size_t i = 0; i < PAGE_WORD_COUNT; i++)
        for (size_t w = 0; PAGE_WORDS[i].words[w]; w++)
            cut_all(rest, PAGE_WORDS[i].words[w]);
    for (size_t i = 0; i < nalso; i++)
        cut_all(rest, also[i]);

    return rest[0] == '\0';
}

bool knot_page_from_words(const char *text, size_t len, const char **mode,
                          bool *only)
{
    char folded[KNOT_Q_MAX];
    const char *named = NULL;
    int n;

    if (mode)
        *mode = NULL;
    if (only)
        *only = false;

    if (!text || len == 0 || !mode || !only)
        return false;

    fold(folded, sizeof folded, text, len);

    /* A picture the words already name is drawn here. One they do not name
     * still brings the layer forward and stays a question. */
    if (drawing(folded)) {
        char script[160];

        /* A single shape the words name outright is drawn right here. A
         * sentence that names more - a second shape, or a request after the
         * stroke - still brings the canvas forward and stays a question. */
        if (compile_picture(folded, script, sizeof script) == 0 &&
            only_a_picture(folded)) {
            *mode = "draw";
            *only = true;
            return true;
        }
        /* The verb with a particle is the board, said out loud. It is not a
         * sentence for the agent to read back as the conversation, which would
         * leave the board. A shape that was not named - the verb plus an object
         * - still asks: on the canvas app, with the sentence as its first
         * question. */
        *mode = "canvas";
        *only = only_a_stroke(folded);
        return true;
    }

    if (clear_sentence(folded)) {
        *mode = "clear";
        *only = true;
        return true;
    }

    if (leave_sentence(folded)) {
        *mode = "away";
        *only = true;
        return true;
    }

    /* Putting the picture away is the layer, and it is the whole sentence or
     * it is some other request that happens to mention the board. */
    if (hiding_whiteboard(folded)) {
        static const char *const verbs[] = {
            "关掉", "关闭", "收起", "退出", "close", "hide",
        };

        if (!only_that_page(folded, verbs, sizeof verbs / sizeof verbs[0]))
            return false;
        *mode = "away";
        *only = true;
        return true;
    }

    if (names_whiteboard(folded) && only_that_page(folded, NULL, 0)) {
        *mode = "canvas";
        *only = true;
        return true;
    }

    n = count_pages(folded, &named);
    if (n != 1 || !named || !only_that_page(folded, NULL, 0))
        return false;

    *mode = named;
    *only = true;
    return true;
}

/* The page switch, with the canvas's handover sentence already taken out of the
 * words. `input` is the rest of the sentence a canvas switch carries; it is
 * ignored for every other mode. */
static int page_act(const char *mode, bool only, const char *script,
                    const char *input, size_t input_len)
{
    if (!mode || mode[0] == '\0')
        return -1;

    /* Leaving the whiteboard is leaving the canvas app: back to the agent. */
    if (strcmp(mode, "away") == 0) {
        if (knot_app_is_canvas())
            (void)knot_app_set("tui");
        knot_view_canvas_hide();
        knot_log(KNOT_LOG_INFO, "page: whiteboard left");
        return 1;
    }

    /* `draw` and `clear` are the canvas's own acts: enter the app and run the
     * script the words already named (or the clear), without a turn. */
    if (strcmp(mode, "clear") == 0 || strcmp(mode, "draw") == 0) {
        char why[96];
        const char *run = "clear; paper w";

        if (strcmp(mode, "draw") == 0) {
            if (!script || script[0] == '\0')
                return -1;
            run = script;
        }

        if (!knot_app_is_canvas()) {
            if (knot_app_set("canvas") != 0) {
                knot_log(KNOT_LOG_WARN, "page: the canvas did not open");
                return -1;
            }
            if (!knot_app_is_canvas())
                return 1;
        }
        if (knot_canvas_board_script(run, knot_time_mono_ms(), NULL, why,
                                     sizeof why) < 0) {
            knot_log(KNOT_LOG_WARN, "page: the picture was refused: %s", why);
            return -1;
        }
        /* The picture changed without a turn, so the held question from the
         * turn before no longer describes it. */
        knot_view_canvas_question(NULL, 0);
        knot_log(KNOT_LOG_INFO, "page: %s, from the words",
                 strcmp(mode, "clear") == 0 ? "cleared" : "picture");
        return 1;
    }

    /* The canvas app, entered with the rest of the sentence as its first
     * question. A bare page carries nothing. A handover the page switch kept is
     * the question the loop opens itself, so the sentence is done here; a
     * `canvas ask` from a reading has no handover and leaves the question to
     * the caller, whose own words are the ones to ask. */
    if (strcmp(mode, "canvas") == 0) {
        int rc = (input && input_len > 0)
                     ? knot_app_set_input("canvas", input, input_len)
                     : knot_app_set("canvas");

        if (rc != 0) {
            knot_log(KNOT_LOG_WARN, "page: the canvas did not open");
            return -1;
        }
        knot_log(KNOT_LOG_INFO, "page: canvas, from the words");
        return (input && input_len > 0) || only ? 1 : 0;
    }

    /* "time" and "clock" name the same single surface the schedule does: the
     * agenda page shows the big clock and the list together, so both words
     * enter the one app. */
    if (strcmp(mode, "clock") == 0) {
        if (knot_app_set("agenda") != 0) {
            knot_log(KNOT_LOG_WARN, "page: the clock did not open");
            return -1;
        }
        knot_log(KNOT_LOG_INFO, "page: clock, from the words");
        return 1;
    }

    if (knot_view_face_set(mode) != 0) {
        knot_log(KNOT_LOG_WARN, "page: %s did not open", mode);
        return -1;
    }

    knot_log(KNOT_LOG_INFO, "page: %s, from the words", mode);

    /* Translate and meeting leave the agent, so the sentence cannot continue
     * as a question on this page. A pure return to the conversation is the
     * same: the words were the page, and the model is not asked to confirm it. */
    return 1;
}

int knot_page_act(const char *mode, bool only, const char *script)
{
    return page_act(mode, only, script, NULL, 0);
}

int knot_page_take(const char *text, size_t len)
{
    const char *mode = NULL;
    bool only = false;
    char script[160];
    const char *run = NULL;
    char input[KNOT_Q_MAX];
    size_t input_len = 0;

    if (!knot_page_from_words(text, len, &mode, &only))
        return -1;

    if (strcmp(mode, "draw") == 0) {
        char folded[KNOT_Q_MAX];

        fold(folded, sizeof folded, text, len);
        if (compile_picture(folded, script, sizeof script) != 0)
            return -1;
        run = script;
    }

    /* The canvas opens on the rest of the sentence, the words that asked for
     * the page already gone: "draw a cat" is the cat, "open the whiteboard and
     * draw a cat" is the cat, and "open the whiteboard" is nothing. */
    if (strcmp(mode, "canvas") == 0 && !only)
        input_len = canvas_input(text, len, input, sizeof input);

    return page_act(mode, only, run, input, input_len);
}

/* What a reading is allowed to answer. The session does not keep a second
 * list: a word that is not here is not a command, and the sentence stays a
 * question. */
static const char PAGE_READING[] =
    "Classify the user's sentence as one glass command. One line, no other words. "
    "none | tui | translate | meeting | agenda | clock | canvas | away | clear | "
    "circle COLOUR SIZE | bar COLOUR SIZE | box COLOUR SIZE. "
    "COLOUR is one of r g b y o c p k w. SIZE is big, small or mid. "
    "Leave SIZE out for an ordinary size and COLOUR out for black. "
    "none: a question, a request to translate some words, meeting minutes, or leaving a meeting. "
    "what did the minutes say, translate this sentence, and leave the meeting are none. "
    "tui opens the conversation. translate opens the translate page. "
    "meeting opens the meeting page. agenda opens the schedule page. "
    "clock opens the agenda app's large clock view. canvas opens the whiteboard app. "
    "away leaves the whiteboard. clear empties the picture. "
    "circle, bar and box are a shape the sentence already names. "
    "draw a big red circle is circle r big. "
    "A sentence that does more than the command is none.";

const char *knot_page_reading(void)
{
    return PAGE_READING;
}

/* One row, with the period a model adds taken off. A line that does not fit
 * the buffer is prose. */
static void reading_line(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    bool gap = false;

    if (cap == 0)
        return;

    for (size_t i = 0; src && src[i] && src[i] != '\n' && src[i] != '\r' &&
         n + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];

        if (c == ' ' || c == '\t') {
            gap = n > 0;
            continue;
        }
        if (gap) {
            if (n + 2 >= cap)
                break;
            dst[n++] = ' ';
            gap = false;
        }
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c - 'A' + 'a');
        dst[n++] = (char)c;
    }
    while (n > 0 && dst[n - 1] == ' ')
        n--;
    if (n > 0 && dst[n - 1] == '.')
        n--;
    while (n > 0 && dst[n - 1] == ' ')
        n--;
    if (n >= 3 && memcmp(dst + n - 3, "\xE3\x80\x82", 3) == 0)
        n -= 3;
    dst[n] = '\0';
}

static const char *known_mode(const char *word)
{
    static const char *const names[] = {
        "none", "tui", "translate", "meeting", "agenda", "clock", "canvas",
        "away", "clear",
    };

    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (strcmp(word, names[i]) == 0)
            return names[i];
    }
    return NULL;
}

/* -1 when a fourth word is sitting there. */
static int split_line(char *s, char **w)
{
    int n = 0;

    while (*s && n < 3) {
        while (*s == ' ')
            s++;
        if (*s == '\0')
            break;
        w[n++] = s;
        while (*s && *s != ' ')
            s++;
        if (*s)
            *s++ = '\0';
    }
    while (*s == ' ')
        s++;
    return *s ? -1 : n;
}

bool knot_page_from_line(const char *answer, const char **mode, bool *only,
                         char *script, size_t cap)
{
    char line[48];
    char *w[3];
    int n;
    char colour = 'k';
    bool big = false;
    bool small = false;
    bool colour_set = false;
    bool size_set = false;

    if (mode)
        *mode = NULL;
    if (only)
        *only = true;
    if (script && cap > 0)
        script[0] = '\0';
    if (!answer || !mode || !only)
        return false;

    reading_line(line, sizeof line, answer);
    n = split_line(line, w);
    if (n <= 0)
        return false;

    if (n == 1) {
        const char *known = known_mode(w[0]);

        if (known) {
            *mode = known;
            return true;
        }
    }

    if (n == 2 && strcmp(w[0], "canvas") == 0 && strcmp(w[1], "ask") == 0) {
        *mode = "canvas";
        *only = false;
        return true;
    }

    if (strcmp(w[0], "circle") != 0 && strcmp(w[0], "bar") != 0 &&
        strcmp(w[0], "box") != 0)
        return false;

    for (int i = 1; i < n; i++) {
        if (strcmp(w[i], "big") == 0 || strcmp(w[i], "small") == 0 ||
            strcmp(w[i], "mid") == 0) {
            if (size_set)
                return false;
            size_set = true;
            big = strcmp(w[i], "big") == 0;
            small = strcmp(w[i], "small") == 0;
            continue;
        }
        if (w[i][0] != '\0' && w[i][1] == '\0' &&
            strchr("rgbyocpkw", w[i][0]) != NULL) {
            if (colour_set)
                return false;
            colour_set = true;
            colour = w[i][0];
            continue;
        }
        return false;
    }

    if (!script || knot_page_picture(w[0], colour, big, small, script, cap) != 0)
        return false;

    *mode = "draw";
    return true;
}

static bool has_bytes(const char *s, size_t n, const char *needle)
{
    size_t m = strlen(needle);

    if (m == 0 || m > n)
        return false;

    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp(s + i, needle, m) == 0)
            return true;
    }
    return false;
}

bool knot_page_needs_a_call(const char *question, size_t qlen,
                            const char *answer, size_t alen)
{
    const char *mode = NULL;
    bool only = true;

    if (!answer || alen == 0)
        return false;

    /* The rules moved the glass and left the sentence as a question: a house,
     * a colour, a clear the words did not quite say. That question is a call. */
    if (question && qlen > 0 &&
        knot_page_from_words(question, qlen, &mode, &only) && !only)
        return true;

    if (question && qlen > 0 &&
        (has_bytes(question, qlen, "颜色") || has_bytes(question, qlen, "改成") ||
         has_bytes(question, qlen, "清空") || has_bytes(question, qlen, "清掉") ||
         has_bytes(question, qlen, "擦掉") || has_bytes(question, qlen, "纸色") ||
         has_bytes(question, qlen, "白板") || has_bytes(question, qlen, "画板")))
        return true;

    /* A sentence the rules did not recognise, answered as if the glass moved. */
    if (has_bytes(answer, alen, "画好了") || has_bytes(answer, alen, "已改成") ||
        has_bytes(answer, alen, "已经改") || has_bytes(answer, alen, "清屏") ||
        has_bytes(answer, alen, "擦掉了") || has_bytes(answer, alen, "画上了") ||
        has_bytes(answer, alen, "改好了"))
        return true;

    /* The same record for a write that never ran: a person said to be in the
     * book, or a note said to be saved, with no call to back it. The next turn
     * reads that as the board's own account, so it is asked once more. */
    return has_bytes(answer, alen, "记好了") || has_bytes(answer, alen, "已记录") ||
           has_bytes(answer, alen, "已经在册") || has_bytes(answer, alen, "已在册") ||
           has_bytes(answer, alen, "已保存") || has_bytes(answer, alen, "存好了") ||
           has_bytes(answer, alen, "已写入");
}
