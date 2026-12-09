/* Usermods: features few boards want, each in its own ESP-IDF component under firmware/usermods/<name>/, that the
 * core never names. A usermod describes itself with one HL_USERMOD() descriptor: a name, what the page shows, and the
 * hooks it uses. The linker gathers every descriptor into one table (usermods.lf: KEEP, SORT by name, SURROUND), the
 * way ESP-IDF registers its trace encoders and Zephyr its iterable sections, and the core calls the hooks from that
 * table at fixed points. Adding a usermod is adding its directory; leaving it out is its Kconfig option.
 *
 * Every usermod is off on every board until it is switched on for that board (the page's Usermods section, or
 * POST /api/usermods?name=<name>&on=1). The core keeps that choice in NVS ("hdmilight": um_<name>) and tells the
 * usermod through `enable`. The splitter, board and CEC hooks are only called while it is on, so a usermod that is
 * off leaves the board exactly as it would be without it.
 *
 * A usermod's component (see firmware/usermods/README.md):
 *   - registers with WHOLE_ARCHIVE: nothing calls into a usermod by name, so the linker would otherwise drop it;
 *   - PRIV_REQUIRES main, for this header and the core's API (app.h, oneboard.h);
 *   - owns its settings in NVS and its HTTP routes, and may embed a script for the page (`ui`).
 *
 * Hooks run on the task that calls them; none may block for long:
 *   init             boot, before the splitter and CEC start, with the stored on/off: load its settings
 *   enable           switched on or off from the page, live
 *   register_http    once, when the web server starts: its own routes (on or off; answer 409 while off)
 *   board_json       /api/board, while on: add its own object (web server task)
 *   splitter_setup   the splitter is about to be set up, while on: may change the layout (splitter task)
 *   splitter_tick    every 20 ms splitter tick while it runs, while on (splitter task)
 *   cec_frame        every CEC frame heard, while on (CEC task, 6 KB of stack)
 *   level_get/set    a 1..100 % level another usermod may step (the remote buttons do), named by level_title
 *                    ("TV picture"); get returns -1 while it cannot be changed. Called from other usermods' hooks,
 *                    only while this usermod is on.
 *   ui               a script the page loads (GET /api/usermods/ui?name=<name>): it calls hlUsermod(name, handlers),
 *                    see www/index.html. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "cJSON.h"
#include "gsv_app.h"

typedef struct hl_usermod {
    const char *name;                     /* short id: letters and digits, at most 12 (NVS key um_<name>) */
    const char *title;                    /* shown on the page */
    const char *about;
    void      (*init)(bool on);
    void      (*enable)(bool on);
    esp_err_t (*register_http)(httpd_handle_t httpd);
    void      (*board_json)(cJSON *board);
    void      (*splitter_setup)(gsv_system *s);
    void      (*splitter_tick)(gsv_system *s);
    void      (*cec_frame)(const uint8_t *data, int len);
    const char *level_title;
    int       (*level_get)(void);
    void      (*level_set)(int pct);
    const char *ui;                       /* NUL-terminated (EMBED_TXTFILES) */
} hl_usermod_t;

/* Register a usermod: HL_USERMOD(tvdim) = { .name = "tvdim", ... }; one per usermod, at file scope. */
#define HL_USERMOD(id) \
    __attribute__((used, section(".hl_usermod_desc." #id))) const hl_usermod_t hl_usermod_##id

/* the table the linker built */
extern const hl_usermod_t _hl_usermod_array_start, _hl_usermod_array_end;
#define HL_USERMOD_FOREACH(m) for (const hl_usermod_t *m = &_hl_usermod_array_start; m < &_hl_usermod_array_end; m++)

const hl_usermod_t *hl_usermod_find(const char *name);   /* NULL if not in this firmware */
bool hl_usermod_is_on(const hl_usermod_t *m);

/* ---- the core's side (usermods.c), called from the places the hooks are named after ---- */
void      hl_usermods_init(void);
esp_err_t hl_usermods_register_http(httpd_handle_t httpd);   /* GET|POST /api/usermods, GET /api/usermods/ui, and each usermod's */
void      hl_usermods_board_json(cJSON *board);
void      hl_usermods_splitter_setup(gsv_system *s);
void      hl_usermods_splitter_tick(gsv_system *s);
void      hl_usermods_cec_frame(const uint8_t *data, int len);
