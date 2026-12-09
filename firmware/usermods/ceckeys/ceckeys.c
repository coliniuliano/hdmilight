/* Remote buttons over CEC, a usermod: buttons on the TV's remote that the TV passes on over CEC step a level up or
 * down in 20 % steps (a level between steps goes to the next step in that direction). The levels are the lights'
 * brightness and every usermod's level (usermod.h: level_get/level_set, e.g. TV dimming's "TV picture"). The lights
 * go to the output's Off below 20 % (brightness itself is 1..100) and come back at 20 % in the mode they were in;
 * a usermod's level stops at 1 %.
 *
 * The board hears every frame on the bus (cec.c) without taking part, so a button press shows up as the TV's
 * <User Control Pressed> or <Vendor Remote Button Down> to whichever device is active (cec_button_key; every other
 * frame is ignored). That device still gets it: map buttons it does nothing with.
 *
 * Learning: arm an action, then press the button LEARN_PRESSES times in a row within LEARN_S seconds. A different
 * press in between starts the count again, so a stray press, or a vendor code that changes from press to press,
 * never gets learned. The button is then that action's (and is taken off any other). While learning, presses do
 * nothing else. One button per action, kept in NVS ("hdmilight": ceckeys_map, by action name).
 *
 *   GET  /api/ceckeys     {"learning","learn_s","presses","need","last","actions":[{"name","title","key"}]}
 *   POST /api/ceckeys?learn=<action>   arm learning     ?clear=<action>  forget its button     ?cancel=1
 *   POST /api/ceckeys?set=<action>&key=44:4b   give an action a button without learning it (the key as /api/ceckeys shows it)
 * Actions are lights_up, lights_down and <usermod>_up, <usermod>_down. 409 while the usermod is off. */
#include "usermod.h"
#include "cec_core.h"
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "ceckeys";
#define LEARN_S       20
#define LEARN_PRESSES 3         /* the same button this many times in a row */
#define RETRY_US      150000    /* the same press again this soon is the sender repeating an unacknowledged frame
                                 * (a held button repeats every 200 to 450 ms and does count) */
#define STEP          20
#define MAP_MAX       8         /* buttons kept */

typedef struct { uint8_t len, key[CEC_KEY_MAX]; } btn_t;
typedef struct { char action[20]; btn_t btn; } map_t;    /* action "" = free */

static volatile bool s_on;
static map_t         s_map[MAP_MAX];
static int           s_on_mode;             /* the output mode (0 live, 2 one colour) to go back to when the lights come on */
static char          s_learn[20];           /* action being learned, "" if none */
static int64_t       s_learn_until;
static btn_t         s_cand;                /* while learning: the button pressed... */
static int           s_cand_n;              /* ...and how many times in a row */
static btn_t         s_prev;                /* the last press, to drop the sender's repeats */
static int64_t       s_prev_t;
static char          s_last[64];            /* the last button heard, and what it did */
static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;

static bool same(const btn_t *a, const btn_t *b) { return a->len == b->len && !memcmp(a->key, b->key, a->len); }

static void key_hex(const btn_t *k, char *out, size_t n)
{
    int w = 0; out[0] = 0;
    for (int i = 0; i < k->len; i++) w += snprintf(out + w, n - w, "%s%02x", i ? ":" : "", k->key[i]);
}

/* ---- actions: "lights" or a usermod with a level, then _up or _down ---- */
/* what an action steps: *mod = NULL for the lights. false if there is no such action in this firmware */
static bool parse(const char *action, const hl_usermod_t **mod, int *dir)
{
    const char *u = strrchr(action, '_');
    if (!u || (strcmp(u, "_up") && strcmp(u, "_down"))) return false;
    *dir = u[1] == 'u' ? 1 : -1;
    char name[16];
    if ((size_t)(u - action) >= sizeof name) return false;
    memcpy(name, action, u - action); name[u - action] = 0;
    *mod = NULL;
    if (!strcmp(name, "lights")) return true;
    *mod = hl_usermod_find(name);
    return *mod && (*mod)->level_get && (*mod)->level_set;
}

