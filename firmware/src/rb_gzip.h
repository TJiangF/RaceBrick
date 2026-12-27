/* Small streaming gzip (RFC 1952) + fixed-Huffman DEFLATE (RFC 1951)
 * compressor for race CSV uploads. Pure C, no external dependencies; all
 * working buffers are allocated from PSRAM on ESP-IDF targets.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rb_gzip rb_gzip_t;

/* Output callback: return false on (e.g. OOM) failure. */
typedef bool (*rb_gzip_emit_fn)(void *ctx, const uint8_t *data, size_t len);

rb_gzip_t *rb_gzip_begin(rb_gzip_emit_fn emit, void *ctx);
bool rb_gzip_write(rb_gzip_t *gz, const uint8_t *data, size_t len);
bool rb_gzip_finish(rb_gzip_t *gz);
void rb_gzip_free(rb_gzip_t *gz);
