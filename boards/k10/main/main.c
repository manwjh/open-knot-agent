#include "board_tools.h"
#include "board_settings.h"
#include "agentlog.h"
#include "xl9535.h"

#include "sdkconfig.h"

#if CONFIG_KNOT_WIFI_AP
#include "wifi_ap.h"
#endif

#if CONFIG_KNOT_BLE_PROV
#include "ble_prov.h"
#endif
#include "boot_switch.h"

#if CONFIG_KNOT_WEB
#include "web.h"
#endif

#include "knot/audio.h"
#include "knot/board.h"
#include "knot/bootlog.h"
#include "knot/cred.h"
#include "knot/camera.h"
#include "knot/card.h"
#include "knot/capture.h"
#include "knot/console.h"
#include "knot/reset.h"
#include "knot/seeds.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/prompt.h"
#include "knot/rtos.h"
#include "knot/session.h"
#include "knot/app.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/tool.h"
#include "knot/view.h"
#include "knot/wifi.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

/* The loop's own stack, not the main task's: a turn assembles a prompt, reads a
 * file a kilobyte at a time and answers a settings row, which nests deeper than
 * the main task's default 3.5 KB allows. Authoring a skill nests deepest - the
 * argument parse, the frontmatter write and the rescan that proves it landed -
 * and left 1,300 bytes of an 8 KB stack, which is not a margin to keep. This
 * one is 12 KB and lives in internal `.bss`: the loop also writes flash, where a
 * PSRAM stack is not addressable. */
#define LOOP_STACK 24576

/* A rule, not a speed: the delay is what lets the radio and the link breathe
 * between steps. */
#define LOOP_PERIOD_MS 10

/* The indicator task's stack: it only composes the state and drives one LED, so
 * this is far more than it needs. It lives in internal `.bss` like the loop's,
 * not because it writes flash (it does not) but so the LED keeps working while a
 * flash operation runs with the cache off. */
#define INDICATOR_STACK 4096

/* How long the boot picture is given before the log window takes the panel. A
 * station asked for at the top of the boot spends roughly this long associating,
 * so the wait is the boot happening rather than time added to it. */
#define SPLASH_MS 2000u

/* `wipe` from the cable. The card root lives here and nowhere in the core, which
 * is why the console asks rather than does.
 *
 * Memory is rebuilt inside the reset because a stale index is not stale state but
 * corruption. Settings and the prompt are not: they stay as this boot parsed them,
 * and the reply says so, because a value half-applied under a running loop is the
 * one outcome a wipe exists to prevent. */
static int formatted(char *out, size_t cap)
{
    if (knot_state() != KNOT_STATE_IDLE)
        return KNOT_RESET_BUSY;

    if (!knot_sd_format()) {
        snprintf(out, cap, "TF format failed");
        return KNOT_RESET_FAILED;
    }

    snprintf(out, cap, "TF formatted; voice, inbox, session and tmp dirs ready");
    knot_log(KNOT_LOG_INFO, "format: %s", out);
    return KNOT_RESET_OK;
}

static int wiped(uint8_t scope, char *out, size_t cap)
{
    knot_reset_verdict_t v;

    int rc = knot_reset(scope, &v);

    if (rc != KNOT_RESET_OK)
        return rc;

    if (scope & KNOT_RESET_SETTINGS) {
        knot_wifi_forget_all();

        /* The factory state is the agent image: clear the dual-image switch so
         * a provisioning boot an earlier `ble store` asked for cannot strand the
         * next reset in the BLE pairing image. */
        char why[80];
        if (k10_boot_to_agent(why, sizeof why) != 0)
            knot_log(KNOT_LOG_WARN, "wipe: %s", why);
    }

    knot_reset_verdict_text(&v, out, cap);
    knot_log(KNOT_LOG_INFO, "wipe: %s", out);
    return KNOT_RESET_OK;
}

