/* ui.c - immediate-mode widgets, fonts, input and the GUI test driver */
#include "ui.h"

/* from raylib's rlgl module (part of libraylib): draws the pending batch */
void rlDrawRenderBatchActive(void);

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* fonts: one atlas per (size, weight), loaded on first use           */

#define FONT_SLOTS 24

typedef struct { int size; FontWeight w; Font font; } FontSlot;

static FontSlot g_fonts[FONT_SLOTS];
static int g_n_fonts;
static int *g_codepoints;
static int g_n_codepoints;
static char g_font_path[2][512];

static void build_codepoints(void)
{
    static const int extra[] = {
        0x0152, 0x0153, 0x2013, 0x2014, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026,
        0x20AC, 0x2190, 0x2192, 0x2713, 0x2715, 0x25CF
    };
    int i, n = 0;
    g_codepoints = malloc(sizeof(int) * (95 + 96 + sizeof(extra) / sizeof(extra[0])));
    if (g_codepoints == NULL) return;
    for (i = 32; i < 127; i++) g_codepoints[n++] = i;          /* ASCII */
    for (i = 160; i < 256; i++) g_codepoints[n++] = i;         /* Latin-1: é è à ç ... */
    for (i = 0; i < (int)(sizeof(extra) / sizeof(extra[0])); i++) g_codepoints[n++] = extra[i];
    g_n_codepoints = n;
}

static void find_font_files(void)
{
    static const char *names[2] = { "DejaVuSans.ttf", "DejaVuSans-Bold.ttf" };
    int w;
    for (w = 0; w < 2; w++) {
        const char *candidates[3];
        int k;
        candidates[0] = TextFormat("%sassets/%s", GetApplicationDirectory(), names[w]);
        g_font_path[w][0] = '\0';
        if (FileExists(candidates[0])) {
            snprintf(g_font_path[w], sizeof(g_font_path[w]), "%s", candidates[0]);
            continue;
        }
        candidates[1] = TextFormat("assets/%s", names[w]);
        candidates[2] = TextFormat("/usr/share/fonts/truetype/dejavu/%s", names[w]);
        for (k = 1; k < 3; k++) {
            if (FileExists(candidates[k])) {
                snprintf(g_font_path[w], sizeof(g_font_path[w]), "%s", candidates[k]);
                break;
            }
        }
        if (g_font_path[w][0] == '\0')
            TraceLog(LOG_WARNING, "SmartQueue: %s not found, accents will not display", names[w]);
    }
}

static Font font_for(int size, FontWeight w)
{
    int i;
    Font f;
    for (i = 0; i < g_n_fonts; i++)
        if (g_fonts[i].size == size && g_fonts[i].w == w) return g_fonts[i].font;
    if (g_font_path[w][0] == '\0' || g_n_fonts == FONT_SLOTS) return GetFontDefault();
    f = LoadFontEx(g_font_path[w], size, g_codepoints, g_n_codepoints);
    if (f.texture.id == 0) return GetFontDefault();
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    g_fonts[g_n_fonts].size = size;
    g_fonts[g_n_fonts].w = w;
    g_fonts[g_n_fonts].font = f;
    g_n_fonts++;
    return f;
}

/* ------------------------------------------------------------------ */
/* input of the current frame (real or scripted)                      */

typedef struct {
    Vector2 mouse;
    bool pressed;
    float wheel;
    int chars[256];
    int n_chars;
    bool enter, tab, shift, back, del, left, right, home, end, esc, paste;
    bool word_back;          /* Ctrl+Backspace: delete the previous word */
    bool clear;              /* scripted: empty the focused field */
} Input;

static Input g_in;

/* widgets seen this frame / previous frame (for script clicks) */
#define MAX_WIDGETS 256
typedef struct { char label[128]; Rectangle r; bool enabled; } WidgetRec;
static WidgetRec g_widgets[2][MAX_WIDGETS];
static int g_n_widgets[2];
static int g_cur;                       /* index of the current frame buffer */

/* texts drawn this frame / previous frame (for "expect") */
#define TEXT_LOG 65536
static char g_textlog[2][TEXT_LOG];
static size_t g_textlog_len[2];

static void register_widget(const char *label, Rectangle r, bool enabled)
{
    WidgetRec *w;
    if (g_n_widgets[g_cur] >= MAX_WIDGETS) return;
    w = &g_widgets[g_cur][g_n_widgets[g_cur]++];
    snprintf(w->label, sizeof(w->label), "%s", label);
    w->r = r;
    w->enabled = enabled;
}

