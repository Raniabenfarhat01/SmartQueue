/* gui.c - SmartQueue screens drawn with raylib.
 *
 *   login screen   : "Connexion" / "Créer un compte" (client or service)
 *   client screen  : my tickets (position, people ahead, wait, alerts),
 *                    list of services to take a ticket
 *   service screen : counter workflow (call, start, done, absent), queue,
 *                    history, search by number, CSV export, activity journal
 *
 * Several windows (processes) can run at the same time on the same data
 * file: every screen reloads its data twice per second, so a call made at
 * the counter shows up on the client's screen within half a second. */
#include "gui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "auth.h"
#include "avl.h"
#include "compat.h"
#include "fileio.h"
#include "queue.h"
#include "search.h"
#include "service.h"
#include "ui.h"

#define TOPBAR_H     64
#define REFRESH_S    0.5
#define MAX_MINE     32

typedef enum { SCR_LOGIN, SCR_CLIENT, SCR_SERVICE } Screen;

typedef struct {
    ClientTicket ct;
    bool finished;          /* left the queue; kept until "Retirer" */
} MyTicket;

static struct {
    GuiConfig cfg;
    Screen screen;
    User user;

    /* login */
    int tab;                /* 0 = Connexion, 1 = Créer un compte */
    int role;               /* 0 = client, 1 = service */
    TextField l_email, l_pass, r_email, r_pass, r_code;
    char error[200];

    /* messages */
    char toast[220];
    Color toast_fg, toast_bg;
    double toast_until;
    char banner[220];       /* client alert banner */
    int banner_level;
    double banner_until;

    double next_refresh;

    /* client */
    Service *services;
    size_t n_services;
    TextField search;
    MyTicket mine[MAX_MINE];
    size_t n_mine;
    int64_t confirm_cancel;
    AvlTree alerts;         /* ticket id -> highest alert level already shown */

    /* service */
    bool has_service;
    QueueSnapshot q;
    bool q_loaded;
    TextField svc_name;
    bool renaming;
    int hist_filter;
    TextField find;
    char find_result[220];
    Color find_color;
    char export_msg[720];
    Color export_color;
    char action_msg[220];
    Color action_color;
    char journal[SQ_JOURNAL_RECENT][SQ_JOURNAL_LINE];
    size_t n_journal;

    /* sound */
    bool audio;
    Sound beep;
    int beeps_left;
    double next_beep;
} G;

/* ------------------------------------------------------------------ */
/* helpers                                                            */

static int64_t now_s(void) { return (int64_t)time(NULL); }

static void format_minutes(double m, char *out, size_t cap)
{
    double v = m > 0 ? m : 0;
    if (v < 1) snprintf(out, cap, v == 0 ? "0 min" : "< 1 min");
    else if (v < 60) snprintf(out, cap, "%d min", (int)lround(v));
    else {
        int h = (int)(v / 60);
        snprintf(out, cap, "%d h %02d", h, (int)lround(v - h * 60));
    }
}

static void format_clock(int64_t unix_s, char *out, size_t cap)
{
    struct tm tm;
    if (unix_s <= 0) { snprintf(out, cap, "—"); return; }
    sq_localtime((time_t)unix_s, &tm);
    strftime(out, cap, "%H:%M", &tm);
}

static void status_colors(ticket_status s, Color *fg, Color *bg)
{
    switch (s) {
    case TS_WAITING:    *fg = COL_WARN;    *bg = COL_WARN_SOFT; break;
    case TS_CALLED:     *fg = WHITE;       *bg = COL_ACCENT; break;
    case TS_IN_SERVICE: *fg = COL_BRAND;   *bg = COL_BRAND_SOFT; break;
    case TS_DONE:       *fg = COL_OK;      *bg = COL_OK_SOFT; break;
    case TS_ABSENT:     *fg = COL_DANGER;  *bg = COL_DANGER_SOFT; break;
    default:            *fg = COL_MUTED;   *bg = (Color){ 236, 241, 240, 255 }; break;
    }
}

static float status_chip(ticket_status s, float x, float y)
{
    Color fg, bg;
    status_colors(s, &fg, &bg);
    return ui_chip(ticket_status_label(s), x, y, fg, bg);
}

static void show_toast(const char *text, bool ok)
{
    snprintf(G.toast, sizeof(G.toast), "%s", text);
    G.toast_fg = ok ? COL_OK : COL_DANGER;
    G.toast_bg = ok ? COL_OK_SOFT : COL_DANGER_SOFT;
    G.toast_until = ui_time() + 4.0;
}

static void set_msg(char *buf, size_t cap, Color *col, bool ok, const char *text)
{
    snprintf(buf, cap, "%s", text);
    *col = ok ? COL_OK : COL_DANGER;
}

static void beep(int times)
{
    if (!G.audio || times <= 0) return;
    G.beeps_left = times;
    G.next_beep = ui_time();
}

static void trim_copy(const char *src, char *dst, size_t cap)
{
    size_t len;
    while (*src == ' ') src++;
    snprintf(dst, cap, "%s", src);
    len = strlen(dst);
    while (len > 0 && dst[len - 1] == ' ') dst[--len] = '\0';
}

/* ------------------------------------------------------------------ */
/* icons (simple vector shapes)                                       */

static void icon_ticket(float x, float y, float s, Color c)
{
    Rectangle r = { x, y + s * 0.2f, s, s * 0.6f };
    ui_rrect(r, s * 0.1f, c);
    DrawRectangleRec((Rectangle){ x + s * 0.62f, y + s * 0.27f, s * 0.05f, s * 0.1f }, Fade(WHITE, 0.6f));
    DrawRectangleRec((Rectangle){ x + s * 0.62f, y + s * 0.45f, s * 0.05f, s * 0.1f }, Fade(WHITE, 0.6f));
    DrawRectangleRec((Rectangle){ x + s * 0.62f, y + s * 0.63f, s * 0.05f, s * 0.1f }, Fade(WHITE, 0.6f));
}

static void icon_user(float x, float y, float s, Color c)
{
    DrawCircleV((Vector2){ x + s / 2, y + s * 0.32f }, s * 0.2f, c);
    DrawCircleSector((Vector2){ x + s / 2, y + s * 0.95f }, s * 0.38f, 180, 360, 24, c);
}

static void icon_building(float x, float y, float s, Color c)
{
    int i, j;
    DrawTriangle((Vector2){ x + s / 2, y + s * 0.05f }, (Vector2){ x + s * 0.1f, y + s * 0.3f },
                 (Vector2){ x + s * 0.9f, y + s * 0.3f }, c);
    DrawRectangleRec((Rectangle){ x + s * 0.15f, y + s * 0.3f, s * 0.7f, s * 0.62f }, c);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 2; j++)
            DrawRectangleRec((Rectangle){ x + s * (0.25f + 0.18f * (float)i),
                                          y + s * (0.42f + 0.2f * (float)j), s * 0.1f, s * 0.1f },
                             COL_SURFACE);
}

static void icon_pulse(float x, float y, float s, Color c)
{
    Vector2 p[6] = { { x, y + s * 0.5f }, { x + s * 0.25f, y + s * 0.5f },
                     { x + s * 0.4f, y + s * 0.15f }, { x + s * 0.6f, y + s * 0.85f },
                     { x + s * 0.75f, y + s * 0.5f }, { x + s, y + s * 0.5f } };
    int i;
    for (i = 0; i < 5; i++) DrawLineEx(p[i], p[i + 1], s * 0.1f, c);
}

static void icon_bell(float x, float y, float s, Color c)
{
    DrawCircleSector((Vector2){ x + s / 2, y + s * 0.45f }, s * 0.3f, 180, 360, 24, c);
    DrawRectangleRec((Rectangle){ x + s * 0.2f, y + s * 0.44f, s * 0.6f, s * 0.24f }, c);
    DrawRectangleRec((Rectangle){ x + s * 0.1f, y + s * 0.66f, s * 0.8f, s * 0.08f }, c);
    DrawCircleV((Vector2){ x + s / 2, y + s * 0.82f }, s * 0.08f, c);
}

/* ------------------------------------------------------------------ */
/* data                                                               */

static void client_refresh(void);
static void service_refresh(void);