static bool action_ok(const char *action) { const hl_usermod_t *m; int dir; return parse(action, &m, &dir); }

/* the next step from cur in direction dir: bottom, 20, 40, 60, 80, 100 */
static int step(int cur, int dir, int bottom)
{
    int v = dir > 0 ? (cur / STEP + 1) * STEP : ((cur + STEP - 1) / STEP - 1) * STEP;
    return v < STEP ? bottom : v > 100 ? 100 : v;
}

static void lights(int dir, char *msg, size_t n)
{
    /* brightness is 1..100 everywhere; the step below 20 % is the output's Off (as on the page and in HA) */
    hl_cfg_t c = *hl_app_cfg();
    const bool off = c.out_mode == 1;
    if (!off) s_on_mode = c.out_mode;
    const int to = step(off ? 0 : c.brightness_pct, dir, 0);
    if (to == 0) {
        if (!off) hl_app_set_output(1, NULL);
        snprintf(msg, n, "lights off");
        return;
    }
    if (to != c.brightness_pct) { c.brightness_pct = (uint8_t)to; hl_app_apply_config(&c); }
    if (off) hl_app_set_output(s_on_mode, NULL);
    snprintf(msg, n, "lights at %d %%", to);
}

static void act(const char *action, char *msg, size_t n)
{
    const hl_usermod_t *m; int dir;
    if (!parse(action, &m, &dir)) { snprintf(msg, n, "%s is not in this firmware", action); return; }
    if (!m) { lights(dir, msg, n); return; }
    if (!hl_usermod_is_on(m)) { snprintf(msg, n, "%s is off", m->title); return; }
    const int cur = m->level_get();
    if (cur < 0) { snprintf(msg, n, "%s cannot be changed now", m->level_title); return; }
    const int to = step(cur, dir, 1);
    if (to != cur) m->level_set(to);
    snprintf(msg, n, "%s at %d %%", m->level_title, to);
}

/* ---- settings ---- */
static void save(void)
{
    map_t m[MAP_MAX];
    taskENTER_CRITICAL(&s_mux); memcpy(m, s_map, sizeof m); taskEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (nvs_open("hdmilight", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "ceckeys_map", m, sizeof m);
    nvs_commit(h); nvs_close(h);
}

/* the map's entry for this action, or a free one; -1 if full. Under s_mux. */
static int slot(const char *action)
{
    int free = -1;
    for (int i = 0; i < MAP_MAX; i++) {
        if (!strcmp(s_map[i].action, action)) return i;
        if (!s_map[i].action[0] && free < 0) free = i;
    }
    return free;
}

/* give an action this button, taking it off any other; false if the map is full. Under s_mux. */
static bool assign(const char *action, const btn_t *k)
{
    for (int i = 0; i < MAP_MAX; i++) if (s_map[i].action[0] && same(&s_map[i].btn, k)) s_map[i].action[0] = 0;
    const int i = slot(action);
    if (i < 0) return false;
    strcpy(s_map[i].action, action); s_map[i].btn = *k;
    return true;
}

/* "44:4b" -> a button; false unless it is a button press as cec_button_key reads one */
static bool parse_key(const char *s, btn_t *k)
{
    uint8_t frame[1 + CEC_KEY_MAX] = { 0 };
    int n = 0;
    while (*s && n < CEC_KEY_MAX) {
        char *end; const long v = strtol(s, &end, 16);
        if (end == s || v < 0 || v > 0xff) return false;
        frame[1 + n++] = (uint8_t)v;
        s = *end == ':' ? end + 1 : end;
        if (*end && *end != ':') return false;
    }
    if (*s) return false;
    k->len = (uint8_t)cec_button_key(frame, 1 + n, k->key);
    return k->len == n;
}

/* ---- hooks ---- */
static void init(bool on)
{
    s_on = on;
    nvs_handle_t h; size_t n = sizeof s_map;
    if (nvs_open("hdmilight", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "ceckeys_map", s_map, &n) != ESP_OK || n != sizeof s_map) memset(s_map, 0, sizeof s_map);
        nvs_close(h);
    }
    for (int i = 0; i < MAP_MAX; i++) {
        s_map[i].action[sizeof s_map[i].action - 1] = 0;
        if (s_map[i].btn.len > CEC_KEY_MAX) s_map[i].action[0] = 0;
    }
}