static void log_text(const char *s)
{
    size_t len = strlen(s), used = g_textlog_len[g_cur];
    char *buf = g_textlog[g_cur];
    if (used >= TEXT_LOG || len >= TEXT_LOG - used - 2) return;
    memcpy(buf + used, s, len);
    used += len;
    buf[used++] = '\n';
    buf[used] = '\0';
    g_textlog_len[g_cur] = used;
}

/* focus and keyboard navigation */
static char g_focus[64];
static char g_fields[2][32][64];        /* text fields in drawing order */
static int g_n_fields[2];
static bool g_click_on_field;
static int g_want_cursor;
static int g_cursor_now = -1;

/* clipping (scroll areas): clicks outside the visible part are ignored */
static Rectangle g_clip;
static bool g_clipping;

/* ------------------------------------------------------------------ */
/* test script                                                        */

typedef struct {
    char **lines;
    int n, pc;
    int wait;               /* frames left for "wait" */
    int tries;              /* frames spent on the current step */
    int timeout;            /* frames before "click"/"expect" fail */
    int failures, steps;
    bool quit;
    char shot[256];         /* screenshot to take at the end of the frame */
    long frame;
} Script;

static Script g_script;
static bool g_scripted;
static char g_shot_dir[400] = ".";

static void script_load(const char *path)
{
    char *data = LoadFileText(path);
    char *p, *nl;
    int cap = 0;
    if (data == NULL) {
        fprintf(stderr, "GUI TEST: cannot read %s\n", path);
        g_script.failures = 1;
        g_script.quit = true;
        return;
    }
    for (p = data; *p; p = nl + 1) {
        nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            size_t len = strlen(p);
            while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) p[--len] = '\0';
            if (g_script.n == cap) {
                cap = cap ? cap * 2 : 64;
                g_script.lines = realloc(g_script.lines, sizeof(char *) * (size_t)cap);
            }
            g_script.lines[g_script.n] = malloc(len + 1);
            memcpy(g_script.lines[g_script.n], p, len + 1);
            g_script.n++;
        }
        if (nl == NULL) break;
    }
    UnloadFileText(data);
}

static void script_fail(const char *what)
{
    fprintf(stderr, "GUI TEST FAIL step %d (%s): %s\n", g_script.pc + 1,
            g_script.lines[g_script.pc], what);
    g_script.failures++;
}

static const WidgetRec *find_widget(const char *label)
{
    int prev = 1 - g_cur, i;
    const char *hash;
    for (i = 0; i < g_n_widgets[prev]; i++)
        if (strcmp(g_widgets[prev][i].label, label) == 0) return &g_widgets[prev][i];
    /* also accept the visible part of "label##id" */
    for (i = 0; i < g_n_widgets[prev]; i++) {
        hash = strstr(g_widgets[prev][i].label, "##");
        if (hash && (size_t)(hash - g_widgets[prev][i].label) == strlen(label) &&
            strncmp(g_widgets[prev][i].label, label, strlen(label)) == 0)
            return &g_widgets[prev][i];
    }
    return NULL;
}

static bool screen_has_text(const char *s)
{
    return strstr(g_textlog[1 - g_cur], s) != NULL;
}

/* exact match of one drawn string */
static bool screen_has_line(const char *s)
{
    const char *log = g_textlog[1 - g_cur], *p = log;
    size_t len = strlen(s);
    while ((p = strstr(p, s)) != NULL) {
        if ((p == log || p[-1] == '\n') && p[len] == '\n') return true;
        p++;
    }
    return false;
}

static void type_utf8(const char *s)
{
    int size;
    while (*s && g_in.n_chars < 256) {
        int cp = GetCodepointNext(s, &size);
        g_in.chars[g_in.n_chars++] = cp;
        s += size;
    }
}