static void refresh_now(void)
{
    if (G.screen == SCR_CLIENT) client_refresh();
    else if (G.screen == SCR_SERVICE) service_refresh();
    G.next_refresh = ui_time() + REFRESH_S;
}

static void clear_session(void)
{
    free(G.services);
    G.services = NULL;
    G.n_services = 0;
    G.n_mine = 0;
    G.confirm_cancel = 0;
    avl_free(&G.alerts);
    avl_init(&G.alerts);
    svc_queue_free(&G.q);
    G.q_loaded = false;
    G.has_service = false;
    G.renaming = false;
    G.banner[0] = G.find_result[0] = G.export_msg[0] = G.action_msg[0] = '\0';
    G.n_journal = 0;
    ui_field_clear(&G.search);
    ui_field_clear(&G.find);
    ui_field_clear(&G.svc_name);
    memset(&G.user, 0, sizeof(G.user));
}

static void enter_app(const User *u)
{
    clear_session();
    G.user = *u;
    G.screen = strcmp(u->role, "service") == 0 ? SCR_SERVICE : SCR_CLIENT;
    ui_field_clear(&G.l_pass);
    ui_field_clear(&G.r_pass);
    ui_field_clear(&G.r_code);
    G.error[0] = '\0';
    refresh_now();
}

static void logout(void)
{
    journal_log(0, "déconnexion de l'utilisateur %lld", (long long)G.user.id);
    clear_session();
    G.toast[0] = '\0';
    G.screen = SCR_LOGIN;
    G.tab = 0;
    ui_focus("login-email");
}

/* ---- client data ---- */

static void alert_text(const ClientTicket *ct, char *out, size_t cap)
{
    switch (ct->view.alert) {
    case ALERT_TWO_AHEAD:
        snprintf(out, cap, "Plus que 2 personnes devant vous — %s", ct->service_name);
        break;
    case ALERT_ONE_AHEAD:
        if (ct->view.ahead == 1)
            snprintf(out, cap, "Plus qu'une personne devant vous — %s", ct->service_name);
        else
            snprintf(out, cap, "Vous êtes le prochain ! — %s", ct->service_name);
        break;
    case ALERT_YOUR_TURN:
        snprintf(out, cap, "C'est votre tour ! N° %lld — présentez-vous au guichet (%s)",
                 (long long)ct->ticket.number, ct->service_name);
        break;
    default:
        out[0] = '\0';
    }
}

static void client_refresh(void)
{
    ClientTicket *active = NULL;
    MyTicket next[MAX_MINE];
    size_t n_active = 0, n = 0, i, k;

    free(G.services);
    G.services = NULL;
    G.n_services = 0;
    if (svc_list_services(G.cfg.db, &G.user, &G.services, &G.n_services) != SQ_OK) {
        G.services = NULL;
        G.n_services = 0;
    }
    if (svc_my_tickets(G.cfg.db, &G.user, &active, &n_active) != SQ_OK) return;

    /* active tickets first (as returned, by id) */
    for (i = 0; i < n_active && n < MAX_MINE; i++) {
        int *seen = avl_get(&G.alerts, active[i].ticket.id);
        int level = (int)active[i].view.alert;
        next[n].ct = active[i];
        next[n].finished = false;
        n++;
        /* EF-05: each alert level is shown once per ticket */
        if (level > (seen ? *seen : 0)) {
            alert_text(&active[i], G.banner, sizeof(G.banner));
            G.banner_level = level;
            G.banner_until = ui_time() + (level == ALERT_YOUR_TURN ? 1e9 : 8.0);
            beep(level);
            (void)avl_put(&G.alerts, active[i].ticket.id, level);
        } else if (seen == NULL) {
            (void)avl_put(&G.alerts, active[i].ticket.id, 0);
        }
    }
    /* tickets that left the queue since the last refresh: show their end */
    for (i = 0; i < G.n_mine && n < MAX_MINE; i++) {
        bool still = false;
        for (k = 0; k < n_active; k++)
            if (active[k].ticket.id == G.mine[i].ct.ticket.id) still = true;
        if (still) continue;
        if (!G.mine[i].finished) {
            ClientTicket ct;
            if (svc_ticket_view(G.cfg.db, &G.user, G.mine[i].ct.ticket.id, &ct) != SQ_OK)
                continue;
            G.mine[i].ct = ct;
            G.mine[i].finished = true;
            if (ct.ticket.status == TS_ABSENT)
                show_toast("Vous avez été marqué absent au guichet.", false);
            else if (ct.ticket.status == TS_DONE)
                show_toast("Ticket terminé. Merci de votre visite !", true);
            if (G.banner_level == ALERT_YOUR_TURN) G.banner_until = 0;
            (void)avl_remove(&G.alerts, ct.ticket.id);
        }
        next[n++] = G.mine[i];
    }
    memcpy(G.mine, next, n * sizeof(next[0]));
    G.n_mine = n;
    free(active);
}

/* ---- service data ---- */

static void service_refresh(void)
{
    Service s;
    char line[SQ_JOURNAL_LINE];
    size_t i;

    svc_queue_free(&G.q);
    G.q_loaded = false;
    G.has_service = svc_my_service(G.cfg.db, &G.user, &s) == SQ_OK;
    if (!G.has_service) return;
    G.q_loaded = svc_queue(G.cfg.db, &G.user, s.id, &G.q) == SQ_OK;
    G.n_journal = journal_read_service(journal_path(), s.id, G.journal, SQ_JOURNAL_RECENT);
    /* newest first */
    for (i = 0; i < G.n_journal / 2; i++) {
        memcpy(line, G.journal[i], sizeof(line));
        memcpy(G.journal[i], G.journal[G.n_journal - 1 - i], sizeof(line));
        memcpy(G.journal[G.n_journal - 1 - i], line, sizeof(line));
    }
}

/* ------------------------------------------------------------------ */
/* actions                                                            */

static void do_login(void)
{
    char email[UI_FIELD_MAX];
    User u;
    sq_err r;

    trim_copy(G.l_email.text, email, sizeof(email));
    if (email[0] == '\0' || G.l_pass.len == 0) {
        snprintf(G.error, sizeof(G.error), "Veuillez saisir votre e-mail et votre mot de passe.");
        return;
    }
    r = auth_login(G.cfg.db, email, G.l_pass.text, now_s(), &u);
    if (r == SQ_OK) {
        journal_log(0, "connexion de l'utilisateur %lld (%s)", (long long)u.id, u.role);
        enter_app(&u);
    } else if (r == SQ_ERR_UNAUTHORIZED) {
        journal_log(0, "échec de connexion");
        snprintf(G.error, sizeof(G.error), "E-mail ou mot de passe incorrect.");
    } else if (r == SQ_ERR_TOO_MANY) {
        snprintf(G.error, sizeof(G.error), "Trop de tentatives : réessayez dans 15 minutes.");
    } else {
        snprintf(G.error, sizeof(G.error), "%s", sq_err_message(r));
    }
}

static bool code_required(void)
{
    return G.cfg.activation_code != NULL && G.cfg.activation_code[0] != '\0';
}

static void do_register(void)
{
    char email[UI_FIELD_MAX];
    const char *role = G.role == 1 ? "service" : "client";
    User u;
    sq_err r;

    trim_copy(G.r_email.text, email, sizeof(email));
    if (!auth_valid_email(email)) {
        snprintf(G.error, sizeof(G.error), "Adresse e-mail invalide.");
        return;
    }
    if (!auth_valid_password(G.r_pass.text)) {
        snprintf(G.error, sizeof(G.error),
                 "Le mot de passe doit contenir entre 8 et 128 caractères.");
        return;
    }
    r = auth_register(G.cfg.db, email, G.r_pass.text, role, G.r_code.text,
                      G.cfg.activation_code, &u);
    if (r == SQ_OK) {
        journal_log(0, "compte %s créé (utilisateur %lld)", u.role, (long long)u.id);
        enter_app(&u);
        show_toast("Compte créé. Bienvenue sur SmartQueue !", true);
    } else if (r == SQ_ERR_CONFLICT) {
        snprintf(G.error, sizeof(G.error), "Cet e-mail est déjà utilisé.");
    } else if (r == SQ_ERR_FORBIDDEN) {
        snprintf(G.error, sizeof(G.error), "Code d'activation invalide.");
    } else {
        snprintf(G.error, sizeof(G.error), "%s", sq_err_message(r));
    }
}