/* `policy reseed` from the cable: the three policy files put back to the bytes
 * this firmware carries.
 *
 * They are the person's, and boot never overwrites them, so a board first seeded
 * by an older image keeps that image's policy for as long as the volume holds it -
 * including a rule correcting what the model may claim to have read. Replacing
 * them is a decision about whose policy the board runs, so it is the cable's to
 * make and not the model's.
 *
 * The derived parts are settled again afterwards for the same reason `board op
 * reload` settles them: the next prompt is built from what the volume holds now. */
static int reseed_policy(char *out, size_t cap)
{
    unsigned written = 0;
    size_t bytes = 0;

    if (knot_state() != KNOT_STATE_IDLE)
        return KNOT_RESET_BUSY;

    for (size_t i = 0; i < knot_prompt_seed_count; i++) {
        const knot_prompt_seed_t *seed = &knot_prompt_seeds[i];

        if (knot_file_write(seed->path, seed->bytes, seed->len) != (long)seed->len) {
            snprintf(out, cap, "%s would not take the bytes", seed->path);
            return KNOT_RESET_FAILED;
        }

        written++;
        bytes += seed->len;
    }

    (void)knot_parts_settle();
    (void)knot_prompt_audit();

    snprintf(out, cap, "%u files, %u B from this firmware", written,
             (unsigned)bytes);
    knot_log(KNOT_LOG_INFO, "policy: %s", out);
    return KNOT_RESET_OK;
}

/* A write landed: the board acts on it now, so the next turn uses it and no
 * reboot is part of provisioning. */
static void applied(const char *key)
{
    if (!key) {
        knot_board_set_log_level(knot_settings_log_level());

        knot_view_note("boot: settings");
        knot_wifi_forget_all();

        /* A full settings reset is a return to the factory state, which is the
         * agent image. Clear the dual-image switch too, so a provisioning boot
         * an earlier `ble store` asked for cannot strand the next reset in the
         * BLE pairing image instead of the agent. */
        char why[80];
        if (k10_boot_to_agent(why, sizeof why) != 0)
            knot_log(KNOT_LOG_WARN, "reset: %s", why);
        return;
    }

    if (strncmp(key, "wifi.", 5) == 0) {
        (void)knot_wifi_apply();
        return;
    }

    if (strcmp(key, "log.level") == 0)
        knot_board_set_log_level(knot_settings_log_level());

    /* The agent's two knobs are copied into the core at boot, so a write is
     * carried across the same way: no reboot, next turn. */
    if (strcmp(key, "agent.budget") == 0 || strcmp(key, "agent.rounds") == 0) {
        knot_cfg_t cfg;

        knot_settings_cfg(&cfg);
        knot_set_budget(cfg.prompt_budget);
        knot_set_tool_rounds(cfg.max_tool_rounds);
    }
}

/* The loop writes the journal and the boot log, so its stack must be internal:
 * a flash operation runs with the cache off, where a PSRAM stack is not
 * addressable. A static array is internal by construction and its size is a
 * link-time decision rather than a heap one. 24 KB covers the boot log drain
 * into LittleFS, a turn's journal append, the deepest tool, and the PCM
 * response path. The buffers that used to compete for this RAM (the vision
 * request) now live in PSRAM. */
static StackType_t g_loop_stack[LOOP_STACK / sizeof(StackType_t)];
static StaticTask_t g_loop_tcb;

/* The user LED's own task. It is separate from the loop on purpose: the loop
 * can spend seconds inside a blocking DNS resolve or a TLS handshake, and the
 * "go ahead, talk" light must not wait on either. */
static StackType_t g_indicator_stack[INDICATOR_STACK / sizeof(StackType_t)];
static StaticTask_t g_indicator_tcb;

/* The boot's greeting is asked once, the first step the station has an address.
 * A clock boot is not a conversation: the board rests on the companion, and a
 * turn nobody can see must not run behind it. */
static bool g_greeted;

