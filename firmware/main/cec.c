/* The TV's power state, and switching the TV on and off (oneboard design).
 *
 * Whether the TV is on comes from its hot-plug line: the test TV drops hot-plug about 0.4 s after going to
 * standby and raises it again when it wakes, and hdmi.c tracks it for the TV output (tv_hotplug_track). CEC adds
 * what the TV says on the bus, as far as it can be heard.
 *
 * Hearing CEC, one of two receivers (hl_cec_set_rx, stored):
 *  - the ESP32's receive pin (IO22, through R20, 1M), the default: every edge of the bus, decoded here by
 *    cec_core. It hears every frame, directed ones between other devices included, and keeps hearing while the
 *    board idles. 'cectest' on the console tells whether the pin reaches the bus (module pad 17); a board where
 *    it does not is switched to the splitter's receiver.
 *  - the splitter's own CEC engine, the fallback, which hdmi.c drains every tick and hands to hl_cec_frame_in. It
 *    is not given an address, so it keeps broadcasts only (what a TV sends when it wakes), and it is deaf while
 *    the board idles.
 *  This board takes no address, so it never acknowledges a frame.
 *
 * Sending CEC: through Q1 (IO21 high = bus low), timed by a hardware timer, from logical address 4 (playback
 * device 1), which is what was tested on the board's TV. With the splitter's receiver nothing can be read back: a
 * frame goes out without waiting for a quiet bus and nothing tells whether it was acknowledged. With the ESP32's
 * receiver the board waits for the bus to be free first and reads its own frame back, so it knows whether the TV
 * acknowledged it. Arbitration against another initiator starting in the same instant is not checked in either
 * case; the TV's hot-plug still shows whether a Standby or Image View On worked. */
#include "oneboard.h"
#include "cec_core.h"
#include <string.h>
#include <stdio.h>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

static const char *TAG = "cec";
#define TV_OFF_AFTER_MS  500       /* hot-plug low for this long = the TV is off (the TV drops it about 0.4 s after standby) */
#define MY_ADDR          4         /* playback device 1: the initiator of the frames this board sends */

static QueueHandle_t     s_frames;
static gptimer_handle_t  s_timer;
static SemaphoreHandle_t s_tx_done, s_txm, s_lock;

/* transmit state, owned by the timer interrupt while a frame is going out */
typedef enum { PH_IDLE, PH_LOW, PH_HIGH } phase_t;
static cec_seg           s_segs[CEC_MAX_SEGS];
static volatile int      s_nseg, s_seg;
static volatile phase_t  s_phase;

static struct {
    cec_tv_state cec_tv;           /* what CEC traffic says */
    bool     follow;
    uint32_t frames, sent;
    char     last[3 * CEC_MAX_BLOCKS + 8];
    cec_tx_result last_tx;         /* what was read back of the last frame sent (ESP32 receiver only) */
} s_pub;

/* ---- the ESP32's own receiver: bus edges on IO22 ----------------------------------------------------- */
typedef enum { RX_SPLITTER = 0, RX_ESP32 = 1 } rx_src_t;
#define STORM_EDGES 3000            /* edges in one second: a busy bus makes about 830. More = the pin is floating */
static volatile rx_src_t s_rx_src;
static cec_rx            s_rx;      /* the interrupt's alone while it is enabled */
static volatile int64_t  s_last_edge_us;
static volatile uint32_t s_edges;
static volatile bool     s_storm, s_txing, s_echo_ok;
static cec_frame         s_echo;    /* this board's own frame as the bus carried it */
static bool              s_isr_added;