static void do_take_ticket(const Service *s)
{
    ClientTicket ct;
    char msg[200];
    sq_err r = svc_take_ticket(G.cfg.db, &G.user, s->id, now_s(), &ct);
    if (r == SQ_OK) {
        journal_log(s->id, "ticket N° %lld pris (client %lld)",
                    (long long)ct.ticket.number, (long long)G.user.id);
        snprintf(msg, sizeof(msg), "Ticket N° %lld pris pour %s.",
                 (long long)ct.ticket.number, s->name);
        show_toast(msg, true);
    } else if (r == SQ_ERR_CONFLICT) {
        show_toast("Vous avez déjà un ticket en cours pour ce service.", false);
    } else {
        show_toast(sq_err_message(r), false);
    }
    refresh_now();
}

static void do_cancel(const ClientTicket *ct)
{
    Ticket t;
    sq_err r = svc_cancel(G.cfg.db, &G.user, ct->ticket.id, now_s(), &t);
    G.confirm_cancel = 0;
    if (r == SQ_OK) {
        journal_log(t.service_id, "ticket N° %lld annulé par le client", (long long)t.number);
        show_toast("Ticket annulé.", true);
    } else {
        show_toast(r == SQ_ERR_CONFLICT ? "Ce ticket ne peut plus être annulé."
                                        : sq_err_message(r), false);
    }
    refresh_now();
}

static void do_save_service_name(void)
{
    char name[UI_FIELD_MAX];
    Service s;
    sq_err r;
    bool existed = G.has_service;

    trim_copy(G.svc_name.text, name, sizeof(name));
    r = svc_upsert_service(G.cfg.db, &G.user, name, &s);
    if (r == SQ_OK) {
        journal_log(s.id, existed ? "service renommé : %s" : "service créé : %s", s.name);
        G.renaming = false;
        show_toast(existed ? "Service renommé." : "Service créé. Les clients peuvent prendre un ticket.",
                   true);
    } else {
        show_toast(r == SQ_ERR_BAD_REQUEST ? "Nom invalide (1 à 100 caractères)."
                                           : sq_err_message(r), false);
    }
    refresh_now();
}

typedef enum { ACT_CALL, ACT_START, ACT_DONE, ACT_ABSENT } CounterAction;

static void do_counter(CounterAction a)
{
    Ticket t;
    sq_err r;
    char msg[200];
    int64_t sid = G.q.service.id, now = now_s();
    const Ticket *cur = G.q.current >= 0 ? &G.q.active[G.q.current] : NULL;

    switch (a) {
    case ACT_CALL:
        r = svc_call_next(G.cfg.db, &G.user, sid, now, &t);
        if (r == SQ_OK) {
            journal_log(sid, "appel du ticket N° %lld", (long long)t.number);
            snprintf(msg, sizeof(msg), "Ticket N° %lld appelé.", (long long)t.number);
        } else if (r == SQ_ERR_NOT_FOUND) {
            snprintf(msg, sizeof(msg), "Aucun client en attente.");
        } else if (r == SQ_ERR_CONFLICT) {
            snprintf(msg, sizeof(msg), "Le guichet est occupé : terminez d'abord le ticket en cours.");
        } else {
            snprintf(msg, sizeof(msg), "%s", sq_err_message(r));
        }
        break;
    default:
        if (cur == NULL) { r = SQ_ERR_CONFLICT; snprintf(msg, sizeof(msg), "Aucun client au guichet."); break; }
        if (a == ACT_START) r = svc_start(G.cfg.db, &G.user, cur->id, now, &t);
        else if (a == ACT_DONE) r = svc_done(G.cfg.db, &G.user, cur->id, now, &t);
        else r = svc_absent(G.cfg.db, &G.user, cur->id, now, &t);
        if (r == SQ_OK) {
            if (a == ACT_START) {
                journal_log(sid, "début du traitement N° %lld", (long long)t.number);
                snprintf(msg, sizeof(msg), "Traitement du N° %lld commencé.", (long long)t.number);
            } else if (a == ACT_DONE) {
                journal_log(sid, "ticket N° %lld terminé (%.1f min)", (long long)t.number,
                            (double)(t.ended_at - t.started_at) / 60.0);
                snprintf(msg, sizeof(msg), "Ticket N° %lld terminé.", (long long)t.number);
            } else {
                journal_log(sid, "ticket N° %lld marqué absent", (long long)t.number);
                snprintf(msg, sizeof(msg), "Ticket N° %lld marqué absent.", (long long)t.number);
            }
        } else {
            snprintf(msg, sizeof(msg), "%s", sq_err_message(r));
        }
        break;
    }
    set_msg(G.action_msg, sizeof(G.action_msg), &G.action_color, r == SQ_OK, msg);
    refresh_now();
}

static void do_find(void)
{
    ClientTicket ct;
    char wait[32], clock[16];
    long long number = atoll(G.find.text);
    sq_err r;

    if (G.find.len == 0 || number <= 0) {
        set_msg(G.find_result, sizeof(G.find_result), &G.find_color, false,
                "Saisissez un numéro de ticket.");
        return;
    }
    r = svc_find_by_number(G.cfg.db, &G.user, G.q.service.id, number, &ct);
    if (r == SQ_OK) {
        format_clock(ct.ticket.created_at, clock, sizeof(clock));
        if (ct.ticket.status == TS_WAITING) {
            format_minutes(ct.view.wait_minutes, wait, sizeof(wait));
            snprintf(G.find_result, sizeof(G.find_result),
                     "N° %lld : %s, position %d, attente %s (arrivé à %s)", number,
                     ticket_status_label(ct.ticket.status), ct.view.position, wait, clock);
        } else {
            snprintf(G.find_result, sizeof(G.find_result), "N° %lld : %s (arrivé à %s)",
                     number, ticket_status_label(ct.ticket.status), clock);
        }
        G.find_color = COL_TEXT;
    } else {
        snprintf(G.find_result, sizeof(G.find_result), "Aucun ticket N° %lld.", number);
        G.find_color = COL_DANGER;
    }
}

static void do_export(void)
{
    Service s;
    Ticket *all = NULL;
    size_t n = 0;
    char path[600], stamp[32];
    struct tm tm;
    FILE *f;
    sq_err r;
    int ok;

    r = svc_all_tickets(G.cfg.db, &G.user, G.q.service.id, &s, &all, &n);
    if (r != SQ_OK) {
        set_msg(G.export_msg, sizeof(G.export_msg), &G.export_color, false, sq_err_message(r));
        return;
    }
    sq_localtime(time(NULL), &tm);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    {
        size_t dl = strlen(G.cfg.export_dir);
        const char *sep = (dl > 0 && (G.cfg.export_dir[dl - 1] == '/' ||
                                      G.cfg.export_dir[dl - 1] == '\\')) ? "" : "/";
        snprintf(path, sizeof(path), "%s%sexport_service_%lld_%s.csv", G.cfg.export_dir,
                 sep, (long long)s.id, stamp);
    }
    f = fopen(path, "wb");
    ok = f != NULL && csv_write_tickets(f, &s, all, n) == 0;
    if (f && fclose(f) != 0) ok = 0;
    free(all);
    if (ok) {
        journal_log(s.id, "export CSV (%lu tickets)", (unsigned long)n);
        snprintf(G.export_msg, sizeof(G.export_msg), "%lu ticket(s) exporté(s) : %s",
                 (unsigned long)n, path);
        G.export_color = COL_OK;
    } else {
        snprintf(G.export_msg, sizeof(G.export_msg), "Impossible d'écrire %s", path);
        G.export_color = COL_DANGER;
    }
    refresh_now();
}

/* ------------------------------------------------------------------ */
/* shared pieces                                                      */

static void draw_brand(float x, float y, Color c)
{
    icon_ticket(x, y - 2, 30, c);
    ui_text("SmartQueue", x + 40, y, 24, W_BOLD, c);
}

