/* Usermods, the core's side: the table the linker built from every HL_USERMOD descriptor (usermod.h), whether each
 * is on for this board, and the hooks called from the places they are named after.
 *
 *   GET  /api/usermods                    [{"name","title","about","on","ui"}, ...], empty when none is in the firmware
 *   POST /api/usermods?name=<name>&on=0|1 switch one on or off; answers with the list
 *   GET  /api/usermods/ui?name=<name>     the usermod's script for the page */
#include "usermod.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "usermods";
#define MAX_MODS 16

static volatile bool s_on[MAX_MODS];                 /* indexed like the table */

static int index_of(const hl_usermod_t *m) { return (int)(m - &_hl_usermod_array_start); }

const hl_usermod_t *hl_usermod_find(const char *name)
{
    HL_USERMOD_FOREACH(m) if (!strcmp(m->name, name)) return m;
    return NULL;
}

bool hl_usermod_is_on(const hl_usermod_t *m) { return m && s_on[index_of(m)]; }

static void nvs_key(const hl_usermod_t *m, char key[16]) { snprintf(key, 16, "um_%s", m->name); }

static void set_on(const hl_usermod_t *m, bool on)
{
    s_on[index_of(m)] = on;
    char key[16]; nvs_key(m, key);
    nvs_handle_t h;
    if (nvs_open("hdmilight", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, key, on); nvs_commit(h); nvs_close(h); }
    ESP_LOGI(TAG, "%s switched %s", m->title, on ? "on" : "off");
    if (m->enable) m->enable(on);
}

void hl_usermods_init(void)
{
    if (&_hl_usermod_array_end - &_hl_usermod_array_start > MAX_MODS) { ESP_LOGE(TAG, "more than %d usermods: none started", MAX_MODS); abort(); }
    nvs_handle_t h; const bool have = nvs_open("hdmilight", NVS_READONLY, &h) == ESP_OK;
    HL_USERMOD_FOREACH(m) {
        uint8_t v = 0; char key[16]; nvs_key(m, key);
        if (have) nvs_get_u8(h, key, &v);
        s_on[index_of(m)] = v != 0;
        if (m->init) m->init(v != 0);
        ESP_LOGI(TAG, "%s: %s", m->title, v ? "on" : "off");
    }
    if (have) nvs_close(h);
}

void hl_usermods_board_json(cJSON *board)
{
    HL_USERMOD_FOREACH(m) if (m->board_json && s_on[index_of(m)]) m->board_json(board);
}

void hl_usermods_splitter_setup(gsv_system *s)
{
    HL_USERMOD_FOREACH(m) if (m->splitter_setup && s_on[index_of(m)]) m->splitter_setup(s);
}

void hl_usermods_splitter_tick(gsv_system *s)
{
    HL_USERMOD_FOREACH(m) if (m->splitter_tick && s_on[index_of(m)]) m->splitter_tick(s);
}

void hl_usermods_cec_frame(const uint8_t *data, int len)
{
    HL_USERMOD_FOREACH(m) if (m->cec_frame && s_on[index_of(m)]) m->cec_frame(data, len);
}

/* ---- HTTP ---- */
static esp_err_t send_json(httpd_req_t *req, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!s) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_sendstr(req, s);
    free(s);
    return r;
}

static const hl_usermod_t *from_query(httpd_req_t *req, char *on, size_t on_len)
{
    char q[64], name[16];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || httpd_query_key_value(q, "name", name, sizeof name) != ESP_OK) return NULL;
    if (on && httpd_query_key_value(q, "on", on, on_len) != ESP_OK) on[0] = 0;
    return hl_usermod_find(name);
}

static esp_err_t not_found(httpd_req_t *req)
{
    httpd_resp_set_status(req, "404 Not Found"); httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"error\":\"no such usermod in this firmware\"}");
}

static esp_err_t h_list(httpd_req_t *req)
{
    if (req->method == HTTP_POST) {
        char on[4];
        const hl_usermod_t *m = from_query(req, on, sizeof on);
        if (!m || !on[0]) return not_found(req);
        if ((atoi(on) != 0) != s_on[index_of(m)]) set_on(m, atoi(on) != 0);
    }
    cJSON *a = cJSON_CreateArray();
    HL_USERMOD_FOREACH(m) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", m->name);
        cJSON_AddStringToObject(o, "title", m->title);
        cJSON_AddStringToObject(o, "about", m->about);
        cJSON_AddBoolToObject(o, "on", s_on[index_of(m)]);
        cJSON_AddBoolToObject(o, "ui", m->ui != NULL);
        cJSON_AddItemToArray(a, o);
    }
    return send_json(req, a);
}

static esp_err_t h_ui(httpd_req_t *req)
{
    const hl_usermod_t *m = from_query(req, NULL, 0);
    if (!m || !m->ui) return not_found(req);
    httpd_resp_set_type(req, "text/javascript");
    return httpd_resp_sendstr(req, m->ui);
}

esp_err_t hl_usermods_register_http(httpd_handle_t httpd)
{
    const httpd_uri_t uris[] = {
        { "/api/usermods",    HTTP_GET,  h_list, NULL },
        { "/api/usermods",    HTTP_POST, h_list, NULL },
        { "/api/usermods/ui", HTTP_GET,  h_ui,   NULL },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        esp_err_t e = httpd_register_uri_handler(httpd, &uris[i]);
        if (e != ESP_OK) return e;
    }
    HL_USERMOD_FOREACH(m) {
        if (!m->register_http) continue;
        esp_err_t e = m->register_http(httpd);
        if (e != ESP_OK) { ESP_LOGE(TAG, "%s: routes not registered: %s", m->title, esp_err_to_name(e)); return e; }
    }
    return ESP_OK;
}
