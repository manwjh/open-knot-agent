#include "knot/speaker.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/rtos.h"

#include "driver/dac_oneshot.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "hal/dac_ll.h"

/* The speaker as one DAC pin refreshed by one timer, and not as a DMA stream.
 *
 * `dac_continuous` would be the obvious driver, and it cannot be used here: on
 * this chip it is the I2S0 peripheral wearing a different hat (the DAC's
 * digital controller is wired to I2S0's DMA), and I2S0 is the only peripheral
 * that receives PDM - the microphone's. Taking it would make speaking and
 * listening mutually exclusive, which is the one thing this feature is not
 * allowed to be.
 *
 * So the sample clock is a general-purpose timer and the data is a pin write.
 * The cost is one interrupt per sample - 16,000 a second, about 5% of a core -
 * and the benefit is a channel that owes nothing to the one it is listening
 * on. */
#define SPEAKER_RING   2048u    /* 8-bit samples held ahead: 128 ms at 16 kHz */
#define SPEAKER_TIMER  8000000u /* the timer's resolution, so 16 kHz divides it */
#define SPEAKER_REST   128     /* mid-scale: silence, and no DC step on close */

static struct {
    dac_oneshot_handle_t dac;
    gptimer_handle_t timer;
} g;

static uint8_t s_ring[SPEAKER_RING];
static volatile uint32_t s_head;    /* the next sample the interrupt speaks */
static volatile uint32_t s_tail;    /* the next slot the writer fills */

/* One sample per tick. An empty ring is silence rather than a repeat of the
 * last sample: a stopped player must not leave a pin held at whatever the file
 * ended on, which a speaker hears as a click. */
static bool IRAM_ATTR on_tick(gptimer_handle_t timer,
                              const gptimer_alarm_event_data_t *alarm, void *ctx)
{
    (void)timer;
    (void)alarm;
    (void)ctx;

    uint32_t head = s_head;
    uint32_t next = (head + 1u) % SPEAKER_RING;

    if (next == s_tail) {
        dac_ll_update_output_value((dac_channel_t)KNOT_BOARD_SPEAKER_DAC_CHAN, SPEAKER_REST);
        return false;
    }

    dac_ll_update_output_value((dac_channel_t)KNOT_BOARD_SPEAKER_DAC_CHAN, s_ring[head]);
    s_head = next;
    return false;
}

int knot_speaker_open(uint32_t rate)
{
    if (g.timer)
        return 0;

    if (rate == 0 || SPEAKER_TIMER % rate != 0) {
        knot_log(KNOT_LOG_WARN, "speaker: %u Hz is not a rate this timer divides",
                 (unsigned)rate);
        return -1;
    }

    /* The channel is kept across playbacks, silent at 0: deleting it would hand
     * a floating pin back to the amplifier, which is the hiss this is meant to
     * avoid. It is created once, on the first open; only that first open has to
     * take the pin back from the BSP. */
    if (!g.dac) {
        /* The BSP configures GPIO25 as a plain output and leaves it at 0 with
         * its own speaker feature off. Reset the pin before the DAC claims it:
         * this is the IDF form of `ledcDetachPin(SPEAKER_PIN)`, and without it a
         * BSP-held pin and the DAC can both drive the speaker line. */
        gpio_reset_pin((gpio_num_t)KNOT_BOARD_SPEAKER_PIN);

        dac_oneshot_config_t dac = {
            .chan_id = (dac_channel_t)KNOT_BOARD_SPEAKER_DAC_CHAN,
        };

        if (dac_oneshot_new_channel(&dac, &g.dac) != ESP_OK) {
            g.dac = NULL;
            return -1;
        }
    }

    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = SPEAKER_TIMER,
    };

    if (gptimer_new_timer(&cfg, &g.timer) != ESP_OK) {
        /* The DAC stays: the pin is held at 0 rather than left floating. */
        dac_oneshot_output_voltage(g.dac, 0);
        g.timer = NULL;
        return -1;
    }

    gptimer_event_callbacks_t cbs = { .on_alarm = on_tick };

    gptimer_register_event_callbacks(g.timer, &cbs, NULL);

    gptimer_alarm_config_t alarm = {
        .alarm_count = SPEAKER_TIMER / rate,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };

    gptimer_set_alarm_action(g.timer, &alarm);
    gptimer_enable(g.timer);

    s_head = 0;
    s_tail = 0;

    dac_oneshot_output_voltage(g.dac, SPEAKER_REST);

    if (gptimer_start(g.timer) != ESP_OK) {
        gptimer_del_timer(g.timer);
        dac_oneshot_output_voltage(g.dac, 0);
        g.timer = NULL;
        return -1;
    }

    knot_log(KNOT_LOG_INFO, "speaker: DAC channel %d, %u Hz, %u ms ahead",
             KNOT_BOARD_SPEAKER_DAC_CHAN, (unsigned)rate,
             (unsigned)(SPEAKER_RING * 1000u / rate));
    return 0;
}

/* The ring is filled in whatever pieces are free, so this call is the pacing of
 * the player: it waits for the device, never the other way round. A millisecond
 * of waiting is sixteen samples, which is finer than anything the file can ask
 * for and cheaper than a semaphore per sample. */
long knot_speaker_write(const int16_t *pcm, size_t samples)
{
    size_t written = 0;

    if (!g.timer || !pcm)
        return -1;

    while (written < samples) {
        uint32_t head = s_head;
        uint32_t tail = s_tail;
        uint32_t room = (head + SPEAKER_RING - tail - 1u) % SPEAKER_RING;

        if (room == 0) {
            knot_delay_ms(1);
            continue;
        }

        while (room-- > 0 && written < samples) {
            /* The converter is eight bits wide: the top of each sample is what
             * it can hold, biased to unsigned. The file stays 16-bit, so what
             * a take records is what a reader gets even though what a speaker
             * plays is coarser. */
            s_ring[tail] = (uint8_t)((pcm[written] >> 8) + 128);
            written++;
            tail = (tail + 1u) % SPEAKER_RING;
        }

        s_tail = tail;
    }

    return (long)samples;
}

void knot_speaker_close(void)
{
    if (!g.timer)
        return;

    gptimer_stop(g.timer);
    gptimer_disable(g.timer);
    gptimer_del_timer(g.timer);
    g.timer = NULL;

    /* Zero, not mid-scale, and the channel stays: a deleted channel leaves the
     * speaker line undriven, and the amplifier then amplifies whatever the pin
     * floats to. This is `dacWrite(SPEAKER_PIN, 0)` in IDF form. */
    dac_oneshot_output_voltage(g.dac, 0);
}