static void draw_topbar(void)
{
    float w = (float)GetScreenWidth();
    Vector2 m;
    char who[300];
    Rectangle out = { w - 160, 14, 136, 36 };

    DrawRectangleGradientH(0, 0, (int)w, TOPBAR_H, COL_BRAND_1, COL_BRAND_2);
    draw_brand(24, 20, WHITE);
    /* live indicator: data reloaded from the shared file */
    DrawCircleV((Vector2){ 250, 32 }, 5, (Color){ 187, 247, 208, 255 });
    ui_text("En direct", 262, 23, 15, W_BOLD, (Color){ 236, 253, 245, 255 });

    snprintf(who, sizeof(who), "%s · %s", G.user.email,
             G.screen == SCR_SERVICE ? "Service" : "Client");
    m = ui_measure(who, 16, W_REGULAR);
    ui_text(who, out.x - m.x - 18, 23, 16, W_REGULAR, WHITE);
    if (ui_button("Déconnexion", out, BTN_LIGHT, true)) logout();
}

static void draw_toast(void)
{
    Vector2 m;
    Rectangle r;
    if (G.toast[0] == '\0' || ui_time() > G.toast_until) return;
    m = ui_measure(G.toast, 16, W_BOLD);
    r = (Rectangle){ ((float)GetScreenWidth() - m.x - 40) / 2, (float)GetScreenHeight() - 70,
                     m.x + 40, 44 };
    ui_rrect((Rectangle){ r.x, r.y + 3, r.width, r.height }, 22, (Color){ 16, 60, 52, 40 });
    ui_rrect(r, 22, G.toast_bg);
    ui_rrect_lines(r, 22, 1.5f, Fade(G.toast_fg, 0.4f));
    ui_text_centered(G.toast, r, 16, W_BOLD, G.toast_fg);
}

static void section_title(const char *title, float x, float y)
{
    ui_text(title, x, y, 19, W_BOLD, COL_TEXT);
}

/* ------------------------------------------------------------------ */
/* login screen                                                       */

static void draw_illustration(Rectangle b)
{
    float s = b.width / 420.0f;
    float ox = b.x, oy = b.y;
    Color person[3] = { { 255, 255, 255, 235 }, { 236, 253, 245, 220 }, { 204, 251, 241, 230 } };
    Rectangle screen = { ox + 250 * s, oy + 60 * s, 140 * s, 92 * s };
    Rectangle desk = { ox + 236 * s, oy + 180 * s, 168 * s, 92 * s };
    Rectangle bubble = { ox + 162 * s, oy + 58 * s, 86 * s, 34 * s };
    int i;
    float px[3] = { 70, 138, 205 }, py[3] = { 132, 120, 128 }, pr[3] = { 20, 21, 20 };
    float bw[3] = { 52, 56, 52 }, bh[3] = { 114, 125, 118 };

    DrawEllipse((int)(ox + 210 * s), (int)(oy + 272 * s), 190 * s, 16 * s, (Color){ 0, 0, 0, 30 });
    ui_rrect(screen, 12 * s, (Color){ 15, 118, 110, 255 });
    ui_text_centered("Ticket", (Rectangle){ screen.x, screen.y + 8 * s, screen.width, 30 * s },
                     (int)(18 * s), W_REGULAR, (Color){ 204, 251, 241, 255 });
    ui_text_centered("N° 42", (Rectangle){ screen.x, screen.y + 38 * s, screen.width, 46 * s },
                     (int)(36 * s), W_BOLD, WHITE);
    ui_rrect(desk, 10 * s, (Color){ 255, 255, 255, 200 });
    ui_rrect((Rectangle){ desk.x, desk.y, desk.width, 16 * s }, 6 * s, WHITE);
    for (i = 0; i < 3; i++) {
        DrawCircleV((Vector2){ ox + px[i] * s, oy + py[i] * s }, pr[i] * s, person[i]);
        ui_rrect((Rectangle){ ox + (px[i] - bw[i] / 2) * s, oy + (py[i] + pr[i] + 6) * s,
                              bw[i] * s, bh[i] * s }, 24 * s, person[i]);
    }
    ui_rrect(bubble, 17 * s, WHITE);
    ui_text_centered("C'est moi !", bubble, (int)(15 * s), W_BOLD, COL_BRAND);
}

static void draw_hero(Rectangle r)
{
    static const char *titles[3] = { "Prenez un ticket", "Suivez en direct", "Soyez alerté" };
    static const char *texts[3] = {
        "Choisissez votre service et obtenez un numéro en un clic.",
        "Votre position et votre attente se mettent à jour automatiquement.",
        "Une alerte quand il reste 2 personnes, puis 1, puis à votre tour."
    };
    float x = r.x + 56, y = r.y + 44, tw = r.width - 112;
    int i;

    DrawRectangleGradientEx(r, COL_BRAND_1, (Color){ 16, 160, 140, 255 }, COL_BRAND_2,
                            (Color){ 22, 180, 120, 255 });
    draw_brand(x, y, WHITE);
    y += 70;
    y += ui_text_wrapped("Fini les files d'attente interminables", x, y, tw, 36, W_BOLD, WHITE);
    y += 10;
    y += ui_text_wrapped("Prenez un ticket, suivez votre position en direct et recevez une "
                         "alerte quand c'est bientôt votre tour.", x, y, tw, 18, W_REGULAR,
                         (Color){ 236, 253, 245, 255 });
    y += 22;
    for (i = 0; i < 3; i++) {
        Rectangle ic = { x, y, 40, 40 };
        ui_rrect(ic, 12, (Color){ 255, 255, 255, 50 });
        if (i == 0) icon_ticket(x + 8, y + 8, 24, WHITE);
        else if (i == 1) icon_pulse(x + 8, y + 9, 24, WHITE);
        else icon_bell(x + 8, y + 7, 24, WHITE);
        ui_text(titles[i], x + 54, y + 1, 17, W_BOLD, WHITE);
        ui_text(texts[i], x + 54, y + 22, 15, W_REGULAR, (Color){ 220, 250, 240, 255 });
        y += 54;
    }
    {
        float ih = r.y + r.height - y - 30;
        float iw = ih * 420.0f / 300.0f;
        if (iw > tw) { iw = tw; ih = iw * 300.0f / 420.0f; }
        if (ih > 120) draw_illustration((Rectangle){ x + (tw - iw) / 2, y + 10, iw, ih });
    }
}

static bool role_card(const char *id, Rectangle r, bool selected, bool service)
{
    bool click = ui_clicked(id, r);
    bool hot = ui_hovered(r);
    ui_rrect(r, 14, selected ? COL_BRAND_SOFT : COL_SURFACE);
    ui_rrect_lines(r, 14, selected ? 2.0f : 1.5f,
                   selected ? COL_BRAND : (hot ? (Color){ 180, 214, 207, 255 } : COL_BORDER));
    if (service) icon_building(r.x + 16, r.y + 18, 30, selected ? COL_BRAND : COL_MUTED);
    else icon_user(r.x + 16, r.y + 18, 30, selected ? COL_BRAND : COL_MUTED);
    ui_text(service ? "Service" : "Client", r.x + 56, r.y + 16, 17, W_BOLD,
            selected ? COL_BRAND : COL_TEXT);
    ui_text(service ? "Je gère un guichet" : "Je prends un ticket", r.x + 56, r.y + 40, 14,
            W_REGULAR, COL_MUTED);
    return click;
}

static int password_score(const char *p)
{
    int score = 0, up = 0, low = 0, dig = 0, other = 0;
    size_t len = strlen(p);
    for (; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') up = 1;
        else if (c >= 'a' && c <= 'z') low = 1;
        else if (c >= '0' && c <= '9') dig = 1;
        else other = 1;
    }
    if (len >= 8) score++;
    if (len >= 12) score++;
    if (up && low) score++;
    if (dig) score++;
    if (other) score++;
    return score;
}

static void label(const char *text, float x, float y)
{
    ui_text(text, x, y, 15, W_BOLD, COL_TEXT);
}