static void rx_isr(void *arg)
{
    (void)arg;
    const int64_t t = esp_timer_get_time();
    const int level = gpio_get_level(ONEBOARD_PIN_CEC_RX);
    s_last_edge_us = t;
    if (++s_edges > STORM_EDGES) { gpio_intr_disable(ONEBOARD_PIN_CEC_RX); s_storm = true; return; }
    cec_frame f;
    if (!cec_rx_edge(&s_rx, level, t, &f)) return;
    if (s_txing) { s_echo = f; s_echo_ok = true; return; }
    BaseType_t hp = pdFALSE;
    xQueueSendFromISR(s_frames, &f, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

static void rx_apply(rx_src_t src)
{
    gpio_intr_disable(ONEBOARD_PIN_CEC_RX);
    s_rx_src = src;
    if (src != RX_ESP32) return;
    cec_rx_init(&s_rx); s_edges = 0; s_storm = false; s_last_edge_us = esp_timer_get_time();
    if (!s_isr_added) {
        esp_err_t e = gpio_install_isr_service(0);
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { ESP_LOGE(TAG, "no GPIO interrupt service: the ESP32 cannot listen to CEC"); return; }
        gpio_set_intr_type(ONEBOARD_PIN_CEC_RX, GPIO_INTR_ANYEDGE);
        if (gpio_isr_handler_add(ONEBOARD_PIN_CEC_RX, rx_isr, NULL) != ESP_OK) { ESP_LOGE(TAG, "CEC receive interrupt not added"); return; }
        s_isr_added = true;
    }
    gpio_intr_enable(ONEBOARD_PIN_CEC_RX);
}

/* Before a new initiator may start, the bus has to have been high for seven bit times. Give up after 0.4 s: with
 * nothing pulling the bus up (no TV and no source that does) it never looks free, and the frame goes out anyway. */
static void wait_bus_free(void)
{
    const int64_t give_up = esp_timer_get_time() + 400000;
    while (esp_timer_get_time() < give_up) {
        if (gpio_get_level(ONEBOARD_PIN_CEC_RX) && esp_timer_get_time() - s_last_edge_us >= CEC_FREE_NEW_US) return;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

static void bus_low(bool low) { gpio_set_level(ONEBOARD_PIN_CEC_TX, low ? 1 : 0); }

static void alarm_at(uint64_t count)
{
    const gptimer_alarm_config_t a = { .alarm_count = count, .flags = { .auto_reload_on_alarm = false } };
    gptimer_set_alarm_action(s_timer, &a);
}

/* timer interrupt: the next step of the frame being sent */
static bool on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *ev, void *ctx)
{
    (void)timer; (void)ctx;
    BaseType_t hp = pdFALSE;
    const uint64_t t = ev->alarm_value;
    switch (s_phase) {
    case PH_LOW:                                   /* the low time of this bit is over: release the bus */
        bus_low(false); s_phase = PH_HIGH; alarm_at(t + s_segs[s_seg].high_us);
        break;
    case PH_HIGH:
        if (++s_seg < s_nseg) { bus_low(true); s_phase = PH_LOW; alarm_at(t + s_segs[s_seg].low_us); break; }
        s_phase = PH_IDLE; gptimer_set_alarm_action(s_timer, NULL);
        xSemaphoreGiveFromISR(s_tx_done, &hp);
        break;
    default:
        gptimer_set_alarm_action(s_timer, NULL);
        break;
    }
    return hp == pdTRUE;
}

/* put one frame on the wire; false if the timer did not finish */
static bool play(const uint8_t *d, int len)
{
    xSemaphoreTake(s_txm, portMAX_DELAY);
    const bool listen = s_rx_src == RX_ESP32 && !s_storm;
    if (listen) wait_bus_free();
    s_echo_ok = false; s_txing = listen;
    s_nseg = cec_tx_build(d, len, s_segs); s_seg = 0;
    xSemaphoreTake(s_tx_done, 0);
    uint64_t now;
    s_phase = PH_LOW;
    bus_low(true);
    gptimer_get_raw_count(s_timer, &now);
    alarm_at(now + s_segs[0].low_us);
    bool ok = xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(600)) == pdTRUE;          /* 16 blocks take under 400 ms */
    if (!ok) { gptimer_set_alarm_action(s_timer, NULL); bus_low(false); s_phase = PH_IDLE; ESP_LOGE(TAG, "transmit timer did not finish"); }
    /* the decoder finished the frame at the last rising edge, which is before the timer's last step */
    cec_tx_result res = CEC_TX_UNHEARD;
    if (listen && ok) res = cec_tx_judge(s_echo_ok ? &s_echo : NULL, d, len);
    s_txing = false;
    xSemaphoreTake(s_lock, portMAX_DELAY); s_pub.last_tx = res; xSemaphoreGive(s_lock);
    xSemaphoreGive(s_txm);
    return ok;
}

static void note_frame(const cec_frame *f)
{
    char hex[sizeof s_pub.last]; int n = 0;
    for (int i = 0; i < f->len; i++) n += snprintf(hex + n, sizeof hex - n, "%s%02x", i ? ":" : "", f->data[i]);
    ESP_LOGI(TAG, "heard %s%s", hex, s_rx_src == RX_ESP32 ? " (ESP32 pin)" : "");
    xSemaphoreTake(s_lock, portMAX_DELAY); strlcpy(s_pub.last, hex, sizeof s_pub.last); s_pub.frames++; xSemaphoreGive(s_lock);
}

static void cec_task(void *arg)
{
    (void)arg;
    cec_policy pol; cec_policy_init(&pol);              /* my_addr stays CEC_ADDR_NONE: it never asks to reply */
    while (1) {
        cec_frame f, reply; bool changed = false;
        static TickType_t tidy;
        const bool got = xQueueReceive(s_frames, &f, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (xTaskGetTickCount() - tidy >= pdMS_TO_TICKS(1000)) {          /* once a second: the edge budget, and a storm's end */
            tidy = xTaskGetTickCount();
            s_edges = 0;
            if (s_storm && s_rx_src == RX_ESP32) {
                static bool said;
                if (!said) { said = true; ESP_LOGW(TAG, "the CEC pin is chattering (bus not pulled up?): listening paused, retrying every second"); }
                cec_rx_init(&s_rx); s_storm = false; gpio_intr_enable(ONEBOARD_PIN_CEC_RX);
            }
        }
        if (!got) continue;
        note_frame(&f);
        cec_policy_frame(&pol, &f, &reply, &changed);
        if (changed) {
            ESP_LOGI(TAG, "CEC says the TV is %s", cec_tv_state_name(pol.tv));
            xSemaphoreTake(s_lock, portMAX_DELAY); s_pub.cec_tv = pol.tv; xSemaphoreGive(s_lock);
        }
    }
}

/* ---- public ------------------------------------------------------------------------------------------- */
void hl_cec_frame_in(const uint8_t *d, int len)
{
    if (!s_frames || len < 1 || s_rx_src != RX_SPLITTER) return;     /* the ESP32's own receiver is in charge */
    cec_frame f = { 0 };
    f.len = (uint8_t)(len > CEC_MAX_BLOCKS ? CEC_MAX_BLOCKS : len);
    memcpy(f.data, d, f.len);
    xQueueSend(s_frames, &f, 0);
}

bool hl_cec_send(const uint8_t *d, int len)
{
    if (!s_txm || len < 1 || len > CEC_MAX_BLOCKS) return false;
    bool ok = play(d, len);
    if (ok) { xSemaphoreTake(s_lock, portMAX_DELAY); s_pub.sent++; xSemaphoreGive(s_lock); }
    return ok;
}

bool hl_cec_tv_power(bool on)
{
    if (!s_txm) return false;
    const uint8_t d[2] = { (uint8_t)((MY_ADDR << 4) | CEC_ADDR_TV), on ? 0x04 : 0x36 };     /* Image View On / Standby */
    bool ok = play(d, 2);
    cec_tx_result res = s_pub.last_tx;
    if (res != CEC_TX_ACKED) {                     /* once more unless the TV was seen to take it: both are harmless repeated */
        vTaskDelay(pdMS_TO_TICKS(60));
        ok = play(d, 2) && ok;
        res = s_pub.last_tx;
    }
    if (s_rx_src == RX_ESP32) ESP_LOGI(TAG, "sent %s to the TV: %s%s", on ? "Image View On" : "Standby", cec_tx_result_name(res), ok ? "" : " (transmit timer failed)");
    else ESP_LOGI(TAG, "sent %s to the TV%s", on ? "Image View On" : "Standby", ok ? "" : " (transmit timer failed)");
    if (ok) { xSemaphoreTake(s_lock, portMAX_DELAY); s_pub.sent++; xSemaphoreGive(s_lock); }
    return ok;
}

static void load_settings(void)
{
    nvs_handle_t h; uint8_t v;
    if (nvs_open("hdmilight", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "cec_follow", &v) == ESP_OK) s_pub.follow = v;
    if (nvs_get_u8(h, "cec_rx", &v) == ESP_OK) s_rx_src = v == RX_ESP32 ? RX_ESP32 : RX_SPLITTER;
    nvs_close(h);
}

bool hl_cec_set_rx(const char *which)
{
    rx_src_t src;
    if (!strcmp(which, "splitter")) src = RX_SPLITTER; else if (!strcmp(which, "esp32")) src = RX_ESP32; else return false;
    if (s_txm) xSemaphoreTake(s_txm, portMAX_DELAY);          /* not in the middle of a frame going out */
    rx_apply(src);
    if (s_txm) xSemaphoreGive(s_txm);
    nvs_handle_t h;
    if (nvs_open("hdmilight", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "cec_rx", (uint8_t)src); nvs_commit(h); nvs_close(h); }
    ESP_LOGI(TAG, "CEC heard through %s", src == RX_ESP32 ? "the ESP32's own pin" : "the splitter");
    return true;
}

void hl_cec_set_follow(bool follow)
{
    xSemaphoreTake(s_lock, portMAX_DELAY); s_pub.follow = follow; xSemaphoreGive(s_lock);
    nvs_handle_t h;
    if (nvs_open("hdmilight", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "cec_follow", follow); nvs_commit(h); nvs_close(h); }
    ESP_LOGI(TAG, "LEDs %s the TV", follow ? "follow" : "ignore");
}

/* bench: does the ESP32's receiver work on this board, pin interrupt to decoded frame, with nothing on the bus?
 * R20 (1M) isolates the pin from the bus, so the pin's own pulls can play a frame into it: pull-down = bus low,
 * pull-up = bus high. Returns how many of `rounds` test frames were heard back intact; -1 if the splitter's
 * receiver is selected. Says nothing about R20 or the bus itself: 'cectest' checks those. */
int hl_cec_selftest(int rounds)
{
    static const uint8_t d[4] = { 0x4f, 0xa0, 0x12, 0x34 };       /* from 4 to everyone, a vendor opcode: means nothing to anyone */
    static cec_seg segs[CEC_MAX_SEGS];
    if (s_rx_src != RX_ESP32 || !s_txm) return -1;
    int good = 0;
    xSemaphoreTake(s_txm, portMAX_DELAY);
    const int n = cec_tx_build(d, sizeof d, segs);
    for (int r = 0; r < rounds; r++) {
        xSemaphoreTake(s_lock, portMAX_DELAY); const uint32_t before = s_pub.frames; xSemaphoreGive(s_lock);
        gpio_set_pull_mode(ONEBOARD_PIN_CEC_RX, GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(30));
        /* The bits are timed by busy-waiting against the clock, at the highest task priority so that only interrupts
         * can stretch one: a pre-empted bit would fail the test for a reason that has nothing to do with the receiver. */
        const UBaseType_t prio = uxTaskPriorityGet(NULL);
        vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);
        int64_t at = esp_timer_get_time();
        for (int i = 0; i < n; i++) {
            gpio_set_pull_mode(ONEBOARD_PIN_CEC_RX, GPIO_PULLDOWN_ONLY); at += segs[i].low_us;
            while (esp_timer_get_time() < at) { }
            gpio_set_pull_mode(ONEBOARD_PIN_CEC_RX, GPIO_PULLUP_ONLY);   at += segs[i].high_us;
            while (esp_timer_get_time() < at) { }
        }
        vTaskPrioritySet(NULL, prio);
        vTaskDelay(pdMS_TO_TICKS(60));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_pub.frames == before + 1 && !strcmp(s_pub.last, "4f:a0:12:34")) good++;
        xSemaphoreGive(s_lock);
    }
    gpio_set_pull_mode(ONEBOARD_PIN_CEC_RX, GPIO_FLOATING);
    xSemaphoreGive(s_txm);
    return good;
}

void hl_cec_get(hl_cec_status_t *st)
{
    const int off_ms = hl_hdmi_tv_off_ms();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    st->tv = off_ms < 0 ? "unknown" : off_ms >= TV_OFF_AFTER_MS ? "off" : off_ms > 0 ? "going off" : "on";
    st->tv_cec = cec_tv_state_name(s_pub.cec_tv);
    st->follow = s_pub.follow; st->frames = s_pub.frames; st->sent = s_pub.sent;
    st->rx = s_rx_src == RX_ESP32 ? "esp32" : "splitter";
    st->rx_errors = s_rx_src == RX_ESP32 ? s_rx.errors : 0;
    st->rx_paused = s_rx_src == RX_ESP32 && s_storm;
    st->last_tx = s_rx_src == RX_ESP32 && s_pub.sent ? cec_tx_result_name(s_pub.last_tx) : "";
    strlcpy(st->last, s_pub.last, sizeof st->last);
    xSemaphoreGive(s_lock);
}

bool hl_cec_leds_blank(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY); bool follow = s_pub.follow; xSemaphoreGive(s_lock);
    return follow && hl_hdmi_tv_off_ms() >= TV_OFF_AFTER_MS;
}

