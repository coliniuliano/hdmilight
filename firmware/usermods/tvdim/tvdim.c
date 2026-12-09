/* TV dimming, a usermod: dims the TV's picture while the LEDs keep seeing it at full level, for a 1080p source.
 *
 * The GSV2001 has one Tx core, and the only matrix that can scale the picture is in it; a pass-through output never
 * goes near it (measured 2026-12-08: a matrix on the core dimmed the capture chip's picture and left the TV's alone).
 * So in "dimmable" mode the outputs swap roles: the TV takes the core, with the gain in its matrix
 * (gsv_k1_tx_gain_x1000), and the capture chip gets the pass-through (passthrough_txb). No downscaler in that mode,
 * so it is for 1080p sources: a 4K source would reach the MS2130 as 4K, more than the 4K30 it takes. A YCbCr 4:2:0
 * picture cannot be scaled.
 *
 * The level is a light level: the matrix scales the gamma-encoded signal, and a display turns a signal level v into
 * light of about v^2.2, so a light level L needs a signal gain of L^(1/2.2) (50 % -> 0.73, 1 % -> 0.12).
 *
 * Settings in NVS ("hdmilight": tvdim_mode, tvdim_on, tvdim_pct).
 *   GET|POST /api/tvdim?mode=0|1&on=0|1&pct=1..100   the settings; 409 while the usermod is off
 * /api/board carries "tvdim" while it is on; tvdim.js puts the "TV picture" setting in the page's TV section. */
#include "usermod.h"
#include "oneboard.h"
#include <math.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "gsv_sdk.h"

static const char *TAG = "tvdim";
#define REFRESH_US 1000000          /* the SDK resets the core's matrix on stream changes: put the gain back this often */

static volatile bool    s_on;       /* the usermod is on for this board */
static volatile uint8_t s_mode;     /* 1 = TV on the core (dimmable), capture chip the pass-through */
static volatile uint8_t s_want;     /* the gain is wanted */
static volatile uint8_t s_pct = 70; /* TV light level, 1..100 % */
static volatile bool    s_dirty;    /* apply at the next tick instead of the next refresh */
static volatile int8_t  s_state = -2;   /* gsv_tx_csc_gain_refresh's last answer: 1 dimmed, 0 as it is, -1 cannot; -2 no picture */
static gsv_system      *s_sys;      /* the splitter as last set up */

static bool dimmable(void) { return s_on && s_mode; }
static uint16_t gain(void) { return s_want ? (uint16_t)(powf(s_pct / 100.0f, 1 / 2.2f) * 1000 + 0.5f) : 1000; }
static bool running(void) { return dimmable() && s_sys && s_sys->passthrough_txb; }   /* the splitter is set up that way now */

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("hdmilight", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "tvdim_mode", s_mode); nvs_set_u8(h, "tvdim_on", s_want); nvs_set_u8(h, "tvdim_pct", s_pct);
    nvs_commit(h); nvs_close(h);
}

/* a change of layout needs the splitter set up again; the rest applies at the next tick */
static void changed(bool was_dimmable)
{
    if (dimmable() != was_dimmable) {
        ESP_LOGW(TAG, "TV output %s: starting the splitter again", dimmable() ? "on the Tx core (dimmable)" : "back to pass-through");
        hl_hdmi_restart();
    } else s_dirty = true;
}

/* mode, on, pct: -1 leaves a setting */
static void set(int mode, int on, int pct)
{
    const bool was = dimmable();
    if (mode >= 0) s_mode = mode != 0;
    if (on >= 0) s_want = on != 0;
    if (pct >= 0) s_pct = (uint8_t)(pct < 1 ? 1 : pct > 100 ? 100 : pct);
    save();
    changed(was);
}

/* ---- hooks ---- */
static void init(bool on)
{
    s_on = on;
    nvs_handle_t h; uint8_t v;
    if (nvs_open("hdmilight", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "tvdim_mode", &v) == ESP_OK) s_mode = v != 0;
        if (nvs_get_u8(h, "tvdim_on", &v) == ESP_OK) s_want = v != 0;
        if (nvs_get_u8(h, "tvdim_pct", &v) == ESP_OK && v >= 1 && v <= 100) s_pct = v;
        nvs_close(h);
    }
    if (on) ESP_LOGI(TAG, "%s, %s, %u %%", s_mode ? "dimmable mode" : "pass-through mode", s_want ? "dimmed" : "full", s_pct);
}