static void draw_login(void)
{
    static const char *tabs[2] = { "Connexion", "Créer un compte" };
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    float hero_w = sw * 0.47f, cw = 440, ch, x, y, fw;
    bool show_code = G.role == 1 && code_required();
    Rectangle card;
    int tab;
    bool submit = false;

    ClearBackground(COL_BG);
    draw_hero((Rectangle){ 0, 0, hero_w, sh });

    ch = G.tab == 0 ? 430 : (show_code ? 640 : 566);
    if (G.error[0]) ch += 30;
    card = (Rectangle){ hero_w + (sw - hero_w - cw) / 2, (sh - ch) / 2, cw, ch };
    if (card.y < 20) card.y = 20;
    ui_card(card);
    x = card.x + 32;
    fw = cw - 64;
    y = card.y + 30;

    ui_text(G.tab == 0 ? "Bon retour !" : "Créer votre compte", x, y, 26, W_BOLD, COL_TEXT);
    y += 36;
    ui_text(G.tab == 0 ? "Connectez-vous pour suivre vos tickets."
                       : "Client ou guichet : choisissez votre profil.",
            x, y, 15, W_REGULAR, COL_MUTED);
    y += 34;

    tab = ui_segmented(tabs, 2, G.tab, (Rectangle){ x, y, fw, 46 });
    if (tab != G.tab) {
        G.tab = tab;
        G.error[0] = '\0';
        ui_focus(tab == 0 ? "login-email" : "reg-email");
    }
    y += 66;

    if (G.tab == 0) {
        label("E-mail", x, y);
        y += 24;
        submit |= ui_textfield("login-email", &G.l_email, (Rectangle){ x, y, fw, 46 },
                               "vous@exemple.fr");
        y += 62;
        label("Mot de passe", x, y);
        y += 24;
        submit |= ui_textfield("login-password", &G.l_pass, (Rectangle){ x, y, fw, 46 }, NULL);
        y += 68;
        submit |= ui_button("Se connecter", (Rectangle){ x, y, fw, 48 }, BTN_PRIMARY, true);
        y += 60;
        if (submit) do_login();
    } else {
        float half = (fw - 12) / 2;
        int score;
        if (role_card("role-client", (Rectangle){ x, y, half, 70 }, G.role == 0, false)) G.role = 0;
        if (role_card("role-service", (Rectangle){ x + half + 12, y, half, 70 }, G.role == 1, true))
            G.role = 1;
        y += 88;
        label("E-mail", x, y);
        y += 24;
        submit |= ui_textfield("reg-email", &G.r_email, (Rectangle){ x, y, fw, 46 },
                               "vous@exemple.fr");
        y += 62;
        label("Mot de passe", x, y);
        ui_text("(8 caractères minimum)", x + ui_measure("Mot de passe", 15, W_BOLD).x + 8, y,
                14, W_REGULAR, COL_MUTED);
        y += 24;
        submit |= ui_textfield("reg-password", &G.r_pass, (Rectangle){ x, y, fw, 46 }, NULL);
        y += 54;
        /* strength meter */
        score = password_score(G.r_pass.text);
        ui_rrect((Rectangle){ x, y, fw, 5 }, 2.5f, COL_BORDER);
        if (G.r_pass.len > 0) {
            float pct = (float)(score > 0 ? score : 1) / 5.0f;
            ui_rrect((Rectangle){ x, y, fw * pct, 5 }, 2.5f,
                     score <= 1 ? COL_DANGER : (score <= 3 ? COL_WARN : COL_OK));
        }
        y += 18;
        if (show_code) {
            label("Code d'activation du service", x, y);
            y += 24;
            submit |= ui_textfield("reg-code", &G.r_code, (Rectangle){ x, y, fw, 46 }, NULL);
            y += 62;
        }
        y += 6;
        submit |= ui_button("Créer le compte", (Rectangle){ x, y, fw, 48 }, BTN_PRIMARY, true);
        y += 60;
        if (submit) do_register();
    }
    if (G.error[0]) {
        ui_rrect((Rectangle){ x, y, fw, 40 }, 10, COL_DANGER_SOFT);
        ui_text_centered(G.error, (Rectangle){ x, y, fw, 40 }, 15, W_BOLD, COL_DANGER);
    }
}

/* ------------------------------------------------------------------ */
/* client screen                                                      */

static float ticket_card_height(const MyTicket *m)
{
    if (m->finished) return 150;
    return m->ct.ticket.status == TS_WAITING ? 284 : 214;
}

static void stat_box(Rectangle r, const char *title, const char *value)
{
    ui_rrect(r, 12, COL_BG);
    ui_text(title, r.x + 14, r.y + 10, 14, W_REGULAR, COL_MUTED);
    ui_text(value, r.x + 14, r.y + 32, 24, W_BOLD, COL_TEXT);
}

static void draw_ticket_card(MyTicket *m, Rectangle r, size_t index)
{
    const ClientTicket *ct = &m->ct;
    char buf[200], name[160], id[200];
    float x = r.x + 22, y = r.y + 18, w = r.width - 44, cw;

    ui_card(r);
    ui_ellipsize(ct->service_name, w - 170, 18, W_BOLD, name, sizeof(name));
    ui_text(name, x, y, 18, W_BOLD, COL_TEXT);
    cw = ui_measure(ticket_status_label(ct->ticket.status), 14, W_BOLD).x + 22;
    status_chip(ct->ticket.status, x + w - cw, y - 2);
    y += 34;

    if (m->finished) {
        const char *end = ct->ticket.status == TS_DONE ? "Ticket terminé. Merci de votre visite !"
                        : ct->ticket.status == TS_ABSENT ? "Vous avez été marqué absent."
                        : "Ticket annulé.";
        snprintf(buf, sizeof(buf), "N° %lld", (long long)ct->ticket.number);
        ui_text(buf, x, y, 40, W_BOLD, COL_MUTED);
        ui_text(end, x, y + 54, 16, W_REGULAR, COL_MUTED);
        snprintf(id, sizeof(id), "Retirer##%s#%lld", ct->service_name, (long long)ct->ticket.number);
        if (ui_button(id, (Rectangle){ x + w - 110, r.y + r.height - 56, 110, 38 }, BTN_GHOST, true)) {
            memmove(&G.mine[index], &G.mine[index + 1],
                    (G.n_mine - index - 1) * sizeof(G.mine[0]));
            G.n_mine--;
        }
        return;
    }

    ui_text("Votre numéro", x, y, 14, W_REGULAR, COL_MUTED);
    snprintf(buf, sizeof(buf), "N° %lld", (long long)ct->ticket.number);
    ui_text(buf, x, y + 16, 56, W_BOLD, COL_BRAND);
    y += 86;

    if (ct->ticket.status == TS_CALLED || ct->ticket.status == TS_IN_SERVICE) {
        Rectangle b = { x, y, w, 44 };
        double pulse = 0.5 + 0.5 * sin(ui_time() * 5.0);
        bool called = ct->ticket.status == TS_CALLED;
        ui_rrect(b, 12, called ? Fade(COL_ACCENT, 0.12f + 0.1f * (float)pulse) : COL_BRAND_SOFT);
        ui_text_centered(called ? "C'est votre tour ! Présentez-vous au guichet"
                                : "Vous êtes au guichet", b, 17, W_BOLD,
                         called ? (Color){ 190, 60, 45, 255 } : COL_BRAND);
        y += 56;
    }
    if (ct->ticket.status == TS_WAITING) {
        float bw = (w - 24) / 3;
        char wait[32];
        snprintf(buf, sizeof(buf), "%d", ct->view.position);
        stat_box((Rectangle){ x, y, bw, 70 }, "Position", buf);
        snprintf(buf, sizeof(buf), "%d", ct->view.ahead);
        stat_box((Rectangle){ x + bw + 12, y, bw, 70 }, "Devant vous", buf);
        format_minutes(ct->view.wait_minutes, wait, sizeof(wait));
        stat_box((Rectangle){ x + 2 * (bw + 12), y, bw, 70 }, "Attente estimée", wait);
        y += 84;
        /* cancel, with a confirmation step */
        if (G.confirm_cancel == ct->ticket.id) {
            ui_text("Annuler ce ticket ?", x, y + 9, 16, W_BOLD, COL_DANGER);
            snprintf(id, sizeof(id), "Oui, annuler##%s", ct->service_name);
            if (ui_button(id, (Rectangle){ x + w - 250, y, 140, 38 }, BTN_DANGER, true)) {
                do_cancel(ct);
                return;
            }
            snprintf(id, sizeof(id), "Non##%s", ct->service_name);
            if (ui_button(id, (Rectangle){ x + w - 100, y, 100, 38 }, BTN_GHOST, true))
                G.confirm_cancel = 0;
        } else {
            ui_text("Gardez cette fenêtre ouverte pour recevoir les alertes.", x, y + 10, 14,
                    W_REGULAR, COL_MUTED);
            snprintf(id, sizeof(id), "Annuler le ticket##%s", ct->service_name);
            if (ui_button(id, (Rectangle){ x + w - 170, y, 170, 38 }, BTN_DANGER, true))
                G.confirm_cancel = ct->ticket.id;
        }
    }
}

