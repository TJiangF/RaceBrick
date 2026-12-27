/* storage_layout.h — 6.0 存储布局（内部 16MB + 外置 240/256MB SD NAND）
 *
 * 内部 Flash（partitions.csv）：
 *   nvs      64KB
 *   phy_init  4KB
 *   factory   4MB   (单 app，无 OTA)
 *   storage   4MB   (回退/临时存储，tstore 内部兜底)
 *   staging  ~7.9MB (实时录制暂存，结束后/分块搬到外置池)
 *
 * 外置 SD NAND（新布局；旧 16MB 布局不兼容，首次启动自动初始化）：
 *   0x00000000..0x07FFFFFF  赛车区 128MiB
 *     0x00000000 赛道库 4MiB
 *       0x00000000 4KiB 超级块
 *       0x00001000 32KiB 目录（1024 x 32B）
 *       0x00010000 数据槽（1008 x 4KiB）
 *     0x00400000 赛道卫星图 8MiB（4KiB SB + 63 x 128KiB 槽）
 *     0x00C00000 摘要/索引/性能记录 2MiB
 *       0x00C00000 4KiB SB
 *       0x00C01000 512KiB raw session 目录（32768 x 16B）
 *       0x00C81000 16KiB 性能记录目录
 *       0x00C85000 性能记录数据（1452 x 1024B）
 *     0x00E00000 raw racing logs 114MiB
 *       0x00E00000 4KiB SB + 4KiB 对齐记录区
 *   0x08000000..0x0BFFFFFF  赛艇区 64MiB（4KiB SB + 256KiB 目录 + 记录区）
 *   0x0C000000..0x0FFFFFFF  摩托车区 64MiB 预留（只写区域 magic；实际卡容量
 *                           为 240MiB 时尾部按运行时容量截断）
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define STORAGE_LAYOUT_VER 2u

/* ---------------- internal partitions ---------------- */
#define PART_STORAGE_NAME "storage"
#define PART_STAGING_NAME "staging"
#define STORAGE_PART_SIZE  0x00400000u  /* 4 MiB */
#define STAGING_PART_SIZE  0x007E0000u  /* ~7.9 MiB */

/* ---------------- external nominal layout ---------------- */
#define EXT_NOMINAL_TOTAL   0x10000000u /* 256 MiB */
#define EXT_MIN_TOTAL       (128u * 1024u * 1024u + 64u * 1024u * 1024u)

#define EXT_RACING_BASE     0x00000000u
#define EXT_RACING_SIZE     0x08000000u /* 128 MiB */

/* tracks 4 MiB */
#define EXT_TRACK_BASE      0x00000000u
#define EXT_TRACK_SIZE      0x00400000u
#define EXT_TRACK_SB_SIZE   0x00001000u
#define EXT_TRACK_DIR_OFF   (EXT_TRACK_BASE + 0x00001000u)
#define EXT_TRACK_DIR_SIZE  0x00008000u
#define EXT_TRACK_ENTRIES   1024u
#define EXT_TRACK_DATA_OFF  (EXT_TRACK_BASE + 0x00010000u)
#define EXT_TRACK_SLOT_SIZE 0x00001000u
#define EXT_TRACK_MAX_SLOTS 1008u

/* satellite images 8 MiB */
#define EXT_IMG_BASE        (EXT_TRACK_BASE + EXT_TRACK_SIZE) /* 0x00400000 */
#define EXT_IMG_SIZE        0x00800000u
#define EXT_IMG_SB_SIZE     0x00001000u
#define EXT_IMG_SLOT_SIZE   0x00020000u /* 128 KiB */
#define EXT_IMG_SLOTS       63