/* One turn at a time, forever, on a task whose stack is sized for a turn. */
static void run_loop(void *arg)
{
    (void)arg;
    knot_log(KNOT_LOG_INFO, "loop: running on its own stack");

    /* Warm the camera before the first person reaches the key. The open and the
     * settle cost about a second together - time the loop has to spare before a
     * question can even be asked - and a warm sensor makes the first double
     * press land in the hot path instead of paying it on the press itself. */
    knot_camera_warm();

    for (;;) {
        /* Maintenance before work: the clock is armed here, and a step that runs
         * first would build a request on a clock that does not exist yet. */
        knot_board_poll();

        if (!g_greeted && knot_board_net_up()) {
            g_greeted = true;
            if (knot_app_is_agent())
                (void)knot_loop_greet();
        }

        /* The page's server follows the station's address, and a question a
         * person typed is handed to the core from here: the loop is the one task
         * that owns a turn. It runs before the hotspot because both serve port
         * 80, and a station that has just lost its address must let go of the
         * port before the setup page asks for it. */
#if CONFIG_KNOT_WEB
        k10_web_poll();
#endif

        /* The setup hotspot answers a station with no address, and it keeps the
         * radio through a join so the phone can read the result. It runs after
         * the chat poll: a station that has just lost its address has already
         * released port 80. */
#if CONFIG_KNOT_WIFI_AP
        k10_wifi_ap_poll();
#endif

        /* A take that opened or closed behind the person's back is said out loud
         * from here, on the task that owns the cable, and so is a file that
         * started or stopped being spoken. */
        knot_rec_announce();
        knot_play_announce();

        /* The capture task already read the microphone. The speaker's task
         * blocks in the I2S write. */
        knot_rec_pump();

        knot_step();

        knot_delay_ms(LOOP_PERIOD_MS);
    }
}

/* The board's one user LED is the "go ahead, talk" light: it is on for the whole
 * input arc - ARMING (ear open), HEARING (transcribing) and SETTLING (draining)
 * - and off otherwise. It reads the composed input axis, so a press lights it at
 * once rather than waiting for the recognizer to connect or for the VAD to
 * judge.
 *
 * This runs on its own task, not the loop's, because the loop is the one thing
 * allowed to block (DNS, TLS, a card write); the light is the one thing that
 * must not. It reads only the input axis, so a loop parked in a synchronous
 * call never delays it, and the lamp's 100 Hz tick never pays for the refusal
 * latch, the page lifecycle or the turn clock the full snapshot fills. */
static void indicator_task(void *arg)
{
    (void)arg;

    for (;;) {
        k10_expander_user_led(knot_state_input_read() != KNOT_IN_OFF);

        knot_delay_ms(LOOP_PERIOD_MS);
    }
}

/* The loop task's stack high-water mark, read through its static control block.
 * A caller on another task - the HTTP server's - gets the loop's figure rather
 * than its own, which is the number a turn would have overflowed. `LOOP_STACK`
 * is the size it was built with, so the system page can draw free against total
 * without duplicating the constant. */
uint32_t k10_loop_stack_free(void)
{
    return (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)&g_loop_tcb)
           * sizeof(StackType_t);
}

uint32_t k10_loop_stack_total(void)
{
    return LOOP_STACK;
}

/* The numbers only the board has, asked for once a frame by the screen. */
static knot_view_hint_t provision_hint(void)
{
#if CONFIG_KNOT_WIFI_AP
    /* The hotspot is the useful answer while it is up: it says where to go,
     * where "no network" only says what is wrong. */
    if (k10_wifi_ap_active())
        return KNOT_VIEW_HINT_SETUP;
#endif

    switch (knot_settings_ready()) {
    case KNOT_READY_NO_NETWORK:
        return KNOT_VIEW_HINT_NO_NETWORK;
    case KNOT_READY_NO_KEY:
        return KNOT_VIEW_HINT_NO_KEY;
    case KNOT_READY_FOREIGN:
        return KNOT_VIEW_HINT_FOREIGN;
    default:
        return KNOT_VIEW_HINT_NONE;
    }
}

static void sense(knot_view_status_t *out)
{
    out->net_up = knot_board_net_up();
    out->hint = provision_hint();
}

/* The boot picture gives way to the log window once the core is up. A boot that
 * fails hands over at once: the reason it failed is a log line, and the panel is
 * the only place a person without a cable can read it. */