static bool has_active_ticket(int64_t service_id)
{
    size_t i;
    for (i = 0; i < G.n_mine; i++)
        if (!G.mine[i].finished && G.mine[i].ct.ticket.service_id == service_id) return true;
    return false;
}

static void draw_services_panel(Rectangle r)
{
    size_t *idx = NULL, found = 0, i;
    float x = r.x + 22, y = r.y + 20, w = r.width - 44, off, row_h = 78;
    Rectangle list;
    char line[160], name[160], id[200], wait[32];

    ui_card(r);
    section_title("Prendre un ticket", x, y);
    y += 36;
    ui_textfield("client-search", &G.search, (Rectangle){ x, y, w, 44 }, "Rechercher un service…");
    y += 58;

    if (G.n_services > 0) {
        idx = malloc(G.n_services * sizeof(*idx));
        if (idx) found = search_services(G.services, G.n_services, G.search.text, idx);
    }
    list = (Rectangle){ r.x + 8, y, r.width - 16, r.y + r.height - y - 14 };
    if (found == 0) {
        ui_text_wrapped(G.n_services == 0 ? "Aucun service n'est encore ouvert. Revenez plus tard."
                                          : "Aucun service ne correspond.",
                        x, y + 10, w, 16, W_REGULAR, COL_MUTED);
        free(idx);
        return;
    }
    off = ui_scroll_begin("services", list, (float)found * row_h);
    for (i = 0; i < found; i++) {
        const Service *s = &G.services[idx[i]];
        float ry = y + off + (float)i * row_h;
        Rectangle row = { x - 8, ry, w + 16, row_h - 8 };
        if (ry + row_h < list.y || ry > list.y + list.height) continue;
        ui_rrect(row, 12, ui_hovered(row) ? COL_BRAND_SOFT : COL_BG);
        ui_ellipsize(s->name, w - 200, 17, W_BOLD, name, sizeof(name));
        ui_text(name, x + 6, ry + 12, 17, W_BOLD, COL_TEXT);
        format_minutes(s->average_duration, wait, sizeof(wait));
        snprintf(line, sizeof(line), "%ld en attente · %s / client", s->waiting, wait);
        ui_text(line, x + 6, ry + 38, 14, W_REGULAR, COL_MUTED);
        if (has_active_ticket(s->id)) {
            ui_chip("Déjà en file", x + w - 130, ry + 22, COL_BRAND, COL_BRAND_SOFT);
        } else {
            snprintf(id, sizeof(id), "Prendre un ticket##%s", s->name);
            if (ui_button(id, (Rectangle){ x + w - 176, ry + 15, 170, 40 }, BTN_PRIMARY, true)) {
                Service chosen = *s;
                do_take_ticket(&chosen);    /* reloads G.services: stop this frame */
                break;
            }
        }
    }
    ui_scroll_end();
    free(idx);
}

static void draw_banner(Rectangle r)
{
    double pulse = 0.5 + 0.5 * sin(ui_time() * 6.0);
    Color bg = G.banner_level == ALERT_YOUR_TURN ? COL_ACCENT : COL_WARN_SOFT;
    Color fg = G.banner_level == ALERT_YOUR_TURN ? WHITE : COL_WARN;
    if (G.banner_level == ALERT_YOUR_TURN) bg = Fade(bg, 0.85f + 0.15f * (float)pulse);
    ui_rrect(r, 14, bg);
    icon_bell(r.x + 16, r.y + (r.height - 26) / 2, 26, fg);
    ui_text(G.banner, r.x + 54, r.y + (r.height - 18) / 2 - 1, 18, W_BOLD, fg);
    if (ui_button("OK##banner", (Rectangle){ r.x + r.width - 70, r.y + 8, 56, r.height - 16 },
                  BTN_LIGHT, true))
        G.banner_until = 0;
}

static void draw_client(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    float pad = 32, x = pad, y = TOPBAR_H + 26, total = sw - 2 * pad;
    float left_w = total * 0.56f, right_x = x + left_w + 24, right_w = total - left_w - 24;
    float off, content = 0;
    Rectangle area;
    size_t i;

    ClearBackground(COL_BG);
    draw_topbar();
    ui_text("Bonjour !", x, y, 30, W_BOLD, COL_TEXT);
    ui_text("Choisissez un service, prenez votre ticket et suivez votre tour en direct.",
            x, y + 40, 16, W_REGULAR, COL_MUTED);
    y += 80;

    if (G.banner[0] && ui_time() < G.banner_until) {
        draw_banner((Rectangle){ x, y, total, 54 });
        y += 70;
    }

    section_title("Mes tickets", x, y);
    draw_services_panel((Rectangle){ right_x, y, right_w, sh - y - 28 });
    y += 36;
    area = (Rectangle){ x - 6, y, left_w + 12, sh - y - 20 };
    if (G.n_mine == 0) {
        Rectangle empty = { x, y, left_w, 150 };
        ui_card(empty);
        icon_ticket(x + 24, y + 30, 40, (Color){ 180, 214, 207, 255 });
        ui_text("Vous n'avez aucun ticket en cours.", x + 82, y + 34, 18, W_BOLD, COL_TEXT);
        ui_text_wrapped("Choisissez un service dans la liste à droite et prenez un ticket.",
                        x + 82, y + 64, left_w - 110, 15, W_REGULAR, COL_MUTED);
        return;
    }
    for (i = 0; i < G.n_mine; i++) content += ticket_card_height(&G.mine[i]) + 16;
    off = ui_scroll_begin("tickets", area, content + 8);
    {
        float yy = y + off + 4;
        for (i = 0; i < G.n_mine; i++) {
            float h = ticket_card_height(&G.mine[i]);
            size_t before = G.n_mine;
            draw_ticket_card(&G.mine[i], (Rectangle){ x, yy, left_w, h }, i);
            if (G.n_mine != before) break;          /* list changed (removed) */
            yy += h + 16;
        }
    }
    ui_scroll_end();
}

/* ------------------------------------------------------------------ */
/* service screen                                                     */

static void draw_service_setup(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    Rectangle card = { (sw - 560) / 2, TOPBAR_H + (sh - TOPBAR_H - 300) / 2, 560, 300 };
    float x = card.x + 36, y = card.y + 34, w = card.width - 72;
    bool submit;

    ui_card(card);
    icon_building(x, y - 4, 36, COL_BRAND);
    ui_text("Nommez votre service", x + 50, y, 26, W_BOLD, COL_TEXT);
    y += 50;
    ui_text("Ce nom est affiché aux clients dans la liste des services.", x, y, 16, W_REGULAR,
            COL_MUTED);
    y += 40;
    G.svc_name.max_chars = SQ_MAX_NAME;
    submit = ui_textfield("service-name", &G.svc_name, (Rectangle){ x, y, w, 48 },
                          "ex. Clinique — Consultations");
    y += 70;
    submit |= ui_button("Enregistrer", (Rectangle){ x + w - 180, y, 180, 48 }, BTN_PRIMARY,
                        G.svc_name.len > 0);
    if (submit) do_save_service_name();
}

static void stat_card(Rectangle r, const char *value, const char *caption, Color accent)
{
    ui_card(r);
    ui_rrect((Rectangle){ r.x + 18, r.y + 18, 6, r.height - 36 }, 3, accent);
    ui_text(value, r.x + 38, r.y + 14, 28, W_BOLD, COL_TEXT);
    ui_text(caption, r.x + 38, r.y + 50, 14, W_REGULAR, COL_MUTED);
}

