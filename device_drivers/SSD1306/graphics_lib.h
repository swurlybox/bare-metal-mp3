#ifndef GRAPHICS_LIB_H
#define GRAPHICS_LIB_H

#include <stdint.h>

/* Each character is 5px wide plus a 1px gap: 21 characters per row. */
#define GRAPHICS_CHAR_W     (6U)
#define GRAPHICS_ROW_CHARS  (21U)
#define GRAPHICS_ROWS       (8U)

/* Icon glyphs, drawn by the normal text functions. These are control codes,
    so concatenate rather than append letters: GLYPH_LOOP "A", not "\x05A"
    (which C would read as the single hex escape \x5A). */
#define GLYPH_FIRST     ('\x01')
#define GLYPH_PLAY      "\x01"
#define GLYPH_PAUSE     "\x02"
#define GLYPH_PREV      "\x03"
#define GLYPH_NEXT      "\x04"
#define GLYPH_LOOP      "\x05"
#define GLYPH_LAST      ('\x05')

/* relies on null-terminator as end symbol. */
void graphics_draw_chars(char *str);

/* specify row, buflen, str, does not wrap to next line
    start is px granularity, while buflen refers to the number of chars
    in the str.
*/
void graphics_draw_line_chars(
    char *str, uint8_t row, uint8_t start, uint8_t buflen);

/* where start and len have 1 pixel granularity. */
void graphics_draw_horizontal_line(uint8_t row, uint8_t start, uint8_t len);

/* zeros out the display buffer. */
void graphics_clear(void);

/* where start is the y-offset in pixel from the top */
void graphics_draw_vertical_dotted_line(uint8_t col, uint8_t start, 
    uint8_t len);

/* XOR (invert) len pixels of a row starting at pixel start: highlights. */
void graphics_invert(uint8_t row, uint8_t start, uint8_t len);

/* zero a single row (8px page) of the display buffer. */
void graphics_clear_row(uint8_t row);

#endif
