#include "xl9535.h"

#include "board_i2c.h"
#include "knot/board_config.h"
#include "knot/display.h"
#include "knot/log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define REG_INPUT0  0x00
#define REG_INPUT1  0x01
#define REG_OUTPUT0 0x02
#define REG_OUTPUT1 0x03
#define REG_CONFIG0 0x06
#define REG_CONFIG1 0x07

/* Driven: backlight, camera reset, user LED. Every other line stays an input,
 * so the buttons and the edge connector are untouched. */
#define OUTPUT_MASK (KNOT_BOARD_EXP_BACKLIGHT | KNOT_BOARD_EXP_CAMERA_RST | \
                     KNOT_BOARD_EXP_USER_LED)

static i2c_master_dev_handle_t g_dev;
static SemaphoreHandle_t g_lock;
static StaticSemaphore_t g_lock_struct;
static uint16_t g_outputs;
static unsigned g_held;

static bool write_reg(uint8_t reg, uint16_t value)
{
    uint8_t buf[3] = { reg, (uint8_t)(value & 0xFF), (uint8_t)(value >> 8) };

    return i2c_master_transmit(g_dev, buf, sizeof buf, 100) == ESP_OK;
}

static bool read_inputs(uint16_t *out)
{
    uint8_t reg = REG_INPUT0;
    uint8_t buf[2];

    if (i2c_master_transmit(g_dev, &reg, 1, 100) != ESP_OK)
        return false;
    if (i2c_master_receive(g_dev, buf, sizeof buf, 100) != ESP_OK)
        return false;

    *out = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
    return true;
}

static void set_lines(uint16_t mask, bool on)
{
    if (!g_dev || !g_lock)
        return;

    xSemaphoreTake(g_lock, portMAX_DELAY);
    uint16_t next = on ? (g_outputs | mask) : (g_outputs & (uint16_t)~mask);

    if (next != g_outputs && write_reg(REG_OUTPUT0, next))
        g_outputs = next;
    xSemaphoreGive(g_lock);
}

int k10_expander_init(void)
{
    i2c_master_bus_handle_t bus = k10_i2c_bus();

    if (!bus)
        return -1;

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = KNOT_BOARD_EXPANDER_ADDR,
        .scl_speed_hz = 100000,
    };

    if (i2c_master_bus_add_device(bus, &cfg, &g_dev) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "expander: no answer at 0x%02x",
                 KNOT_BOARD_EXPANDER_ADDR);
        g_dev = NULL;
        return -1;
    }

    g_lock = xSemaphoreCreateMutexStatic(&g_lock_struct);

    if (!g_lock)
        return -1;

    /* Backlight off until the panel is initialised: the glass keeps the last
     * frame through a reset, and lighting it first shows that frame. */
    g_outputs = 0;

    if (!write_reg(REG_OUTPUT0, g_outputs) || !write_reg(REG_CONFIG0, (uint16_t)~OUTPUT_MASK)) {
        knot_log(KNOT_LOG_ERROR, "expander: bring-up failed");
        return -1;
    }

    knot_log(KNOT_LOG_INFO, "expander: XL9535 at 0x%02x",
             KNOT_BOARD_EXPANDER_ADDR);
    return 0;
}

void k10_expander_backlight(bool on)
{
    set_lines(KNOT_BOARD_EXP_BACKLIGHT, on);
}

void k10_expander_user_led(bool on)
{
    set_lines(KNOT_BOARD_EXP_USER_LED, on);
}

void k10_expander_camera_reset(bool release)
{
    set_lines(KNOT_BOARD_EXP_CAMERA_RST, release);
}

unsigned k10_expander_buttons(void)
{
    uint16_t in;
    unsigned went = 0;

    if (!g_dev || !g_lock)
        return 0;

    /* A register read is a write (the pointer) and then a read. The bus driver
     * locks each transaction, not the pair, so an output write from the loop
     * can land between them and move the pointer to the output register. The
     * expander's own lock is what makes the pair one read. */
    xSemaphoreTake(g_lock, portMAX_DELAY);
    bool got = read_inputs(&in);

    if (got) {
        unsigned down = 0;

        if (!(in & KNOT_BOARD_EXP_BUTTON_A))
            down |= KNOT_KEY_CHAT;
        if (!(in & KNOT_BOARD_EXP_BUTTON_B))
            down |= KNOT_KEY_NEXT;

        went = down & ~g_held;
        g_held = down;
    }
    xSemaphoreGive(g_lock);

    return went;
}

unsigned k10_expander_held(void)
{
    return g_held;
}