static void enable(bool on)
{
    s_on = on;
    if (!on) { taskENTER_CRITICAL(&s_mux); s_learn[0] = 0; taskEXIT_CRITICAL(&s_mux); }
}

static void on_cec_frame(const uint8_t *data, int len)
{
    btn_t k = { 0 };
    if (!(k.len = (uint8_t)cec_button_key(data, len, k.key))) return;
    const int64_t now = esp_timer_get_time();
    if (same(&k, &s_prev) && now - s_prev_t < RETRY_US) return;
    s_prev = k; s_prev_t = now;

    char hex[3 * CEC_KEY_MAX], msg[48] = "not mapped", action[sizeof s_learn] = "", learned[sizeof s_learn] = "";
    key_hex(&k, hex, sizeof hex);
    int learning = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_learn[0] && now < s_learn_until) {
        if (s_cand_n && same(&s_cand, &k)) s_cand_n++;
        else { s_cand = k; s_cand_n = 1; }
        learning = s_cand_n;
        if (s_cand_n >= LEARN_PRESSES) {
            if (assign(s_learn, &k)) strcpy(learned, s_learn);
            s_learn[0] = 0; s_cand_n = 0;
        }
    }
    for (int i = 0; i < MAP_MAX; i++) if (s_map[i].action[0] && same(&s_map[i].btn, &k)) { strcpy(action, s_map[i].action); break; }
    taskEXIT_CRITICAL(&s_mux);

    if (learned[0]) { save(); snprintf(msg, sizeof msg, "learned for %s", learned); }
    else if (learning) snprintf(msg, sizeof msg, "learning, %d of %d presses", learning, LEARN_PRESSES);
    else if (action[0]) act(action, msg, sizeof msg);
    ESP_LOGI(TAG, "button %s: %s", hex, msg);
    taskENTER_CRITICAL(&s_mux); snprintf(s_last, sizeof s_last, "%s: %s", hex, msg); taskEXIT_CRITICAL(&s_mux);
}

/* ---- HTTP ---- */
static void add_action(cJSON *arr, const char *name, const char *title, const map_t *m)
{
    char hex[3 * CEC_KEY_MAX] = "";
    for (int i = 0; i < MAP_MAX; i++) if (!strcmp(m[i].action, name)) key_hex(&m[i].btn, hex, sizeof hex);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddStringToObject(o, "title", title);
    cJSON_AddStringToObject(o, "key", hex);
    cJSON_AddItemToArray(arr, o);
}

