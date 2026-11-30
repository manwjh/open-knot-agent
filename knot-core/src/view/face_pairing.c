#include "face.h"

/* The BLE pairing card: the provisioning image's one boot, spent advertising a
 * GATT service the phone connects to and types Wi-Fi credentials into. This
 * face is the whole point of that boot - the glass says, loudly, that the board
 * is in pairing mode, instead of wearing the agent's terminal and hoping the
 * person notices one gray line at the bottom of an otherwise agent-shaped
 * screen.
 *
 * The provisioning image also draws the QR code that carries the provisioning
 * metadata - device name, proof of possession, transport - so the phone's
 * provisioning app scans the glass instead of a person typing a PIN. The module
 * matrix is handed in from the board (`knot_view_pairing_qr`); this face only
 * scales it onto the glass. Without a matrix it draws the text card alone.
 *
 * The QR code is a picture, so this is a band face like the splash: it owns
 * every row's pixels and leaves no navigation or status chrome, because the
 * provisioning boot has no agent underneath it to name in a bar.
 *
 * Like the USB card it owns no resource: it is the screen the settings card's
 * long A leaves behind on the way to the provisioning boot. The boot itself is
 * one-shot, so this face stays up until the board restarts back into the agent
 * (done, or the timeout). */

/* A QR module is drawn `QR_SCALE_MAX` pixels square until the code would not
 * fit the panel with `QR_MARGIN` pixels to spare, then smaller. */
#define QR_SCALE_MAX 4
#define QR_MARGIN    24

/* The rows between the code's bottom and the first text line. */
#define QR_GAP_ROWS 1

/* The code's light and dark modules. The panel reads as ink on black paper, so
 * the code is drawn the other way up: a white quiet zone and white light
 * modules, with dark modules, is what a phone camera needs to scan it. */
static const uint16_t QR_LIGHT = 0xFFFFu;
static const uint16_t QR_DARK  = 0x0000u;

typedef struct {
    const char *text;
    screen_ink_t ink;
} line_t;

/* The copy under the code. */
static const line_t LINES_QR[4] = {
    { "Scan the code", INK_TEXT },
    { "ESP BLE Prov app", INK_DIM },
    { "sets up your Wi-Fi", INK_DIM },
    { "Press A/B: back", INK_DIM },
};

/* The copy shown when there is no code: a text-only pairing card. */
static const line_t LINES_PLAIN[5] = {
    { "BLE", INK_ACCENT },
    { "Pairing", INK_TEXT },
    { "Open Bluetooth on your phone", INK_DIM },
    { "and connect to knot-k10", INK_DIM },
    { "Press A/B: back", INK_DIM },
};

/* The matrix and the geometry derived from it. Settled once a frame by
 * `layout`, because the grid is not handed to `band` a second time. */
static const uint8_t *g_matrix;   /* `g_side` x `g_side`, 0 light 1 dark */
static int g_side;                /* modules across, quiet zone included */
static screen_t *g_grid;
static int g_scale;               /* pixels per module */
static int g_qr_px;               /* the code block's pixel width */
static int g_qr_left;             /* its left edge, centred on the panel */
static int g_qr_top;              /* its top pixel line */
static int g_text_top;            /* the first text row */
static int g_text_rows;

static void layout(void)
{
    const int rows = g_grid ? g_grid->rows : SCREEN_MAX_ROWS;
    const int width = g_grid ? g_grid->cols * KNOT_FONT_CELL_W : 0;

    if (g_side <= 0 || width <= 0) {
        g_text_rows = (int)(sizeof LINES_PLAIN / sizeof LINES_PLAIN[0]);
        g_text_top = (rows - g_text_rows) / 2;
        g_qr_px = 0;
        g_qr_top = 0;
        g_qr_left = 0;
        g_scale = 0;
        return;
    }

    g_text_rows = (int)(sizeof LINES_QR / sizeof LINES_QR[0]);

    g_scale = QR_SCALE_MAX;
    while (g_scale > 1 && g_side * g_scale > width - QR_MARGIN)
        g_scale--;

    g_qr_px = g_side * g_scale;
    g_qr_left = (width - g_qr_px) / 2;

    /* The code and the text are one block, centred in the panel's height. The
     * code is rounded up to whole rows and centred within them, so the four
     * corners of its quiet zone are the lightest thing on the glass. */
    const int qr_rows = (g_qr_px + KNOT_FONT_CELL_H - 1) / KNOT_FONT_CELL_H;
    const int block_rows = qr_rows + QR_GAP_ROWS + g_text_rows;
    const int top_row = rows > block_rows ? (rows - block_rows) / 2 : 0;

    g_qr_top = top_row * KNOT_FONT_CELL_H +
               (qr_rows * KNOT_FONT_CELL_H - g_qr_px) / 2;
    g_text_top = top_row + qr_rows + QR_GAP_ROWS;
}

static void fill_paper(uint16_t *px, int n)
{
    const uint16_t paper = screen_paper_rgb();

    for (int i = 0; i < n; i++)
        px[i] = paper;
}

/* One pixel line of the code. The quiet zone is already part of the matrix, so
 * the white square reaches the code's edge; outside it the panel's own paper. */
static void qr_line(uint16_t *line, int px_width, int y)
{
    const int my = (y - g_qr_top) / g_scale;
    const uint16_t paper = screen_paper_rgb();

    for (int x = 0; x < px_width; x++) {
        const int ax = x - g_qr_left;

        if (ax < 0 || ax >= g_qr_px) {
            line[x] = paper;
            continue;
        }

        line[x] = g_matrix[my * g_side + ax / g_scale] ? QR_DARK : QR_LIGHT;
    }
}

static bool band(int row, int first, int lines, int px_width, uint16_t *px,
                 uint32_t *hash)
{
    layout();

    if (row >= g_text_top && row < g_text_top + g_text_rows) {
        /* The text goes through the grid like every other line, so the font and
         * the rasteriser have one implementation. */
        screen_render_lines(g_grid, row, first, lines, px);
    } else if (g_qr_px > 0) {
        const int y0 = screen_top(g_grid, row) + first;
        const int qr_bottom = g_qr_top + g_qr_px;

        for (int i = 0; i < lines; i++) {
            const int y = y0 + i;

            if (y >= g_qr_top && y < qr_bottom)
                qr_line(px + i * px_width, px_width, y);
            else
                fill_paper(px + i * px_width, px_width);
        }
    } else {
        fill_paper(px, px_width * lines);
    }

    *hash = screen_fingerprint(px, px_width * lines);
    return true;
}

static void enter(screen_t *s)
{
    g_grid = s;

    /* One cell, every row: this face is a card, not the terminal. */
    screen_zoom(s, 0, 1);

    layout();

    const line_t *lines = g_side > 0 ? LINES_QR : LINES_PLAIN;

    screen_fill(s, INK_PAPER);
    for (int i = 0; i < g_text_rows; i++)
        screen_center(s, g_text_top + i, lines[i].text, lines[i].ink);
}

void knot_view_pairing_qr(const uint8_t *matrix, int side)
{
    /* The board calls this once, before the paint task starts, so the matrix
     * is in place before `enter` reads it. No lock: there is no second task
     * yet. */
    if (side > 0 && matrix != NULL) {
        g_matrix = matrix;
        g_side = side;
    } else {
        g_matrix = NULL;
        g_side = 0;
    }
}

const view_face_t view_face_pairing = {
    .name = "pairing",
    .enter = enter,
    .band = band,
};