/* Runs script steps until one needs a new frame. */
static void script_step(void)
{
    g_script.frame++;
    if (g_script.wait > 0) { g_script.wait--; return; }
    while (g_script.pc < g_script.n && !g_script.quit) {
        char cmd[32] = "", *arg;
        const char *line = g_script.lines[g_script.pc];
        size_t k = 0;
        while (line[k] && line[k] != ' ' && k < sizeof(cmd) - 1) { cmd[k] = line[k]; k++; }
        cmd[k] = '\0';
        arg = (char *)line + k;
        while (*arg == ' ') arg++;

        if (g_script.tries == 0) g_script.steps++;
        if (strcmp(cmd, "wait") == 0) {
            g_script.wait = atoi(arg);
            g_script.pc++;
            return;
        } else if (strcmp(cmd, "timeout") == 0) {
            g_script.timeout = atoi(arg);
            g_script.pc++;
        } else if (strcmp(cmd, "click") == 0) {
            const WidgetRec *w = find_widget(arg);
            if (w != NULL && w->enabled) {
                g_in.mouse = (Vector2){ w->r.x + w->r.width / 2, w->r.y + w->r.height / 2 };
                g_in.pressed = true;
                g_script.pc++;
                g_script.tries = 0;
                g_script.wait = 1;          /* let the layout settle */
                return;
            }
            if (++g_script.tries > g_script.timeout) {
                script_fail(w ? "widget is disabled" : "no such widget on screen");
                g_script.pc++;
                g_script.tries = 0;
            }
            return;
        } else if (strcmp(cmd, "type") == 0) {
            type_utf8(arg);
            g_script.pc++;
            g_script.wait = 1;
            return;
        } else if (strcmp(cmd, "key") == 0) {
            if (strcmp(arg, "ENTER") == 0) g_in.enter = true;
            else if (strcmp(arg, "TAB") == 0) g_in.tab = true;
            else if (strcmp(arg, "SHIFT_TAB") == 0) g_in.tab = g_in.shift = true;
            else if (strcmp(arg, "BACKSPACE") == 0) g_in.back = true;
            else if (strcmp(arg, "ESCAPE") == 0) g_in.esc = true;
            else if (strcmp(arg, "CLEAR") == 0) g_in.clear = true;
            else script_fail("unknown key");
            g_script.pc++;
            g_script.wait = 1;
            return;
        } else if (strcmp(cmd, "expect") == 0) {
            if (screen_has_text(arg)) {
                g_script.pc++;
                g_script.tries = 0;
                continue;
            }
            if (++g_script.tries > g_script.timeout) {
                script_fail("text not on screen");
                g_script.pc++;
                g_script.tries = 0;
            }
            return;
        } else if (strcmp(cmd, "expect_not") == 0) {
            if (screen_has_text(arg)) script_fail("text should not be on screen");
            g_script.pc++;
        } else if (strcmp(cmd, "expect_not_line") == 0) {
            if (screen_has_line(arg)) script_fail("text should not be on screen");
            g_script.pc++;
        } else if (strcmp(cmd, "expect_line") == 0) {
            if (!screen_has_line(arg)) script_fail("exact text not on screen");
            g_script.pc++;
        } else if (strcmp(cmd, "expect_no_widget") == 0) {
            if (find_widget(arg) != NULL) script_fail("widget should not be on screen");
            g_script.pc++;
        } else if (strcmp(cmd, "expect_disabled") == 0) {
            const WidgetRec *w = find_widget(arg);
            if (w == NULL || w->enabled) script_fail("widget missing or enabled");
            g_script.pc++;
        } else if (strcmp(cmd, "shot") == 0) {
            snprintf(g_script.shot, sizeof(g_script.shot), "%s", arg);
            g_script.pc++;
            return;
        } else if (strcmp(cmd, "quit") == 0) {
            g_script.quit = true;
            return;
        } else {
            script_fail("unknown command");
            g_script.pc++;
        }
    }
    if (g_script.pc >= g_script.n) g_script.quit = true;
}

bool ui_scripted(void) { return g_scripted; }

int ui_script_status(void)
{
    if (!g_scripted) return 0;
    printf("GUI scenario: %d steps, %d failure(s)\n", g_script.steps, g_script.failures);
    return g_script.failures ? 1 : 0;
}

double ui_time(void)
{
    return g_scripted ? (double)g_script.frame / 60.0 : GetTime();
}

/* ------------------------------------------------------------------ */
/* life cycle                                                         */

void ui_init(const char *script_path, const char *shot_dir)
{
    build_codepoints();
    find_font_files();
    memset(&g_script, 0, sizeof(g_script));
    g_script.timeout = 240;
    if (shot_dir && shot_dir[0]) snprintf(g_shot_dir, sizeof(g_shot_dir), "%s", shot_dir);
    if (script_path && script_path[0]) {
        g_scripted = true;
        script_load(script_path);
    }
}