static esp_err_t h_ceckeys(httpd_req_t *req)
{
    char q[96], v[sizeof s_learn], key[3 * CEC_KEY_MAX];
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!s_on) { httpd_resp_set_status(req, "409 Conflict"); return httpd_resp_sendstr(req, "{\"error\":\"the remote buttons usermod is off on this board\"}"); }
    if (req->method == HTTP_POST) {
        bool ok = false;
        if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
            if (httpd_query_key_value(q, "learn", v, sizeof v) == ESP_OK && action_ok(v)) {
                taskENTER_CRITICAL(&s_mux); strcpy(s_learn, v); s_cand_n = 0; s_learn_until = esp_timer_get_time() + LEARN_S * 1000000LL; taskEXIT_CRITICAL(&s_mux);
                ESP_LOGI(TAG, "press the button for %s %d times", v, LEARN_PRESSES);
                ok = true;
            } else if (httpd_query_key_value(q, "set", v, sizeof v) == ESP_OK && action_ok(v)) {
                btn_t k;
                if (httpd_query_key_value(q, "key", key, sizeof key) == ESP_OK && parse_key(key, &k)) {
                    taskENTER_CRITICAL(&s_mux); ok = assign(v, &k); taskEXIT_CRITICAL(&s_mux);
                    if (ok) { save(); ESP_LOGI(TAG, "button %s set for %s", key, v); }
                }
            } else if (httpd_query_key_value(q, "clear", v, sizeof v) == ESP_OK && action_ok(v)) {
                taskENTER_CRITICAL(&s_mux); for (int i = 0; i < MAP_MAX; i++) if (!strcmp(s_map[i].action, v)) s_map[i].action[0] = 0; taskEXIT_CRITICAL(&s_mux);
                save(); ok = true;
            } else if (httpd_query_key_value(q, "cancel", v, sizeof v) == ESP_OK) {
                taskENTER_CRITICAL(&s_mux); s_learn[0] = 0; taskEXIT_CRITICAL(&s_mux); ok = true;
            }
        }
        if (!ok) { httpd_resp_set_status(req, "400 Bad Request"); return httpd_resp_sendstr(req, "{\"error\":\"learn, set (with a key), clear or cancel, with an action name\"}"); }
    }
    map_t m[MAP_MAX]; char last[sizeof s_last], learn[sizeof s_learn]; int presses; int64_t until;
    taskENTER_CRITICAL(&s_mux);
    memcpy(m, s_map, sizeof m); memcpy(last, s_last, sizeof last); strcpy(learn, s_learn); until = s_learn_until; presses = s_cand_n;
    taskEXIT_CRITICAL(&s_mux);
    const int64_t left = until - esp_timer_get_time();
    if (left <= 0) learn[0] = 0;

    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "learning", learn);
    cJSON_AddNumberToObject(j, "learn_s", learn[0] ? (int)((left + 999999) / 1000000) : 0);
    cJSON_AddNumberToObject(j, "presses", learn[0] ? presses : 0);
    cJSON_AddNumberToObject(j, "need", LEARN_PRESSES);
    cJSON_AddStringToObject(j, "last", last);
    cJSON *arr = cJSON_AddArrayToObject(j, "actions");
    add_action(arr, "lights_up", "Lights brighter", m);
    add_action(arr, "lights_down", "Lights dimmer", m);
    HL_USERMOD_FOREACH(u) {
        if (!u->level_get || !u->level_set) continue;
        char name[sizeof s_learn], title[48];
        snprintf(name, sizeof name, "%s_up", u->name);   snprintf(title, sizeof title, "%s brighter", u->level_title); add_action(arr, name, title, m);
        snprintf(name, sizeof name, "%s_down", u->name); snprintf(title, sizeof title, "%s dimmer", u->level_title);   add_action(arr, name, title, m);
    }
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!s) return httpd_resp_send_500(req);
    esp_err_t r = httpd_resp_sendstr(req, s);
    free(s);
    return r;
}

static esp_err_t register_http(httpd_handle_t httpd)
{
    const httpd_uri_t get = { "/api/ceckeys", HTTP_GET, h_ceckeys, NULL }, post = { "/api/ceckeys", HTTP_POST, h_ceckeys, NULL };
    esp_err_t e = httpd_register_uri_handler(httpd, &get);
    return e == ESP_OK ? httpd_register_uri_handler(httpd, &post) : e;
}

extern const char ceckeys_js[] asm("_binary_ceckeys_js_start");

HL_USERMOD(ceckeys) = {
    .name = "ceckeys",
    .title = "Remote buttons",
    .about = "Buttons on the TV's remote step the lights' brightness (down to off) or another usermod's level, such as "
             "the TV picture (down to 1 %), up and down by 20 %. Only buttons the TV passes on over CEC work, and the "
             "playing device gets them too: pick ones it ignores.",
    .init = init,
    .enable = enable,
    .register_http = register_http,
    .cec_frame = on_cec_frame,
    .ui = ceckeys_js,
};
