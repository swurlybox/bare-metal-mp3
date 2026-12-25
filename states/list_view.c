#include "list_view.h"
#include "device_drivers/SSD1306/graphics_lib.h"
#include "device_drivers/SSD1306/ssd1306_driver.h"

#include <string.h>

#define CURSOR_X    (0U)
#define LABEL_X     (8U)
#define LABEL_CHARS ((128U - LABEL_X) / GRAPHICS_CHAR_W)    /* 20 */

static uint8_t len8(const char *s, uint32_t max) {
    size_t n = strlen(s);
    return (uint8_t) (n > max ? max : n);
}

void list_view_draw(const char *title, const char *title_right,
    uint32_t count, uint32_t index, list_label_fn label,
    const char *empty_msg) {
    char buf[LIST_VIEW_LABEL_MAX];

    graphics_clear();

    /* title row, with an optional right-aligned tag (e.g. a count) */
    uint32_t right_chars = title_right ? len8(title_right, 8) : 0U;
    uint32_t title_chars = GRAPHICS_ROW_CHARS - (right_chars ? right_chars + 1U : 0U);
    graphics_draw_line_chars((char *) title, 0, 0, len8(title, title_chars));
    if (right_chars) {
        graphics_draw_line_chars((char *) title_right, 0,
            (uint8_t) (128U - right_chars * GRAPHICS_CHAR_W), (uint8_t) right_chars);
    }
    graphics_draw_horizontal_line(0, 0, 128);

    if (count == 0) {
        graphics_draw_line_chars((char *) empty_msg, 3, LABEL_X,
            len8(empty_msg, LABEL_CHARS));
        display_update();
        return;
    }

    /* sliding window: keep the cursor in the middle when possible */
    uint32_t start = 0;
    if (count > LIST_VIEW_ROWS) {
        start = (index > LIST_VIEW_ROWS / 2U) ? index - LIST_VIEW_ROWS / 2U : 0U;
        if (start > count - LIST_VIEW_ROWS) {
            start = count - LIST_VIEW_ROWS;
        }
    }

    for (uint32_t r = 0; r < LIST_VIEW_ROWS && start + r < count; r++) {
        uint32_t i = start + r;
        uint8_t row = (uint8_t) (r + 1U);
        if (i == index) {
            graphics_draw_line_chars(">", row, CURSOR_X, 1);
        }
        buf[0] = '\0';
        label(i, buf, sizeof(buf));
        graphics_draw_line_chars(buf, row, LABEL_X, len8(buf, LABEL_CHARS));
    }
    display_update();
}

uint32_t list_view_up(uint32_t index, uint32_t count) {
    if (count == 0) {
        return 0;
    }
    return (index == 0) ? count - 1U : index - 1U;
}

uint32_t list_view_down(uint32_t index, uint32_t count) {
    if (count == 0) {
        return 0;
    }
    return (index + 1U >= count) ? 0U : index + 1U;
}

static void draw_centred(const char *s, uint8_t row) {
    uint8_t n = len8(s, GRAPHICS_ROW_CHARS);
    uint8_t x = (uint8_t) ((128U - n * GRAPHICS_CHAR_W) / 2U);
    graphics_draw_line_chars((char *) s, row, x, n);
}

void ui_confirm(const char *question, const char *subject, int yes_selected) {
    graphics_clear();
    draw_centred(question, 1);
    if (subject) {
        draw_centred(subject, 2);
    }
    const uint8_t x = 52;
    graphics_draw_line_chars("No", 4, x, 2);
    graphics_draw_line_chars("Yes", 5, x, 3);
    graphics_draw_line_chars(">", yes_selected ? 5 : 4,
        (uint8_t) (x - 2U * GRAPHICS_CHAR_W), 1);
    display_update();
}

void ui_message(const char *line1, const char *line2) {
    graphics_clear();
    if (line1) {
        draw_centred(line1, 3);
    }
    if (line2) {
        draw_centred(line2, 4);
    }
    display_update();
}