void ui_shutdown(void)
{
    int i;
    for (i = 0; i < g_n_fonts; i++) UnloadFont(g_fonts[i].font);
    g_n_fonts = 0;
    for (i = 0; i < g_script.n; i++) free(g_script.lines[i]);
    free(g_script.lines);
    free(g_codepoints);
}

bool ui_begin_frame(void)
{
    int c;
    bool ctrl;

    /* swap the per-frame buffers */
    g_cur = 1 - g_cur;
    g_n_widgets[g_cur] = 0;
    g_textlog_len[g_cur] = 0;
    g_textlog[g_cur][0] = '\0';
    g_n_fields[g_cur] = 0;
    g_click_on_field = false;
    g_want_cursor = MOUSE_CURSOR_DEFAULT;
    g_clipping = false;

    memset(&g_in, 0, sizeof(g_in));
    if (g_scripted) {
        static Vector2 last_mouse = { -100, -100 };
        g_in.mouse = last_mouse;
        script_step();
        last_mouse = g_in.mouse;
        return !g_script.quit && !WindowShouldClose();
    }

    g_in.mouse = GetMousePosition();
    g_in.pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    g_in.wheel = GetMouseWheelMove();
    while ((c = GetCharPressed()) != 0 && g_in.n_chars < 256) g_in.chars[g_in.n_chars++] = c;
    ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ||
           IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
    g_in.enter = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
    g_in.tab = IsKeyPressed(KEY_TAB) || IsKeyPressedRepeat(KEY_TAB);
    g_in.shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    g_in.back = IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE);
    g_in.del = IsKeyPressed(KEY_DELETE) || IsKeyPressedRepeat(KEY_DELETE);
    g_in.left = IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT);
    g_in.right = IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT);
    g_in.home = IsKeyPressed(KEY_HOME);
    g_in.end = IsKeyPressed(KEY_END);
    g_in.esc = IsKeyPressed(KEY_ESCAPE);
    g_in.paste = ctrl && IsKeyPressed(KEY_V);
    g_in.word_back = ctrl && g_in.back;
    return !WindowShouldClose();
}

