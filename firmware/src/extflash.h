/* External storage: SD NAND (HHW4GS60I-B1, SD 2.0 SPI mode) on the new PCB.
 * Separate SPI3 bus. The card does ECC / wear levelling / bad blocks itself,
 * so this is a 512-byte block device behind the old byte-addressed NOR API.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool ext_flash_selftest(void);       /* init + CID + capacity */
bool ext_flash_probe(uint8_t id[3]); /* non-destructive init + CID probe */
bool ext_flash_read_jedec(uint8_t id[3]);

/* data access (byte addressed, split into 512-byte blocks) */
bool ext_flash_init(void);
bool ext_flash_erase_sector(uint32_t addr);   /* invalidates the sector header */
bool ext_flash_read(uint32_t addr, void *buf, int n);
bool ext_flash_write(uint32_t addr, const void *buf, int n);
bool ext_flash_flush(void);                  /* commit the write-back block */
void ext_flash_retry(void);                  /* bench: allow another init attempt */
void ext_flash_dbg_bench(void);             /* bench: block read/write speed */
void ext_flash_dbg_info(void);              /* bench: raw CSD/CID/OCR + boundary */
void ext_flash_dbg_probe(void);              /* bench: raw CMD0 + line levels */
void ext_flash_dbg_nand(void);               /* bench: raw SPI-NAND ID probe */
void ext_flash_dbg_variants(void);           /* bench: CMD framing variants */
void ext_flash_dbg_swap(void);               /* bench: try MOSI/MISO swapped */
void ext_flash_dbg_hold(void);               /* bench: keep CS low throughout */
void ext_flash_dbg_acmd41(void);             /* bench: ACMD41 argument variants */
void ext_flash_dbg_paths(void);              /* bench: CMD1 / ACMD41 init paths */
void ext_flash_dbg_echo(void);               /* bench: is DAT0 echoing MOSI? */
void ext_flash_dbg_long(void);               /* bench: 32-byte response window */
void ext_flash_dbg_spimode(int mode);        /* bench: try SPI modes 0..3 */
void ext_flash_dbg_pins(void);               /* bench: GPIO drive/read-back */
void ext_flash_dbg_wait(int seconds);        /* bench: retry bring-up over time */
uint32_t ext_flash_size(void);
