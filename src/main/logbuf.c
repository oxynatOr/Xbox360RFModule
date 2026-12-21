#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#include "logbuf.h"

#define LOG_LINES 100
#define LOG_LINE_LEN 120

typedef struct {
  uint32_t seq;
  char text[LOG_LINE_LEN];
} line_t;

static line_t s_lines[LOG_LINES];
static uint32_t s_seq;            /* sequence number of the newest line */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;

/* Removes ANSI colour codes and the trailing newline, in place */
static void clean(char *s)
{
  char *w = s;
  for (char *r = s; *r; r++) {
    if (*r == '\x1b') {
      while (*r && *r != 'm') r++;
      if (!*r) break;
      continue;
    }
    if (*r == '\r' || *r == '\n') continue;
    *w++ = *r;
  }
  *w = 0;
}

static int log_vprintf(const char *fmt, va_list args)
{
  va_list copy;
  va_copy(copy, args);
  char buf[LOG_LINE_LEN];
  vsnprintf(buf, sizeof(buf), fmt, copy);
  va_end(copy);
  clean(buf);

  if (buf[0]) {
    portENTER_CRITICAL(&s_lock);
    s_seq++;
    line_t *l = &s_lines[s_seq % LOG_LINES];
    l->seq = s_seq;
    memcpy(l->text, buf, sizeof(buf));
    portEXIT_CRITICAL(&s_lock);
  }
  return s_orig ? s_orig(fmt, args) : vprintf(fmt, args);
}

void logbuf_init(void)
{
  if (!s_orig) s_orig = esp_log_set_vprintf(log_vprintf);
}

uint32_t logbuf_read(uint32_t since, logbuf_line_fn fn, void *ctx)
{
  line_t *copy = malloc(sizeof(s_lines));
  if (!copy) return since;
  portENTER_CRITICAL(&s_lock);
  memcpy(copy, s_lines, sizeof(s_lines));
  uint32_t newest = s_seq;
  portEXIT_CRITICAL(&s_lock);

  uint32_t first = newest >= LOG_LINES ? newest - LOG_LINES + 1 : 1;
  if (since + 1 > first) first = since + 1;
  for (uint32_t seq = first; seq <= newest; seq++) {
    line_t *l = &copy[seq % LOG_LINES];
    if (l->seq == seq) fn(seq, l->text, ctx);
  }
  free(copy);
  return newest;
}

void logbuf_clear(void)
{
  portENTER_CRITICAL(&s_lock);
  for (int i = 0; i < LOG_LINES; i++) s_lines[i].seq = 0;
  portEXIT_CRITICAL(&s_lock);
}
