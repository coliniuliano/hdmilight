#include "logbuf.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "esp_log.h"
#include "crashlog.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static char              *s_buf;
static size_t             s_cap;
static uint64_t           s_pos;      /* absolute number of bytes ever written */
static SemaphoreHandle_t  s_mtx;
static vprintf_like_t     s_prev;

/* A chatty component (the GSV2001 SDK retraining its receiver, say) can push everything else out of the
 * ring in seconds. Identical messages in a row are counted instead of stored, and the count is written
 * out when something else happens or every REPEAT_EVERY_MS, so the log still shows it is going on. */
#define REPEAT_EVERY_MS 5000
static char      s_last[192];   /* the previous message, without its timestamp */
static size_t    s_last_len;
static uint32_t  s_reps, s_reps_ms;

/* The part of a log line that identifies the message: everything past the "I (12345)" stamp. */
static const char *message_of(const char *line, size_t len, size_t *out_len)
{
    const char *close = memchr(line, ')', len);
    if (close && (size_t)(close - line) < 16) { close++; *out_len = len - (size_t)(close - line); return close; }
    *out_len = len;
    return line;
}

static void store(const char *s, size_t len)        /* the mutex is held */
{
    for (size_t i = 0; i < len; i++) s_buf[(s_pos + i) % s_cap] = s[i];
    s_pos += len;
}

static void store_repeat_count(void)                /* the mutex is held */
{
    if (!s_reps) return;
    char note[96];
    int k = snprintf(note, sizeof note, "I (%lu) log: last message repeated %lu time%s\n",
                     (unsigned long)esp_log_timestamp(), (unsigned long)s_reps, s_reps == 1 ? "" : "s");
    if (k > 0) store(note, (size_t)k < sizeof note ? (size_t)k : sizeof note - 1);
    s_reps = 0;
}

static int log_vprintf(const char *fmt, va_list ap)
{
    char line[256];
    va_list ap2; va_copy(ap2, ap);
    int n = vsnprintf(line, sizeof line, fmt, ap2);
    va_end(ap2);
    if (n > 0) hl_crash_log_append(line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);   /* survives a crash */
    if (n > 0 && s_buf && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(5)) == pdTRUE) {
        const size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
        size_t mlen; const char *msg = message_of(line, len, &mlen);
        const uint32_t now = esp_log_timestamp();
        if (mlen && mlen == s_last_len && memcmp(msg, s_last, mlen) == 0) {
            s_reps++;
            if (now - s_reps_ms >= REPEAT_EVERY_MS) { store_repeat_count(); s_reps_ms = now; }
        } else {
            store_repeat_count();
            s_reps_ms = now;
            s_last_len = mlen < sizeof s_last ? mlen : sizeof s_last;
            memcpy(s_last, msg, s_last_len);
            store(line, len);
        }
        xSemaphoreGive(s_mtx);
    }
    return s_prev ? s_prev(fmt, ap) : vprintf(fmt, ap);
}

void hl_log_init(size_t capacity)
{
    s_buf = heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM);
    if (!s_buf) return;
    s_cap = capacity;
    s_mtx = xSemaphoreCreateMutex();
    s_prev = esp_log_set_vprintf(log_vprintf);
}

size_t hl_log_read(uint64_t since, char *out, size_t cap, uint64_t *next)
{
    if (!s_buf || cap == 0) { if (next) *next = s_pos; return 0; }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    uint64_t oldest = s_pos > s_cap ? s_pos - s_cap : 0;
    if (since < oldest) since = oldest;
    if (since > s_pos) since = s_pos;
    size_t n = (size_t)(s_pos - since);
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) out[i] = s_buf[(since + i) % s_cap];
    if (next) *next = since + n;
    xSemaphoreGive(s_mtx);
    return n;
}