static void draw_counter(Rectangle r)
{
    float x = r.x + 22, y = r.y + 20, w = r.width - 44, bw;
    const Ticket *cur = G.q.current >= 0 ? &G.q.active[G.q.current] : NULL;
    ticket_status st;
    int act = -1;
    long waiting = 0;
    size_t i;
    char buf[64], clock[16];

    for (i = 0; i < G.q.n_active; i++) if (G.q.active[i].status == TS_WAITING) waiting++;
    ui_card(r);
    section_title("Guichet", x, y);
    y += 40;
    if (cur) {
        snprintf(buf, sizeof(buf), "N° %lld", (long long)cur->number);
        ui_text(buf, x, y, 52, W_BOLD, COL_BRAND);
        status_chip(cur->status, x + ui_measure(buf, 52, W_BOLD).x + 18, y + 18);
        format_clock(cur->created_at, clock, sizeof(clock));
        snprintf(buf, sizeof(buf), "Arrivé à %s", clock);
        ui_text(buf, x, y + 62, 14, W_REGULAR, COL_MUTED);
    } else {
        ui_text("Aucun client au guichet", x, y + 14, 22, W_BOLD, COL_MUTED);
        ui_text(waiting ? "Appelez le prochain client de la file." : "Personne n'attend pour l'instant.",
                x, y + 46, 15, W_REGULAR, COL_MUTED);
    }
    y += 94;
    /* an action reloads G.q (and frees the array `cur` points into):
     * keep a copy of the state and run at most one action per frame */
    st = cur ? cur->status : TS_INVALID;
    cur = NULL;
    if (ui_button("Appeler le suivant", (Rectangle){ x, y, w, 46 }, BTN_PRIMARY,
                  st == TS_INVALID && waiting > 0))
        act = ACT_CALL;
    y += 56;
    bw = (w - 2 * 10) / 3;
    if (ui_button("Commencer", (Rectangle){ x, y, bw, 44 }, BTN_SECONDARY, st == TS_CALLED))
        act = ACT_START;
    if (ui_button("Terminer", (Rectangle){ x + bw + 10, y, bw, 44 }, BTN_SECONDARY,
                  st == TS_IN_SERVICE))
        act = ACT_DONE;
    if (ui_button("Absent", (Rectangle){ x + 2 * (bw + 10), y, bw, 44 }, BTN_DANGER,
                  st == TS_CALLED))
        act = ACT_ABSENT;
    if (act >= 0) do_counter((CounterAction)act);
    y += 58;
    if (G.action_msg[0]) ui_text(G.action_msg, x, y, 15, W_BOLD, G.action_color);
}

static void table_header(const char *const *cols, const float *xs, int n, float y)
{
    int i;
    for (i = 0; i < n; i++) ui_text(cols[i], xs[i], y, 13, W_BOLD, COL_MUTED);
}

static void draw_waiting(Rectangle r)
{
    static const char *cols[4] = { "POSITION", "N°", "ARRIVÉ À", "ATTENTE EST." };
    float x = r.x + 22, y = r.y + 20, w = r.width - 44, off, row_h = 40;
    float xs[4] = { x, x + w * 0.25f, x + w * 0.48f, x + w * 0.74f };
    char buf[64], clock[16], wait[32];
    size_t i, n = 0;
    int pos = 0;
    Rectangle list;

    for (i = 0; i < G.q.n_active; i++) if (G.q.active[i].status == TS_WAITING) n++;
    ui_card(r);
    snprintf(buf, sizeof(buf), "File d'attente (%lu)", (unsigned long)n);
    section_title(buf, x, y);
    y += 40;
    table_header(cols, xs, 4, y);
    y += 24;
    DrawRectangleRec((Rectangle){ x, y, w, 1 }, COL_BORDER);
    list = (Rectangle){ r.x + 4, y + 2, r.width - 8, r.y + r.height - y - 12 };
    if (n == 0) {
        ui_text("Personne en attente.", x, y + 16, 16, W_REGULAR, COL_MUTED);
        return;
    }
    off = ui_scroll_begin("queue", list, (float)n * row_h + 8);
    for (i = 0; i < G.q.n_active; i++) {
        const Ticket *t = &G.q.active[i];
        float ry;
        if (t->status != TS_WAITING) continue;
        ry = y + 10 + off + (float)pos * row_h;
        pos++;
        if (pos == 1) ui_rrect((Rectangle){ x - 8, ry - 7, w + 16, row_h - 4 }, 8, COL_BRAND_SOFT);
        snprintf(buf, sizeof(buf), "%d", pos);
        ui_text(buf, xs[0], ry, 17, W_BOLD, COL_TEXT);
        snprintf(buf, sizeof(buf), "N° %lld", (long long)t->number);
        ui_text(buf, xs[1], ry, 17, W_BOLD, COL_BRAND);
        format_clock(t->created_at, clock, sizeof(clock));
        ui_text(clock, xs[2], ry, 16, W_REGULAR, COL_TEXT);
        format_minutes(queue_estimated_wait(pos - 1, G.q.service.average_duration), wait, sizeof(wait));
        ui_text(wait, xs[3], ry, 16, W_REGULAR, COL_TEXT);
    }
    ui_scroll_end();
}

static bool history_match(ticket_status s)
{
    switch (G.hist_filter) {
    case 1: return s == TS_DONE;
    case 2: return s == TS_CANCELLED;
    case 3: return s == TS_ABSENT;
    default: return true;
    }
}

static void draw_history(Rectangle r)
{
    static const char *filters[4] = { "Tous", "Terminés", "Annulés", "Absents" };
    static const char *cols[3] = { "N°", "STATUT", "HEURE" };
    float x = r.x + 22, y = r.y + 20, w = r.width - 44, off, row_h = 42;
    float xs[3] = { x, x + w * 0.3f, x + w * 0.76f };
    char buf[32], clock[16];
    size_t i, n = 0;
    int k = 0;
    Rectangle list;

    ui_card(r);
    section_title("Historique", x, y);
    y += 38;
    G.hist_filter = ui_segmented(filters, 4, G.hist_filter, (Rectangle){ x, y, w, 40 });
    y += 54;
    table_header(cols, xs, 3, y);
    y += 24;
    DrawRectangleRec((Rectangle){ x, y, w, 1 }, COL_BORDER);
    for (i = 0; i < G.q.n_history; i++) if (history_match(G.q.history[i].status)) n++;
    if (n == 0) {
        ui_text("Aucun ticket traité.", x, y + 16, 16, W_REGULAR, COL_MUTED);
        return;
    }
    list = (Rectangle){ r.x + 4, y + 2, r.width - 8, r.y + r.height - y - 12 };
    off = ui_scroll_begin("history", list, (float)n * row_h + 8);
    for (i = 0; i < G.q.n_history; i++) {
        const Ticket *t = &G.q.history[i];
        float ry;
        if (!history_match(t->status)) continue;
        ry = y + 10 + off + (float)k * row_h;
        k++;
        snprintf(buf, sizeof(buf), "N° %lld", (long long)t->number);
        ui_text(buf, xs[0], ry + 3, 17, W_BOLD, COL_TEXT);
        status_chip(t->status, xs[1], ry);
        format_clock(t->ended_at ? t->ended_at : t->created_at, clock, sizeof(clock));
        ui_text(clock, xs[2], ry + 3, 16, W_REGULAR, COL_TEXT);
    }
    ui_scroll_end();
}

static void draw_tools(Rectangle r)
{
    float x = r.x + 22, y = r.y + 20, w = r.width - 44;
    bool find;

    ui_card(r);
    section_title("Rechercher un ticket", x, y);
    y += 36;
    G.find.digits_only = true;
    G.find.max_chars = 9;
    find = ui_textfield("find-number", &G.find, (Rectangle){ x, y, w - 130, 44 }, "Numéro, ex. 12");
    find |= ui_button("Chercher", (Rectangle){ x + w - 120, y, 120, 44 }, BTN_SECONDARY, true);
    if (find) do_find();
    y += 54;
    if (G.find_result[0]) {
        char shown[240];
        ui_ellipsize(G.find_result, w, 15, W_BOLD, shown, sizeof(shown));
        ui_text(shown, x, y, 15, W_BOLD, G.find_color);
    }
    y += 34;
    DrawRectangleRec((Rectangle){ x, y, w, 1 }, COL_BORDER);
    y += 18;
    section_title("Exporter l'historique", x, y);
    y += 30;
    ui_text_wrapped("Tous les tickets du service au format CSV (Excel, LibreOffice).", x, y,
                    w - 160, 14, W_REGULAR, COL_MUTED);
    if (ui_button("Exporter CSV", (Rectangle){ x + w - 150, y - 4, 150, 44 }, BTN_SECONDARY, true))
        do_export();
    y += 50;
    if (G.export_msg[0]) {
        char shown[720];
        ui_ellipsize(G.export_msg, w, 14, W_BOLD, shown, sizeof(shown));
        ui_text(shown, x, y, 14, W_BOLD, G.export_color);
    }
}

