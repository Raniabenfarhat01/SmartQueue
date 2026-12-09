/* gui.h - the SmartQueue window (raylib): login, client and service screens */
#ifndef SQ_GUI_H
#define SQ_GUI_H

#include "db.h"

typedef struct {
    Db *db;
    const char *activation_code;   /* NULL/empty: service accounts need no code */
    const char *export_dir;        /* where CSV exports are written */
    const char *script;            /* GUI test script, or NULL */
    const char *shot_dir;          /* screenshots of the test script */
} GuiConfig;

/* Opens the window and runs until it is closed. Returns the exit status. */
int gui_run(const GuiConfig *cfg);

#endif