void ui_end_frame(void)
{
    int i, n = g_n_fields[g_cur];

    /* Tab / Shift+Tab move the focus between the text fields */
    if (g_in.tab && n > 0) {
        int at = -1;
        for (i = 0; i < n; i++) if (strcmp(g_fields[g_cur][i], g_focus) == 0) at = i;
        at = at < 0 ? 0 : (at + (g_in.shift ? n - 1 : 1)) % n;
        snprintf(g_focus, sizeof(g_focus), "%s", g_fields[g_cur][at]);
    }
    /* a click anywhere else removes the focus */
    if (g_in.pressed && !g_click_on_field) g_focus[0] = '\0';

    if (!g_scripted && g_want_cursor != g_cursor_now) {
        SetMouseCursor(g_want_cursor);
        g_cursor_now = g_want_cursor;
    }
    if (g_script.shot[0]) {
        Image img;
        rlDrawRenderBatchActive();          /* the last shapes are still batched */
        img = LoadImageFromScreen();
        const char *path;
        /* with a display scale factor the buffer read is larger than the
         * window: keep the part that was drawn (bottom-left corner) */
        if (img.width > GetRenderWidth() || img.height > GetRenderHeight())
            ImageCrop(&img, (Rectangle){ 0, (float)(img.height - GetRenderHeight()),
                                         (float)GetRenderWidth(), (float)GetRenderHeight() });
        path = TextFormat("%s/%s.png", g_shot_dir, g_script.shot);
        if (!ExportImage(img, path)) script_fail("screenshot not written");
        UnloadImage(img);
        g_script.shot[0] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* text                                                               */

#define SPACING(size) ((float)(size) / 40.0f)

void ui_text(const char *s, float x, float y, int size, FontWeight w, Color c)
{
    log_text(s);
    DrawTextEx(font_for(size, w), s, (Vector2){ roundf(x), roundf(y) }, (float)size,
               SPACING(size), c);
}

Vector2 ui_measure(const char *s, int size, FontWeight w)
{
    return MeasureTextEx(font_for(size, w), s, (float)size, SPACING(size));
}

void ui_text_centered(const char *s, Rectangle r, int size, FontWeight w, Color c)
{
    Vector2 m = ui_measure(s, size, w);
    ui_text(s, r.x + (r.width - m.x) / 2, r.y + (r.height - m.y) / 2, size, w, c);
}

float ui_text_wrapped(const char *s, float x, float y, float max_w, int size,
                      FontWeight w, Color c)
{
    char line[512], trial[512];
    const char *p = s;
    float line_h = (float)size * 1.35f, yy = y;
    size_t ll = 0;

    line[0] = '\0';
    while (*p) {
        const char *word;
        size_t wl = 0;
        while (*p == ' ') p++;
        word = p;
        while (p[wl] && p[wl] != ' ') wl++;
        p += wl;
        if (wl == 0) break;
        if (wl > sizeof(trial) / 2) wl = sizeof(trial) / 2;     /* absurdly long word */
        /* trial = line + " " + word */
        if (ll + 1 + wl < sizeof(trial)) {
            memcpy(trial, line, ll);
            if (ll) trial[ll] = ' ';
            memcpy(trial + ll + (ll ? 1 : 0), word, wl);
            trial[ll + (ll ? 1 : 0) + wl] = '\0';
        }
        if (ll > 0 && (ll + 1 + wl >= sizeof(trial) || ui_measure(trial, size, w).x > max_w)) {
            ui_text(line, x, yy, size, w, c);           /* line full: start a new one */
            yy += line_h;
            memcpy(line, word, wl);
            line[wl] = '\0';
            ll = wl;
        } else {
            ll = strlen(trial);
            memcpy(line, trial, ll + 1);
        }
    }
    if (ll > 0) { ui_text(line, x, yy, size, w, c); yy += line_h; }
    return yy - y;
}

void ui_ellipsize(const char *s, float max_w, int size, FontWeight w, char *out, int cap)
{
    int len;
    snprintf(out, (size_t)cap, "%s", s);
    if (ui_measure(out, size, w).x <= max_w) return;
    len = (int)strlen(out);
    while (len > 0) {
        len--;
        while (len > 0 && ((unsigned char)out[len] & 0xC0) == 0x80) len--;  /* UTF-8 */
        out[len] = '\0';
        if (len + 4 < cap) {
            char tmp[512];
            snprintf(tmp, sizeof(tmp), "%s…", out);
            if (ui_measure(tmp, size, w).x <= max_w) {
                snprintf(out, (size_t)cap, "%s", tmp);
                return;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* shapes                                                             */

static float roundness(Rectangle r, float radius)
{
    float m = r.width < r.height ? r.width : r.height;
    if (m <= 0) return 0;
    radius = radius * 2 / m;
    return radius > 1 ? 1 : radius;
}

void ui_rrect(Rectangle r, float radius, Color c)
{
    DrawRectangleRounded(r, roundness(r, radius), 12, c);
}

void ui_rrect_lines(Rectangle r, float radius, float thick, Color c)
{
    DrawRectangleRoundedLinesEx(r, roundness(r, radius), 12, thick, c);
}

void ui_card(Rectangle r)
{
    int i;
    for (i = 3; i >= 1; i--) {
        Rectangle s = { r.x - (float)i, r.y + (float)(2 * i), r.width + (float)(2 * i),
                        r.height + (float)i };
        ui_rrect(s, 18 + (float)i, (Color){ 16, 60, 52, (unsigned char)(6 + 2 * (3 - i)) });
    }
    ui_rrect(r, 18, COL_SURFACE);
    ui_rrect_lines(r, 18, 1, COL_BORDER);
}

float ui_chip(const char *text, float x, float y, Color fg, Color bg)
{
    Vector2 m = ui_measure(text, 14, W_BOLD);
    Rectangle r = { x, y, m.x + 22, 26 };
    ui_rrect(r, 13, bg);
    ui_text(text, x + 11, y + (26 - m.y) / 2, 14, W_BOLD, fg);
    return r.width;
}

/* ------------------------------------------------------------------ */
/* widgets                                                            */

bool ui_hovered(Rectangle r)
{
    if (g_clipping && !CheckCollisionPointRec(g_in.mouse, g_clip)) return false;
    return CheckCollisionPointRec(g_in.mouse, r);
}

bool ui_clicked(const char *id, Rectangle r)
{
    bool hot;
    if (g_clipping && !CheckCollisionRecs(r, g_clip)) return false;   /* scrolled away */
    register_widget(id, r, true);
    hot = ui_hovered(r);
    if (hot) g_want_cursor = MOUSE_CURSOR_POINTING_HAND;
    return hot && g_in.pressed;
}

static void visible_label(const char *label, char *out, size_t cap)
{
    const char *hash = strstr(label, "##");
    size_t len = hash ? (size_t)(hash - label) : strlen(label);
    if (len >= cap) len = cap - 1;
    memcpy(out, label, len);
    out[len] = '\0';
}

static Color mix(Color a, Color b, float t)
{
    return (Color){ (unsigned char)(a.r + (b.r - a.r) * t), (unsigned char)(a.g + (b.g - a.g) * t),
                    (unsigned char)(a.b + (b.b - a.b) * t), (unsigned char)(a.a + (b.a - a.a) * t) };
}

bool ui_button(const char *label, Rectangle r, ButtonStyle style, bool enabled)
{
    char text[128];
    bool visible = !g_clipping || CheckCollisionRecs(r, g_clip);
    bool hot = enabled && visible && ui_hovered(r);
    Color bg = BLANK, fg = COL_TEXT, border = BLANK;

    if (visible) register_widget(label, r, enabled);
    visible_label(label, text, sizeof(text));
    switch (style) {
    case BTN_PRIMARY:
        bg = hot ? mix(COL_BRAND, BLACK, 0.12f) : COL_BRAND;
        fg = WHITE;
        break;
    case BTN_SECONDARY:
        bg = hot ? COL_BRAND_SOFT : COL_SURFACE;
        fg = COL_BRAND;
        border = mix(COL_BRAND, WHITE, 0.55f);
        break;
    case BTN_DANGER:
        bg = hot ? COL_DANGER_SOFT : COL_SURFACE;
        fg = COL_DANGER;
        border = mix(COL_DANGER, WHITE, 0.55f);
        break;
    case BTN_GHOST:
        bg = hot ? COL_BRAND_SOFT : BLANK;
        fg = COL_BRAND;
        break;
    case BTN_LIGHT:
        bg = hot ? (Color){ 255, 255, 255, 235 } : WHITE;
        fg = COL_BRAND;
        break;
    }
    if (!enabled) {
        bg = style == BTN_PRIMARY ? mix(COL_BRAND, COL_BG, 0.6f) : bg;
        fg = style == BTN_PRIMARY ? (Color){ 255, 255, 255, 220 } : mix(fg, COL_BG, 0.55f);
        border = mix(border, COL_BG, 0.5f);
    }
    if (bg.a) ui_rrect(r, 10, bg);
    if (border.a) ui_rrect_lines(r, 10, 1.5f, border);
    ui_text_centered(text, r, 16, W_BOLD, fg);
    if (hot) g_want_cursor = MOUSE_CURSOR_POINTING_HAND;
    return hot && g_in.pressed;
}

/* ---- text fields ---- */

void ui_focus(const char *id) { snprintf(g_focus, sizeof(g_focus), "%s", id); }
bool ui_is_focused(const char *id) { return strcmp(g_focus, id) == 0; }

void ui_field_clear(TextField *f)
{
    f->text[0] = '\0';
    f->len = f->cursor = 0;
}

void ui_field_set(TextField *f, const char *text)
{
    snprintf(f->text, sizeof(f->text), "%s", text);
    f->len = f->cursor = (int)strlen(f->text);
}

static int count_codepoints(const char *s)
{
    int n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

static void field_insert(TextField *f, int cp)
{
    int size;
    const char *u;
    int max = f->max_chars > 0 ? f->max_chars : UI_FIELD_MAX - 1;
    if (cp < 32 || cp == 127) return;
    if (f->digits_only && (cp < '0' || cp > '9')) return;
    if (count_codepoints(f->text) >= max) return;
    u = CodepointToUTF8(cp, &size);
    if (f->len + size >= UI_FIELD_MAX) return;
    memmove(f->text + f->cursor + size, f->text + f->cursor, (size_t)(f->len - f->cursor + 1));
    memcpy(f->text + f->cursor, u, (size_t)size);
    f->len += size;
    f->cursor += size;
}

static int prev_boundary(const TextField *f, int pos)
{
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)f->text[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

static int next_boundary(const TextField *f, int pos)
{
    if (pos >= f->len) return f->len;
    pos++;
    while (pos < f->len && ((unsigned char)f->text[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static void field_delete(TextField *f, int from, int to)
{
    if (from >= to) return;
    memmove(f->text + from, f->text + to, (size_t)(f->len - to + 1));
    f->len -= to - from;
    f->cursor = from;
}

static void field_edit(TextField *f)
{
    int i;
    if (g_in.clear) ui_field_clear(f);
    for (i = 0; i < g_in.n_chars; i++) field_insert(f, g_in.chars[i]);
    if (g_in.word_back) {
        int at = f->cursor;
        while (at > 0 && f->text[at - 1] == ' ') at--;
        while (at > 0 && f->text[at - 1] != ' ') at--;
        field_delete(f, at, f->cursor);
    } else if (g_in.back) {
        field_delete(f, prev_boundary(f, f->cursor), f->cursor);
    }
    if (g_in.del) {
        int to = next_boundary(f, f->cursor);
        int at = f->cursor;
        field_delete(f, at, to);
    }
    if (g_in.left) f->cursor = prev_boundary(f, f->cursor);
    if (g_in.right) f->cursor = next_boundary(f, f->cursor);
    if (g_in.home) f->cursor = 0;
    if (g_in.end) f->cursor = f->len;
    if (g_in.paste) {
        const char *clip = GetClipboardText();
        int size;
        while (clip && *clip) {
            int cp = GetCodepointNext(clip, &size);
            if (cp != '\n' && cp != '\r') field_insert(f, cp == '\t' ? ' ' : cp);
            clip += size;
        }
    }
}

/* Text actually displayed (bullets for a masked password). */
static void field_display(const TextField *f, int upto, char *out, size_t cap)
{
    if (f->password && !f->reveal) {
        size_t o = 0;
        int i;
        for (i = 0; i < upto && i < f->len; i++) {
            if (((unsigned char)f->text[i] & 0xC0) == 0x80) continue;
            if (o + 4 >= cap) break;
            memcpy(out + o, "\xE2\x80\xA2", 3);            /* U+2022 bullet */
            o += 3;
        }
        out[o] = '\0';
    } else {
        size_t n = (size_t)upto < cap - 1 ? (size_t)upto : cap - 1;
        memcpy(out, f->text, n);
        out[n] = '\0';
    }
}

bool ui_textfield(const char *id, TextField *f, Rectangle r, const char *placeholder)
{
    char shown[UI_FIELD_MAX * 3], before[UI_FIELD_MAX * 3];
    bool focused, submit = false;
    float pad = 14, eye_w = f->password ? 40 : 0, cx, shift = 0;
    Rectangle inner = { r.x + pad, r.y, r.width - 2 * pad - eye_w, r.height };
    Rectangle eye = { r.x + r.width - eye_w - 6, r.y + 6, eye_w, r.height - 12 };
    const int size = 17;
    char eye_id[96];

    if (g_n_fields[g_cur] < 32)
        snprintf(g_fields[g_cur][g_n_fields[g_cur]++], 64, "%s", id);
    register_widget(id, r, true);
    if (f->password) {
        snprintf(eye_id, sizeof(eye_id), "%s:eye", id);
        register_widget(eye_id, eye, true);
    }

    if (ui_hovered(r)) {
        bool on_eye = f->password && ui_hovered(eye);
        g_want_cursor = on_eye ? MOUSE_CURSOR_POINTING_HAND : MOUSE_CURSOR_IBEAM;
        if (g_in.pressed) {
            g_click_on_field = true;
            if (on_eye) f->reveal = !f->reveal;
            else {
                ui_focus(id);
                f->cursor = f->len;
            }
            ui_focus(id);
        }
    }
    focused = ui_is_focused(id);
    if (focused) {
        field_edit(f);
        if (g_in.enter) submit = true;
    }

    ui_rrect(r, 10, COL_SURFACE);
    if (focused) {
        ui_rrect_lines((Rectangle){ r.x - 3, r.y - 3, r.width + 6, r.height + 6 }, 13, 3,
                       (Color){ 13, 148, 136, 50 });
        ui_rrect_lines(r, 10, 1.5f, COL_BRAND);
    } else {
        ui_rrect_lines(r, 10, 1.5f, COL_BORDER);
    }

    field_display(f, f->len, shown, sizeof(shown));
    field_display(f, f->cursor, before, sizeof(before));
    cx = ui_measure(before, size, W_REGULAR).x;
    if (cx > inner.width - 4) shift = cx - (inner.width - 4);

    BeginScissorMode((int)inner.x, (int)r.y, (int)inner.width, (int)r.height);
    if (f->len == 0 && placeholder)
        ui_text(placeholder, inner.x, r.y + (r.height - size) / 2 - 1, size, W_REGULAR,
                (Color){ 95, 116, 113, 150 });
    else
        ui_text(shown, inner.x - shift, r.y + (r.height - size) / 2 - 1, size, W_REGULAR,
                COL_TEXT);
    if (focused && fmod(ui_time(), 1.0) < 0.6) {
        float x = inner.x - shift + cx + 1;
        DrawRectangleRec((Rectangle){ x, r.y + 11, 2, r.height - 22 }, COL_BRAND);
    }
    EndScissorMode();
    if (g_clipping) BeginScissorMode((int)g_clip.x, (int)g_clip.y, (int)g_clip.width,
                                     (int)g_clip.height);

    if (f->password) {          /* eye icon: show / hide the password */
        Vector2 c = { eye.x + eye.width / 2, eye.y + eye.height / 2 };
        Color ic = ui_hovered(eye) ? COL_BRAND : COL_MUTED;
        DrawEllipseLines((int)c.x, (int)c.y, 10, 6, ic);
        DrawCircleV(c, 3, ic);
        if (f->reveal) DrawLineEx((Vector2){ c.x - 10, c.y + 7 }, (Vector2){ c.x + 10, c.y - 7 }, 2, ic);
    }
    return submit;
}

int ui_segmented(const char *const *labels, int n, int selected, Rectangle r)
{
    int i;
    float w = (r.width - 8) / (float)n;
    ui_rrect(r, 12, (Color){ 233, 241, 239, 255 });
    for (i = 0; i < n; i++) {
        Rectangle seg = { r.x + 4 + w * (float)i, r.y + 4, w, r.height - 8 };
        bool hot = ui_hovered(seg);
        register_widget(labels[i], seg, true);
        if (i == selected) {
            ui_rrect((Rectangle){ seg.x, seg.y + 1, seg.width, seg.height }, 10,
                     (Color){ 16, 60, 52, 20 });
            ui_rrect(seg, 10, COL_SURFACE);
        }
        ui_text_centered(labels[i], seg, 16, W_BOLD,
                         i == selected ? COL_BRAND : (hot ? COL_TEXT : COL_MUTED));
        if (hot) {
            g_want_cursor = MOUSE_CURSOR_POINTING_HAND;
            if (g_in.pressed) selected = i;
        }
    }
    return selected;
}

/* ---- scroll areas ---- */

#define SCROLL_SLOTS 16
typedef struct { char id[48]; float offset; } ScrollSlot;
static ScrollSlot g_scroll[SCROLL_SLOTS];
static Rectangle g_scroll_view;
static float g_scroll_content, g_scroll_off;

static ScrollSlot *scroll_slot(const char *id)
{
    int i;
    for (i = 0; i < SCROLL_SLOTS; i++)
        if (strcmp(g_scroll[i].id, id) == 0) return &g_scroll[i];
    for (i = 0; i < SCROLL_SLOTS; i++) {
        if (g_scroll[i].id[0] == '\0') {
            snprintf(g_scroll[i].id, sizeof(g_scroll[i].id), "%s", id);
            g_scroll[i].offset = 0;
            return &g_scroll[i];
        }
    }
    return &g_scroll[0];
}

float ui_scroll_begin(const char *id, Rectangle view, float content_h)
{
    ScrollSlot *s = scroll_slot(id);
    float max = content_h - view.height;
    if (max < 0) max = 0;
    if (CheckCollisionPointRec(g_in.mouse, view)) s->offset -= g_in.wheel * 48;
    if (s->offset > max) s->offset = max;
    if (s->offset < 0) s->offset = 0;
    g_scroll_view = view;
    g_scroll_content = content_h;
    g_scroll_off = s->offset;
    g_clip = view;
    g_clipping = true;
    BeginScissorMode((int)view.x, (int)view.y, (int)view.width, (int)view.height);
    return -s->offset;
}

void ui_scroll_end(void)
{
    EndScissorMode();
    g_clipping = false;
    if (g_scroll_content > g_scroll_view.height) {      /* thin scrollbar */
        float ratio = g_scroll_view.height / g_scroll_content;
        float bar_h = g_scroll_view.height * ratio;
        float y = g_scroll_view.y + g_scroll_off * ratio;
        ui_rrect((Rectangle){ g_scroll_view.x + g_scroll_view.width - 5, y, 4, bar_h }, 2,
                 (Color){ 95, 116, 113, 90 });
    }
}
