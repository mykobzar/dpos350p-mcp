/* Header of /BACKUP/CALnnn.BIN: 512 bytes, then the 84 KB of the flash from CAL_ADDR.  Little-endian, no padding.
 *
 *   offset size
 *      0    8   "DPOSCAL1"
 *      8    4   format version, 1
 *     12    4   length of this header, 512
 *     16   16   CPU serial number, four words as read from 0x01C23800, +4, +8, +12
 *     32    3   JEDEC code of the flash chip, then one zero byte
 *     36    4   flash address of the data, 0x1EB000
 *     40    4   length of the data, 0x15000
 *     44   36   checksum of the installed firmware: the nine words of struct ck_fw; all zero = not known
 *     80   32   SHA-256 of the data
 *    112  396   zeros
 *    508    4   CRC-32 (zlib) of bytes 0..507
 *
 * No time and no counter: equal calibration on the same device gives an equal file, so it is not saved twice. */
#ifndef SV_CALFILE_H
#define SV_CALFILE_H
#include "hw.h"

#define CAL_HDR_BYTES 512u
#define CAL_ADDR      0x1EB000u
#define CAL_BYTES     0x15000u

struct cal_meta { u32 sid[4]; u8 jedec[3]; u32 fw_sum[9]; };

void cal_header_build(u8 out[CAL_HDR_BYTES], const struct cal_meta *m, const u8 *data /* CAL_BYTES */);
void sv_sha256(const u8 *p, u32 n, u8 out[32]);
#endif