void hl_cec_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_txm = xSemaphoreCreateMutex();
    s_tx_done = xSemaphoreCreateBinary();
    s_frames = xQueueCreate(8, sizeof(cec_frame));
    s_pub.follow = true;
    s_rx_src = RX_ESP32;                           /* unless the splitter's receiver was chosen and stored */
    load_settings();
    bus_low(false);
    const gptimer_config_t tc = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000 };
    const gptimer_event_callbacks_t cbs = { .on_alarm = on_alarm };
    if (gptimer_new_timer(&tc, &s_timer) != ESP_OK || gptimer_register_event_callbacks(s_timer, &cbs, NULL) != ESP_OK ||
        gptimer_enable(s_timer) != ESP_OK || gptimer_start(s_timer) != ESP_OK) {
        ESP_LOGE(TAG, "timer setup failed: cannot switch the TV");
        vSemaphoreDelete(s_txm); s_txm = NULL;
    }
    xTaskCreatePinnedToCore(cec_task, "cec", 4096, NULL, 5, NULL, 1);
    rx_apply(s_rx_src);
    ESP_LOGI(TAG, "TV state from its hot-plug%s; CEC heard through %s", s_pub.follow ? ", LEDs follow it" : "",
             s_rx_src == RX_ESP32 ? "the ESP32's own pin" : "the splitter");
}
