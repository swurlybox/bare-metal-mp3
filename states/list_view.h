/* Shared list screen: a title row plus a 7-row sliding window with a '>'
    cursor, the same look as the filesystem browser. Labels are pulled through
    a callback so callers never have to hold the whole list in RAM. */
#ifndef LIST_VIEW_H
#define LIST_VIEW_H

#include <stdint.h>
#include <stddef.h>

#define LIST_VIEW_ROWS      (7U)
#define LIST_VIEW_LABEL_MAX (21U)   /* 20 visible chars + NUL */

/* Write the label for item i into out (at most len bytes incl. NUL). */
typedef void (*list_label_fn)(uint32_t i, char *out, size_t len);

/* Redraw the whole screen and push it to the display.
    title_right (may be NULL) is right-aligned on the title row.
    empty_msg is shown when count == 0. */
void list_view_draw(const char *title, const char *title_right,
    uint32_t count, uint32_t index, list_label_fn label,
    const char *empty_msg);

/* Move a list cursor up/down with wrap-around. */
uint32_t list_view_up(uint32_t index, uint32_t count);
uint32_t list_view_down(uint32_t index, uint32_t count);

/* Full-screen message (one or two centred lines), pushed immediately. */
void ui_message(const char *line1, const char *line2);

/* Confirmation screen: question and subject (e.g. a name) centred, then
    "No" / "Yes" with a '>' on the selected one. */
void ui_confirm(const char *question, const char *subject, int yes_selected);

#endif
