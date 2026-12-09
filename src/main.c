/* main.c - SmartQueue desktop application (C + raylib)
 *
 * By default every file lives in the folder of the program (or in the
 * current folder when that one is read-only), so the app works the same
 * when it is double-clicked or started from a terminal.
 *
 * Settings (environment variables, or the same KEY = value lines in
 * smartqueue.conf; environment variables win):
 *   DB_PATH                  data file (default <folder>/smartqueue.db)
 *   LOG_PATH                 activity journal (default <folder>/smartqueue.log,
 *                            empty = disabled)
 *   SERVICE_ACTIVATION_CODE  code asked when creating a *service* account
 *                            (unset = no code needed)
 *   EXPORT_DIR               folder of the CSV exports (default <folder>)
 *   CONFIG_PATH              other configuration file
 * Testing only:
 *   SQ_UI_SCRIPT             GUI scenario to play (see tests/gui_scenario.txt)
 *   SQ_SCREENSHOT_DIR        where the scenario saves its screenshots
 *
 * Several windows can be opened on the same data file (for example one at
 * the counter and one for a client): they stay in sync. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "auth.h"
#include "compat.h"
#include "db.h"
#include "fileio.h"
#include "gui.h"
#include "raylib.h"

static char g_dir[1024];          /* folder of the data files, ends with '/' */
static char g_db[1100], g_log[1100], g_conf[1100];

static void choose_folder(void)
{
    const char *app = GetApplicationDirectory();   /* raylib, ends with '/' */
    if (app != NULL && app[0] != '\0' && sq_dir_writable(app))
        snprintf(g_dir, sizeof(g_dir), "%s", app);
    else
        snprintf(g_dir, sizeof(g_dir), "./");
    snprintf(g_db, sizeof(g_db), "%ssmartqueue.db", g_dir);
    snprintf(g_log, sizeof(g_log), "%ssmartqueue.log", g_dir);
    snprintf(g_conf, sizeof(g_conf), "%ssmartqueue.conf", g_dir);
}

static const char *env_or(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return (v != NULL && v[0] != '\0') ? v : fallback;
}

static void load_config(void)
{
    const char *explicit_path = getenv("CONFIG_PATH");
    const char *path = (explicit_path && explicit_path[0]) ? explicit_path : g_conf;
    int n = config_load(path);
    if (n >= 0)
        printf("config: %d setting(s) read from %s\n", n, path);
    else if (explicit_path && explicit_path[0])
        fprintf(stderr, "warning: cannot read CONFIG_PATH '%s'\n", path);
}

int main(void)
{
    GuiConfig cfg;
    const char *db_path, *log_path;
    Db *db;
    int status;

    choose_folder();
    load_config();
    db_path = env_or("DB_PATH", g_db);
    log_path = getenv("LOG_PATH") ? getenv("LOG_PATH") : g_log;

    if (auth_init(0) != 0) {
        fprintf(stderr, "error: no secure random source available\n");
        return 1;
    }
    db = db_open(db_path);
    if (db == NULL) {
        fprintf(stderr, "error: cannot open the data file %s\n", db_path);
        return 1;
    }
    if (journal_open(log_path) != 0)
        fprintf(stderr, "warning: cannot open the journal %s (disabled)\n", log_path);

    memset(&cfg, 0, sizeof(cfg));
    cfg.db = db;
    cfg.activation_code = getenv("SERVICE_ACTIVATION_CODE");
    cfg.export_dir = env_or("EXPORT_DIR", g_dir);
    cfg.script = getenv("SQ_UI_SCRIPT");
    cfg.shot_dir = env_or("SQ_SCREENSHOT_DIR", ".");
    printf("SmartQueue: data %s, journal %s, service sign-up %s\n", db_path,
           journal_path() ? journal_path() : "(disabled)",
           (cfg.activation_code && cfg.activation_code[0]) ? "requires the activation code"
                                                            : "open (no code configured)");

    journal_log(0, "démarrage de SmartQueue");
    status = gui_run(&cfg);
    journal_log(0, "arrêt de SmartQueue");

    journal_close();
    db_close(db);
    auth_shutdown();
    return status;
}
