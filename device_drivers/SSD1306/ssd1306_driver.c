#include "ssd1306_driver.h"
#include "peripherals/i2c.h"
#include "graphics_lib.h"
#include "peripherals/systick.h"

#define BIT(x) (1U << (x))

uint8_t display_buf[DISPLAY_BYTE_SIZE];;  /* 8 for the control byte */

#define FILETYPE_PX_OFFSET (12)
#define FILENAME_PX_OFFSET (24)

/* Restrict GDDRAM writes to columns 0-127 of pages first..last. In
    horizontal addressing mode the write pointer then wraps inside this window,
    so the next data bytes land exactly there. */
static void set_window(uint8_t first_page, uint8_t last_page) {
    uint8_t cmd[] = {
        0x80, 0x21, 0x80, 0x00, 0x80, 0x7F,             /* column 0..127 */
        0x80, 0x22, 0x80, first_page, 0x80, last_page   /* page range */
    };
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, cmd, sizeof(cmd));
}

void display_update() {
    /* reset the window: a previous display_update_page() narrowed it. */
    set_window(0, 7);
    display_buf[0] = 0x40;      /* data bytes only */

    /* TODO: Refactor this to make use of DMA */
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, display_buf, DISPLAY_BYTE_SIZE);
}

/* Send a single 128-byte page (~1/8 of the full update time). Fast enough to
    call during audio playback without starving the DMA. */
void display_update_page(uint8_t page) {
    if (page > 7) {
        return;
    }
    set_window(page, page);

    /* The I2C payload must start with the 0x40 data control byte. Borrow the
        byte just before this page's data (the last byte of the previous page,
        or display_buf[0] for page 0) instead of copying 128 bytes. */
    uint8_t *start = &display_buf[page * 128U];
    uint8_t saved = *start;
    *start = 0x40;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, start, 128U + 1U);
    *start = saved;
}

void display_init() {
    uint8_t buflen = 4;
    uint8_t data[buflen];

    /* 100ms delay to give display ample time to ramp up voltage. */
    delay(100);

    /* SET MUX RATIO */
    data[0] = 0x80;      /* command and no continuation. */
    data[1] = 0xA8;
    data[2] = 0x80;
    data[3] = 0x3F;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* SET MEM ADDRESSING MODE */
    data[1] = 0x20;
    data[3] = 0x00;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* SET DISPLAY OFFSET */
    /* 0x00 */
    data[1] = 0xD3;
    /* 0x00 */ 
    data[3] = 0x00;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* SET DISPLAY START LINE */
    data[1] = 0x40;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);

    /* SET SEGMENT RE-MAP */
    data[1] = 0xA0;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);

    /* SET COM OUTPUT SCAN DIRECTION */
    data[1] = 0xC0;     /* C0/C8*/
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);

    /* SET COM PINS HW CONFIGS */
    data[1] = 0xDA;
    data[3] = 0x12;     /* apparently alternating fixes it? but the datasheet's
                            diagram and the actual result has a discrepancy. */
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* SET CONTRAST CONTROL */
    data[1] = 0x81;
    data[3] = 0x7F;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* DISABLE ENTIRE DISPLAY ON */
    data[1] = 0xA4;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);

    /* SET NORMAL DISPLAY */
    data[1] = 0xA6;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);

    /* SET OSC FREQUENCY */
    data[1] = 0xD5;
    data[3] = 0x80;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4); /* around 117 fps */

    /* ENABLE CHARGE PUMP REGULATOR */
    data[1] = 0x8D;
    data[3] = 0x14;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 4);

    /* DISPLAY ON */
    data[1] = 0xAF;
    i2c_transmit(I2C1, DISPLAY_I2C_ADDR, data, 2);
}