static void draw_journal(Rectangle r)
{
    float x = r.x + 22, y = r.y + 20, w = r.width - 44, off, row_h = 46;
    Rectangle list;
    size_t i;

    ui_card(r);
    section_title("Activité récente", x, y);
    ui_chip("journal", x + ui_measure("Activité récente", 19, W_BOLD).x + 12, y - 2,
            COL_MUTED, COL_BG);
    y += 38;
    if (G.n_journal == 0) {
        ui_text("Aucune activité pour l'instant.", x, y + 6, 16, W_REGULAR, COL_MUTED);
        return;
    }
    list = (Rectangle){ r.x + 4, y, r.width - 8, r.y + r.height - y - 12 };
    off = ui_scroll_begin("journal", list, (float)G.n_journal * row_h);
    for (i = 0; i < G.n_journal; i++) {
        /* "YYYY-MM-DD HH:MM:SS | service=ID | message" */
        const char *line = G.journal[i];
        const char *msg = strrchr(line, '|');
        char when[16] = "", shown[SQ_JOURNAL_LINE];
        float ry = y + off + (float)i * row_h;
        if (strlen(line) >= 19) { memcpy(when, line + 11, 8); when[8] = '\0'; }
        msg = msg ? msg + 2 : line;
        DrawCircleV((Vector2){ x + 4, ry + 10 }, 4, COL_BRAND_1);
        ui_text(when, x + 18, ry + 1, 13, W_BOLD, COL_MUTED);
        ui_ellipsize(msg, w - 20, 15, W_REGULAR, shown, sizeof(shown));
        ui_text(shown, x + 18, ry + 19, 15, W_REGULAR, COL_TEXT);
    }
    ui_scroll_end();
}

static void draw_service(void)
{
    float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
    float pad = 28, x = pad, y = TOPBAR_H + 22, total = sw - 2 * pad, gap = 18;
    float c1, c2, c3, col_h, sw3;
    char buf[64], wait[32];
    long waiting = 0;
    size_t i;

    ClearBackground(COL_BG);
    draw_topbar();
    if (!G.has_service) { draw_service_setup(); return; }
    if (!G.q_loaded) return;

    /* header: service name, rename */
    if (G.renaming) {
        bool save;
        G.svc_name.max_chars = SQ_MAX_NAME;
        save = ui_textfield("service-name", &G.svc_name, (Rectangle){ x, y, 460, 46 }, NULL);
        save |= ui_button("Enregistrer", (Rectangle){ x + 474, y, 150, 46 }, BTN_PRIMARY,
                          G.svc_name.len > 0);
        if (save) do_save_service_name();
        if (ui_button("Annuler", (Rectangle){ x + 634, y, 110, 46 }, BTN_GHOST, true))
            G.renaming = false;
    } else {
        char name[160];
        ui_text("Tableau de bord du service", x, y - 2, 14, W_BOLD, COL_MUTED);
        ui_ellipsize(G.q.service.name, total - 200, 30, W_BOLD, name, sizeof(name));
        ui_text(name, x, y + 16, 30, W_BOLD, COL_TEXT);
        if (ui_button("Renommer", (Rectangle){ x + ui_measure(name, 30, W_BOLD).x + 18, y + 16, 120, 38 },
                      BTN_GHOST, true)) {
            G.renaming = true;
            ui_field_set(&G.svc_name, G.q.service.name);
            ui_focus("service-name");
        }
    }
    y += 70;

    /* statistics */
    for (i = 0; i < G.q.n_active; i++) if (G.q.active[i].status == TS_WAITING) waiting++;
    sw3 = (total - 2 * gap) / 3;
    snprintf(buf, sizeof(buf), "%ld", waiting);
    stat_card((Rectangle){ x, y, sw3, 80 }, buf, "en attente", COL_WARN);
    format_minutes(G.q.service.average_duration, wait, sizeof(wait));
    stat_card((Rectangle){ x + sw3 + gap, y, sw3, 80 }, wait, "par client (moyenne réelle)", COL_BRAND_1);
    snprintf(buf, sizeof(buf), "N° %lld", (long long)G.q.service.last_number);
    stat_card((Rectangle){ x + 2 * (sw3 + gap), y, sw3, 80 }, buf, "dernier numéro distribué",
              COL_ACCENT);
    y += 80 + gap;

    /* three columns */
    col_h = sh - y - 24;
    c1 = total * 0.38f;
    c2 = total * 0.28f;
    c3 = total - c1 - c2 - 2 * gap;
    draw_counter((Rectangle){ x, y, c1, 300 });
    draw_waiting((Rectangle){ x, y + 300 + gap, c1, col_h - 300 - gap });
    draw_history((Rectangle){ x + c1 + gap, y, c2, col_h });
    draw_tools((Rectangle){ x + c1 + c2 + 2 * gap, y, c3, 290 });
    draw_journal((Rectangle){ x + c1 + c2 + 2 * gap, y + 290 + gap, c3, col_h - 290 - gap });
}

/* ------------------------------------------------------------------ */
/* main loop                                                          */

static Sound make_beep(void)
{
    const int rate = 44100, frames = rate * 18 / 100;
    short *data = malloc(sizeof(short) * (size_t)frames);
    Wave w;
    Sound s;
    int i;

    memset(&s, 0, sizeof(s));
    if (data == NULL) return s;
    for (i = 0; i < frames; i++) {
        double t = (double)i / rate;
        double env = fmin(1.0, fmin(t / 0.01, (double)(frames - i) / (rate * 0.04)));
        data[i] = (short)(sin(2 * PI * 880.0 * t) * 0.35 * env * 32767);
    }
    w.frameCount = (unsigned int)frames;
    w.sampleRate = (unsigned int)rate;
    w.sampleSize = 16;
    w.channels = 1;
    w.data = data;
    s = LoadSoundFromWave(w);
    free(data);
    return s;
}

int gui_run(const GuiConfig *cfg)
{
    int status;

    memset(&G, 0, sizeof(G));
    G.cfg = *cfg;
    G.screen = SCR_LOGIN;
    G.l_email.max_chars = G.r_email.max_chars = SQ_MAX_EMAIL;
    G.l_pass.max_chars = G.r_pass.max_chars = SQ_MAX_PASSWORD;
    G.l_pass.password = G.r_pass.password = G.r_code.password = true;
    G.r_code.max_chars = SQ_MAX_CODE;
    G.search.max_chars = 60;
    avl_init(&G.alerts);

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    InitWindow(1360, 860, "SmartQueue — gestion de files d'attente");
    if (!IsWindowReady()) {
        fprintf(stderr, "cannot open a window (is a display available?)\n");
        return 1;
    }
    SetWindowMinSize(1180, 760);
    SetTargetFPS(60);
    SetExitKey(KEY_NULL);                    /* Escape must not close the app */
    ui_init(cfg->script, cfg->shot_dir);
    if (!ui_scripted()) {
        InitAudioDevice();
        G.audio = IsAudioDeviceReady();
        if (G.audio) G.beep = make_beep();
    }
    ui_focus("login-email");

    while (ui_begin_frame()) {
        if (G.screen != SCR_LOGIN && ui_time() >= G.next_refresh) refresh_now();
        if (G.beeps_left > 0 && ui_time() >= G.next_beep) {
            PlaySound(G.beep);
            G.beeps_left--;
            G.next_beep = ui_time() + 0.32;
        }
        BeginDrawing();
        switch (G.screen) {
        case SCR_LOGIN:   draw_login(); break;
        case SCR_CLIENT:  draw_client(); break;
        case SCR_SERVICE: draw_service(); break;
        }
        draw_toast();
        ui_end_frame();
        EndDrawing();
    }

    status = ui_script_status();
    clear_session();
    avl_free(&G.alerts);
    if (G.audio) {
        UnloadSound(G.beep);
        CloseAudioDevice();
    }
    ui_shutdown();
    CloseWindow();
    return status;
}
