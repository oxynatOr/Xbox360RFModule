#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Keeps the last log lines in RAM so the web page can show them.
 * Installs itself as the ESP_LOG output and still forwards everything to the UART. */
void logbuf_init(void);

/* Calls fn for every stored line with a sequence number greater than 'since', oldest first.
 * Returns the newest sequence number. Lines are copied first, fn runs without a lock. */
typedef void (*logbuf_line_fn)(uint32_t seq, const char *line, void *ctx);
uint32_t logbuf_read(uint32_t since, logbuf_line_fn fn, void *ctx);

void logbuf_clear(void);

#ifdef __cplusplus
}
#endif