static void show_the_page(int panel)
{
    /* The splash gives way to whichever app the boot resumed. A meeting that
     * was open is that page; every other boot is the agent. */
    if (panel == 0)
        knot_app_show();
}

void app_main(void)
{
    /* Before the panel comes up: the display's own driver logs the first third
     * of a boot, and a hook installed afterwards would begin the account with
     * its second half. The port owns its UART either way, so this only decides
     * where those lines go - and it can be called this early because nothing
     * here depends on a mounted volume or a filled-in setting. */
    knot_io_own_console();

    /* The recorder subscribes first, so the boot's account on the card starts at
     * the same line the cable's does. It holds the lines in memory until
     * `knot_board_init` has a card to put them on. */
    knot_log_record(knot_bootlog_feed);

    /* The web's module log is the reader of the core's own lines now that the
     * panel is the conversation. Subscribe before the boot writes one, so the
     * page's account begins where the boot does. */
    k10_agentlog_start();

    /* The baseline, before anything this sequence allocates: every later line is
     * a delta against this one. It is taken after the subscription for the reason
     * the delta exists at all - a baseline that only the cable can see leaves the
     * file's first line relative to a number the file does not hold. */
    knot_board_heap_stage("boot");

#if CONFIG_KNOT_BLE_PROV
    /* This is the provisioning (maintenance) image: its one boot is spent
     * serving either the official `wifi_provisioning` service over BLE
     * (protocomm + GATT) or the TF card as a USB disk, chosen by the intent
     * mailbox the agent's settings card wrote. Nothing of the agent runs below
     * it. The switch in left a flag in otadata; spend it first, so a reset
     * anywhere in this boot - a crash, a power cycle, or the restart below -
     * falls back to the agent instead of stranding the board in this image. */
    {
        char why[96];

        if (k10_boot_one_shot(why, sizeof why) != 0)
            knot_log(KNOT_LOG_WARN, "prov: %s (one-shot flag not cleared)", why);

        const k10_boot_intent_t intent = k10_boot_intent_read();

#if CONFIG_KNOT_USB_STORAGE
        /* A long B in the settings card asked for the drive: this boot is a
         * card reader, not pairing. */
        if (intent == K10_BOOT_INTENT_USB) {
            /* `open` mutes the cable itself, at the last moment before the USB
             * stack takes the peripheral: everything that can fail first is
             * still reportable here, which is what a board that cannot raise
             * its drive needs. */
            if (knot_board_usb_open(why, sizeof why) == 0) {
                int panel = knot_view_start(sense);

                if (panel == 0)
                    knot_view_face("usb");

                knot_board_usb_serve(); /* does not return */
            }

            /* No disk at all: give the board back to the agent, saying why. */
            knot_log(KNOT_LOG_WARN, "usb: %s; back to the agent",
                     why[0] ? why : "no drive");
            k10_boot_to_agent(why, sizeof why);
            k10_system_reset();
        }
#endif

        /* The default intent: BLE pairing. */
        if (k10_ble_prov_open(why, sizeof why) == 0) {
            int panel = knot_view_start(sense);

            if (panel == 0)
                knot_view_face_set("pairing");

            k10_ble_prov_serve();       /* done: back to the agent, no return */
        }

        /* The stack would not come up: give the board back to the agent. */
        knot_log(KNOT_LOG_WARN, "ble: %s; back to the agent",
                 why[0] ? why : "no radio");
        k10_boot_to_agent(why, sizeof why);
        k10_system_reset();
    }
#endif

    /* The panel comes up from the mark compiled into the firmware; it is the
     * conversation now, not the log. A board without a panel logs the reason
     * and carries on. */
    int panel = knot_view_start(sense);

    knot_board_heap_stage("panel");

    /* The picture's clock starts when it reaches the glass: what the wait below
     * compares against is the picture's own age, not the boot's. */
    const uint32_t splash_at = knot_time_mono_ms();

    /* Before `knot_init`, which is what folds this into the caps a tool is
     * offered by: a build with no panel never offers the canvas. */
    if (panel == 0)
        knot_caps_note(KNOT_CAP_PANEL);

    /* Substrate next: the cable, the medium, the volumes. Nothing below this
     * line can be attempted without them, and none of it waits on a network. */
    if (knot_board_init() != 0) {
        ESP_LOGE("knot", "board init failed");
        show_the_page(panel);
        return;
    }

    /* The card is an observation, not a precondition: noting it here is what lets
     * a row be offered only where the medium it reads is present, instead of the
     * core asking the port about hardware it cannot see. */
    knot_view_note("boot: storage");

    if (knot_sd_ready()) {
        knot_caps_note(KNOT_CAP_CARD);
    } else {
        knot_log(KNOT_LOG_WARN,
                 "card: no card: voice, the inbox and the session copy are off; "
                 "turns and skills run off the board's own flash");
    }

    /* The picture is already up, from the mark compiled into the firmware. The
     * volume can replace it now: a format has finished, and a file left by an
     * earlier upload is readable. The same bits change nothing on the glass. */
    if (panel == 0)
        knot_view_logo_bind();

    /* The panel's own preferences come from the same medium, and they land before
     * the terminal face does: the cell a person left behind is the one the first
     * frame of the log is drawn at. */
    knot_view_store(knot_board_kv());

    if (knot_settings_open(knot_board_kv()) != 0) {
        ESP_LOGE("knot", "settings failed");
        show_the_page(panel);
        return;
    }

    /* The networks that have answered are kept in the same medium as the
     * settings, so a wipe that clears one can clear both. */
    knot_cred_open(knot_board_kv());

    /* A configuration left on the card by the USB drive boot is read in here:
     * the card has just mounted, and the values land before the radio and the
     * console answer, so a file that names a network is the one the boot
     * joins. No card and no file are both normal, and change nothing. */
    (void)knot_settings_import("/sdcard/xknot.conf");

    knot_board_set_log_level(knot_settings_log_level());

    knot_console_start(knot_board_status, applied, wiped, knot_wifi_command, formatted,
                       reseed_policy, knot_board_ble_prov_request);

#if CONFIG_KNOT_WIFI_AP
    /* Before the radio is asked for: the fallback's clock starts when the
     * station does, so a board with no credentials raises its hotspot a few
     * seconds into the boot rather than after a grace meant for a network that
     * is merely slow. */
    k10_wifi_ap_init();
#endif

    /* The radio is asked for here rather than at the end of the boot: `join`
     * hands the credentials over and returns, so the association runs beside the
     * rest of the boot - and beside the picture - instead of after it. What is
     * still served last is the loop's own task, so a board that never gets an
     * address is a board a person can type a password into over the cable. */
    if (knot_wifi_start() != 0)
        knot_log(KNOT_LOG_WARN, "wifi: no network: set wifi.ssid, or ap add <name> <pass>");

    knot_view_note("boot: radio");

    knot_board_heap_stage("radio");

    size_t count = 0;
    const knot_tool_t *tools = knot_board_tools(&count);

    knot_tools_register(tools, count);
    knot_tools_register_shared();

    /* The microphone and the speaker are probed before `knot_init`, so the
     * voice tool is offered with the rest of the table. Their DMA rings are
     * static, so this probe does not take from the pool the Wi-Fi driver
     * uses for its own static buffers. The play task still starts after the
     * loop: its stack is 2560 B of internal RAM, and a failure there leaves
     * the cable up with a speaker that has no task.
     *
     * Voice lives on the card, as the storage tree says it does: `voice/`,
     * `inbox/` and `session/` are the card's, and the flash volume holds the
     * core's own tree. There is no second copy of `voice/` on the flash, so a
     * take with the card out is refused at the door - the same line the boot
     * above draws when it says the card is absent. */
    const char *voice_root = knot_sd_ready() ? knot_sd_root() : NULL;

    knot_rec_set_root(voice_root);

    bool mic = knot_rec_prepare() == 0;

    if (!mic)
        knot_log(KNOT_LOG_INFO, "mic: no microphone: only the cable is heard");

    knot_board_heap_stage("mic");

    knot_view_note("boot: audio");

    knot_play_set_root(voice_root);

    bool speaker = knot_play_prepare() == 0;

    if (!speaker)
        knot_log(KNOT_LOG_INFO, "speaker: no speaker: the board only listens");

    knot_board_heap_stage("speaker");

    knot_cfg_t cfg;
    knot_settings_cfg(&cfg);

    if (knot_init(&cfg) != 0) {
        knot_log(KNOT_LOG_ERROR, "knot: knot_init failed");
        show_the_page(panel);
        return;
    }

    knot_board_heap_stage("core");

    knot_view_note("boot: core");

    /* Before the first frame, so the page a phone opens finds the `ready` row
     * that says which build it is talking to. */
#if CONFIG_KNOT_WEB
    k10_web_init();
#endif

    /* The core is up. The picture stays for the rest of its time first: the
     * station is being associated behind this wait, and two seconds of the mark
     * say more than two seconds of a window that can only repeat "connecting". */
    if (panel == 0) {
        const uint32_t spent = knot_time_mono_ms() - splash_at;

        if (spent < SPLASH_MS)
            knot_delay_ms(SPLASH_MS - spent);
    }

    /* The station boots as a clock, the way the Muse Charm rests: the mark,
     * then the companion and the hour. The agent is one key away, and a cable
     * `app tui` still asks for it directly. A meeting that was open is not a
     * clock boot, so it is left to its own resume. */
    if (panel == 0 && !knot_meeting_on())
        (void)knot_app_set("agenda");

    /* From here the panel is the log window a person watches the agent in. */
    show_the_page(panel);

    knot_session_emit("ready", NULL, NULL, esp_app_get_description()->version);

    /* No fixed greeting is written here: the boot's own turn asks the model for
     * one once the station has an address, so the panel does not show a sentence
     * the agent never said. */

    {
        char prompt[96];

        if (knot_prompt_status_format(prompt, sizeof prompt) > 0)
            knot_session_emit("cfg", "prompt.boot", NULL, prompt);
    }

    knot_log(KNOT_LOG_INFO, "knot: knot-core up; ask on the serial link");

    /* Above the loop, so the task is in its loop before the first pump. */
    if (mic && knot_capture_start_task() != 0)
        knot_log(KNOT_LOG_WARN, "voice: prepared but microphone task did not start");

    if (!xTaskCreateStaticPinnedToCore(run_loop, "knot", LOOP_STACK, NULL,
                                       tskIDLE_PRIORITY + 2, g_loop_stack,
                                       &g_loop_tcb, tskNO_AFFINITY)) {
        knot_log(KNOT_LOG_ERROR, "loop: the kernel refused the task");
        return;
    }

    /* The LED task runs beside the loop so a blocked loop never dims the "go
     * ahead, talk" light. Same priority is enough: it only ever waits 10 ms, and
     * the loop, when it blocks, blocks in a way that leaves the scheduler free. */
    if (!xTaskCreateStaticPinnedToCore(indicator_task, "led", INDICATOR_STACK, NULL,
                                       tskIDLE_PRIORITY + 2, g_indicator_stack,
                                       &g_indicator_tcb, tskNO_AFFINITY)) {
        knot_log(KNOT_LOG_ERROR, "loop: the kernel refused the led task");
        return;
    }

    /* The play task's stack is internal. It reads takes off the card, and a
     * flash operation runs with the cache off, where a PSRAM stack is not
     * addressable. A reboot into a quiet room does not start listening:
     * `asr.on` only says where a sentence goes. The chat key, `voice hear`
     * or a meeting opens the microphone. A meeting whose state file survived
     * is the one exception, because that file is a person who has not said
     * stop. */
    if (speaker && knot_play_start_task() != 0)
        knot_log(KNOT_LOG_WARN, "voice: prepared but player task did not start");

    if (speaker && knot_tts_start_task() != 0)
        knot_log(KNOT_LOG_WARN, "voice: prepared but speech task did not start");

    if (mic && knot_meeting_on())
        knot_rec_enable(true);

    knot_board_heap_stage("loop");

    /* app_main returns and its stack goes back to the heap; the loop and the
     * console live on the task above. */
}