static void enable(bool on)
{
    const bool was = dimmable();
    s_on = on;
    changed(was);
}

static void splitter_setup(gsv_system *s)
{
    s_sys = s; s_state = -2;
    if (!s_mode) return;
    s->passthrough_txa = 0; s->passthrough_txb = 1; s->scaler_txb = 0;
    gsv_k1_tx_gain_x1000[0] = gain();
}

static void splitter_tick(gsv_system *s)
{
    static int64_t next;
    if (!s->passthrough_txb) return;                 /* the TV is not on the core */
    const uint16_t g = gain();
    if (g != gsv_k1_tx_gain_x1000[0]) { gsv_k1_tx_gain_x1000[0] = g; s_dirty = true; }
    const int64_t now = esp_timer_get_time();
    if (!s_dirty && now < next) return;
    next = now + REFRESH_US; s_dirty = false;
    if (s->rx0.rx->locked != 1 || s->txa.status->plug != 5) { s_state = -2; return; }
    const int r = gsv_tx_csc_gain_refresh(&s->txa);
    if (r != s_state) ESP_LOGI(TAG, "TV picture: %s", r == 1 ? "dimmed" : r == 0 ? "as it is" : "cannot be dimmed (4:2:0 or DVI)");
    s_state = (int8_t)r;
}

static cJSON *settings_json(void)
{
    static const char *states[] = { "no picture", "cannot be dimmed", "as it is", "dimmed" };
    cJSON *t = cJSON_CreateObject();
    cJSON_AddBoolToObject(t, "dimmable", s_mode);           /* the stored choice */
    cJSON_AddBoolToObject(t, "running", running());
    cJSON_AddBoolToObject(t, "on", s_want);
    cJSON_AddNumberToObject(t, "pct", s_pct);
    cJSON_AddStringToObject(t, "state", running() ? states[s_state + 2] : "pass-through");
    return t;
}

static void board_json(cJSON *board) { cJSON_AddItemToObject(board, "tvdim", settings_json()); }

/* the light level other usermods step: 100 while not dimmed; -1 in pass-through mode, where nothing can dim */
static int level_get(void) { return !s_mode ? -1 : s_want ? s_pct : 100; }
static void level_set(int pct) { set(-1, 1, pct); }

static esp_err_t h_tvdim(httpd_req_t *req)
{
    char q[64], v[8]; int mode = -1, on = -1, pct = -1;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "mode", v, sizeof v) == ESP_OK) mode = atoi(v);
        if (httpd_query_key_value(q, "on", v, sizeof v) == ESP_OK) on = atoi(v);
        if (httpd_query_key_value(q, "pct", v, sizeof v) == ESP_OK) pct = atoi(v);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!s_on) { httpd_resp_set_status(req, "409 Conflict"); return httpd_resp_sendstr(req, "{\"error\":\"the TV dimming usermod is off on this board\"}"); }
    if (req->method == HTTP_POST && (mode >= 0 || on >= 0 || pct >= 0)) set(mode, on, pct);
    cJSON *t = settings_json();
    char *s = cJSON_PrintUnformatted(t);
    cJSON_Delete(t);
    if (!s) return httpd_resp_send_500(req);
    esp_err_t r = httpd_resp_sendstr(req, s);
    free(s);
    return r;
}

static esp_err_t register_http(httpd_handle_t httpd)
{
    const httpd_uri_t get = { "/api/tvdim", HTTP_GET, h_tvdim, NULL }, post = { "/api/tvdim", HTTP_POST, h_tvdim, NULL };
    esp_err_t e = httpd_register_uri_handler(httpd, &get);
    return e == ESP_OK ? httpd_register_uri_handler(httpd, &post) : e;
}

extern const char tvdim_js[] asm("_binary_tvdim_js_start");

HL_USERMOD(tvdim) = {
    .name = "tvdim",
    .title = "TV dimming",
    .about = "Dims the TV's picture while the lights keep seeing it at full level. For 1080p sources only. Adds a TV "
             "picture setting to the TV section.",
    .init = init,
    .enable = enable,
    .register_http = register_http,
    .board_json = board_json,
    .splitter_setup = splitter_setup,
    .splitter_tick = splitter_tick,
    .level_title = "TV picture",
    .level_get = level_get,
    .level_set = level_set,
    .ui = tvdim_js,
};
