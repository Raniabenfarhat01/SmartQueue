/* ui.h - small immediate-mode widget toolkit on top of raylib.
 *
 * Every frame the screens call the widget functions; a widget draws itself
 * and returns what happened (clicked, Enter pressed, ...). There is no
 * retained widget tree: the program state lives in the screens.
 *
 * Input goes through this module, so a test script can replace the mouse
 * and the keyboard (SQ_UI_SCRIPT, see tests/gui_scenario.txt): it clicks
 * widgets by their label, types text, checks that a text is on screen and
 * saves screenshots. */
#ifndef SQ_UI_H
#define SQ_UI_H

#include <stdbool.h>
#include "raylib.h"

/* ---- theme (same palette as the former web version) ---- */
#define COL_BRAND      (Color){ 13, 148, 136, 255 }    /* teal */
#define COL_BRAND_1    (Color){ 14, 165, 164, 255 }
#define COL_BRAND_2    (Color){ 34, 197, 94, 255 }     /* green */
#define COL_BRAND_SOFT (Color){ 230, 247, 244, 255 }
#define COL_ACCENT     (Color){ 249, 115, 98, 255 }    /* coral */
#define COL_BG         (Color){ 245, 248, 247, 255 }
#define COL_SURFACE    (Color){ 255, 255, 255, 255 }
#define COL_TEXT       (Color){ 23, 48, 44, 255 }
#define COL_MUTED      (Color){ 95, 116, 113, 255 }
#define COL_BORDER     (Color){ 226, 235, 232, 255 }
#define COL_DANGER     (Color){ 214, 69, 61, 255 }
#define COL_DANGER_SOFT (Color){ 253, 236, 234, 255 }
#define COL_OK         (Color){ 21, 146, 74, 255 }
#define COL_OK_SOFT    (Color){ 227, 246, 234, 255 }
#define COL_WARN       (Color){ 178, 106, 0, 255 }
#define COL_WARN_SOFT  (Color){ 255, 244, 220, 255 }

typedef enum { W_REGULAR = 0, W_BOLD = 1 } FontWeight;

typedef enum {
    BTN_PRIMARY,     /* filled teal */
    BTN_SECONDARY,   /* outlined */
    BTN_DANGER,      /* outlined red */
    BTN_GHOST,       /* text only */
    BTN_LIGHT        /* white, on the coloured header */
} ButtonStyle;

#define UI_FIELD_MAX 256

typedef struct {
    char text[UI_FIELD_MAX];   /* UTF-8 */
    int len;                   /* bytes */
    int cursor;                /* byte offset */
    int max_chars;             /* 0 = UI_FIELD_MAX - 1 bytes */
    bool password;             /* masked, with a show/hide button */
    bool reveal;
    bool digits_only;
} TextField;

/* ---- life cycle ---- */
/* Call after InitWindow. script = NULL for normal use. */
void ui_init(const char *script_path, const char *shot_dir);
void ui_shutdown(void);
/* Reads the input of this frame. Returns false when the app must quit. */
bool ui_begin_frame(void);
/* Call just before EndDrawing (handles Tab focus, cursor, screenshots). */
void ui_end_frame(void);
/* Exit status of the test script (0 = every step passed). */
int  ui_script_status(void);
bool ui_scripted(void);

/* ---- text ---- */
void    ui_text(const char *s, float x, float y, int size, FontWeight w, Color c);
Vector2 ui_measure(const char *s, int size, FontWeight w);
void    ui_text_centered(const char *s, Rectangle r, int size, FontWeight w, Color c);
/* Word-wrapped paragraph; returns the height used. */
float   ui_text_wrapped(const char *s, float x, float y, float max_w, int size,
                        FontWeight w, Color c);
/* Copies s into out (cap bytes), cut with "…" so that it fits in max_w. */
void    ui_ellipsize(const char *s, float max_w, int size, FontWeight w,
                     char *out, int cap);

/* ---- shapes ---- */
void ui_rrect(Rectangle r, float radius, Color c);
void ui_rrect_lines(Rectangle r, float radius, float thick, Color c);
void ui_card(Rectangle r);                     /* white card with shadow */
/* Pill with text; returns its width. */
float ui_chip(const char *text, float x, float y, Color fg, Color bg);

/* ---- widgets ---- */
/* The label may end with "##id" to make it unique (the id part is hidden). */
bool ui_button(const char *label, Rectangle r, ButtonStyle style, bool enabled);
/* Returns true when Enter is pressed in the focused field. */
bool ui_textfield(const char *id, TextField *f, Rectangle r, const char *placeholder);
void ui_field_set(TextField *f, const char *text);
void ui_field_clear(TextField *f);
void ui_focus(const char *id);
bool ui_is_focused(const char *id);
/* Segmented control; returns the selected index. */
int  ui_segmented(const char *const *labels, int n, int selected, Rectangle r);
bool ui_hovered(Rectangle r);
bool ui_clicked(const char *id, Rectangle r);  /* clickable zone */

/* Scrollable area: content drawn between begin/end is clipped. The offset
 * to add to y coordinates is returned by begin. */
float ui_scroll_begin(const char *id, Rectangle view, float content_h);
void  ui_scroll_end(void);

/* Seconds since start (scripted runs use a fixed 1/60 s per frame). */
double ui_time(void);

#endif
