/* staging.h — internal staging partition for active recordings */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define STG_POOL_NONE  0
#define STG_POOL_RACE  1
#define STG_POOL_ROW   2

#define STG_STATE_EMPTY 0
#define STG_STATE_REC   1
#define STG_STATE_DONE  2

#define STG_HDR_MAX 1024

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t state;
    uint8_t  pool;
    uint8_t  flags;
    uint16_t reserved;
    uint32_t seq;
    uint32_t data_bytes;   /* committed logical bytes in staging data area */
    uint32_t data_pages;   /* committed 4K pages */
    uint32_t hdr_len;
    uint8_t  hdr[STG_HDR_MAX];
    uint32_t ext_off;      /* external in-progress record offset (0 = none) */
    uint32_t ext_bytes;    /* bytes already copied to external active record */
    uint32_t ext_blocks;   /* reserved 4K blocks for external active record */
    uint32_t aux[4];
    uint32_t capacity;     /* staging data capacity bytes */
    uint32_t hash;
} stg_meta_t;

bool staging_init(void);
bool staging_available(void);
uint32_t staging_capacity(void);
uint32_t staging_free_bytes(void);
bool staging_begin(uint8_t pool, const void *hdr, uint32_t hdr_len);
bool staging_append(const void *data, uint32_t len);
bool staging_flush(void);                 /* flush partial page + meta */
bool staging_finish(void);                /* flush + mark DONE */
bool staging_clear(void);
bool staging_get_meta(stg_meta_t *out);   /* copy */
bool staging_state(uint8_t *pool, uint16_t *state, uint32_t *bytes);
bool staging_set_ext(uint32_t ext_off, uint32_t ext_bytes, uint32_t ext_blocks);
bool staging_set_aux(const uint32_t aux[4]);
bool staging_update_hdr(const void *hdr, uint32_t hdr_len);
bool staging_reset_data(void);            /* keep state/hdr/ext, clear staged data */
bool staging_read(uint32_t off, void *buf, uint32_t len);
bool staging_read_meta_at(uint32_t off, void *buf, uint32_t len); /* raw committed */