/* summary / raw index / perf 2 MiB */
#define EXT_SUMMARY_BASE    (EXT_IMG_BASE + EXT_IMG_SIZE)     /* 0x00C00000 */
#define EXT_SUMMARY_SIZE    0x00200000u
#define EXT_SUMMARY_SB_SIZE 0x00001000u
#define EXT_RAW_INDEX_OFF   (EXT_SUMMARY_BASE + 0x00001000u)
#define EXT_RAW_INDEX_SIZE  0x00080000u
#define EXT_RAW_INDEX_ENTRIES 32768u
#define EXT_PERF_DIR_OFF    (EXT_SUMMARY_BASE + 0x00081000u)
#define EXT_PERF_DIR_SIZE   0x00004000u
#define EXT_PERF_SLOTS      1452u
#define EXT_PERF_SLOT_SIZE  1024u
#define EXT_PERF_DATA_OFF   (EXT_SUMMARY_BASE + 0x00085000u)

/* legacy summary-only race logs (from device migration): 64 KiB tail of the
 * 2 MiB summary region, 4 KiB superblock + 30 x 2 KiB records */
#define EXT_LEGACY_LOG_BASE (EXT_PERF_DATA_OFF + EXT_PERF_SLOTS * EXT_PERF_SLOT_SIZE)
#define EXT_LEGACY_LOG_SIZE 0x00010000u
#define EXT_LEGACY_LOG_SB_SIZE 0x00001000u
#define EXT_LEGACY_LOG_SLOT_SIZE 2048u
#define EXT_LEGACY_LOG_SLOTS 30u

/* raw racing sessions 114 MiB */
#define EXT_RAW_BASE        (EXT_SUMMARY_BASE + EXT_SUMMARY_SIZE) /* 0x00E00000 */
#define EXT_RAW_SIZE        0x07200000u /* 114 MiB */
#define EXT_RAW_SB_SIZE     0x00001000u
#define EXT_RAW_DATA_OFF    (EXT_RAW_BASE + EXT_RAW_SB_SIZE)
#define EXT_RAW_END         (EXT_RAW_BASE + EXT_RAW_SIZE)  /* 0x08000000 */

/* rowing 64 MiB */
#define EXT_ROW_BASE        0x08000000u
#define EXT_ROW_SIZE        0x04000000u
#define EXT_ROW_SB_SIZE     0x00001000u
#define EXT_ROW_DIR_OFF     (EXT_ROW_BASE + 0x00001000u)
#define EXT_ROW_DIR_SIZE    0x00040000u
#define EXT_ROW_ENTRIES     16384u
#define EXT_ROW_DATA_OFF    (EXT_ROW_BASE + 0x00041000u)
#define EXT_ROW_END         (EXT_ROW_BASE + EXT_ROW_SIZE)  /* 0x0C000000 */

/* motorcycle reserved 64 MiB nominal */
#define EXT_MOTO_BASE       0x0C000000u
#define EXT_MOTO_SIZE       0x04000000u
#define EXT_MOTO_SB_SIZE    0x00001000u

/* Song/music blob inside the moto reserved area, after its 4 KiB marker.
 * 1 MiB offset keeps room for future moto metadata; 16 MiB cap is enough for
 * the 16 kHz mono IMA ADPCM song (~2.1 MB) or 16-bit PCM (~8.4 MB). */
#define EXT_MUSIC_OFFSET    0x00100000u
#define EXT_MUSIC_BASE      (EXT_MOTO_BASE + EXT_MUSIC_OFFSET)
#define EXT_MUSIC_MAX       0x01000000u

/* racing summary / raw-index / perf region superblock */
#define SUMMARY_SB_MAGIC 0x5242534Du /* 'RBSM' */

/* Called once early in boot. Probes the card and ensures the moto marker. */
bool storage_layout_init(void);
bool storage_layout_summary_init(void);
bool storage_layout_ready(void);
uint32_t storage_layout_ext_size(void);
uint32_t storage_layout_moto_bytes(void);
/* Wipe/format the new external metadata (used by first boot / debug command). */
bool storage_layout_format_all(void);
