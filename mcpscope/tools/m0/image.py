"""M0-V: parsing the ESP module firmware image on the PC (without contacting the module).

Layout as in `dpos350p/esp/fw/ota.sh` and `main.c:update_body`: image header 24 bytes, segment header 8 bytes,
then `esp_app_desc_t`: magic 0xABCD5432 (offset 32), version (48), project name (80), ELF hash (176).
Offsets inside esp_app_desc_t (IDF): magic 0, secure_version 4, reserv1 8, version 16, project_name 48, time 80, date 96,
idf_ver 112, app_elf_sha256 144. Image -> +32 from the start of the file."""
import hashlib
import struct
import zlib

APP_DESC_AT = 32
APP_DESC_MAGIC = 0xABCD5432
IMG_MAGIC = 0xE9
CHIP_IDS = {'esp32c5': 23, 'esp32s3': 9}         # esp_image_format.h: ESP_CHIP_ID_ESP32C5 = 0x0017, ESP32S3 = 0x0009
PROJECT = 'dposesp'
# app partition size (partitions*.csv): C5 - 0x300000, S3 - 0x180000
SLOT_MAX = {'esp32c5': 0x300000, 'esp32s3': 0x180000}
R8C_SHA256 = 'bb3e20b1bb4be2f34640d14c4190a24b977a11acef90a1fe4c3ddf6cf54309d2'    # patch/build/releases/r8c/dposesp.bin (0.13.11)
R8C_VERSION = '0.13.11'


class ImageError(Exception):
    pass


class Image:
    def __init__(self, data):
        self.data = bytes(data)
        self.size = len(self.data)
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        self.crc32 = zlib.crc32(self.data) & 0xffffffff
        if self.size < APP_DESC_AT + 256:
            raise ImageError('image shorter than the headers (%d bytes)' % self.size)
        if self.data[0] != IMG_MAGIC:
            raise ImageError('no ESP image magic (0xE9 at the start)')
        if struct.unpack_from('<I', self.data, APP_DESC_AT)[0] != APP_DESC_MAGIC:
            raise ImageError('no esp_app_desc_t (magic 0xABCD5432 at offset 32)')
        self.chip_id = struct.unpack_from('<H', self.data, 12)[0]
        d = APP_DESC_AT
        self.version = self._s(d + 16, 32)
        self.project = self._s(d + 48, 32)
        self.elf_sha256 = self.data[d + 144:d + 176].hex()

    def _s(self, at, n):
        return self.data[at:at + n].split(b'\0')[0].decode('ascii', 'replace')


def load(path):
    try:
        with open(path, 'rb') as f:
            return Image(f.read())
    except OSError as e:
        raise ImageError('image cannot be read: %s' % e) from None


def check_for_chip(img, chip):
    """Image of the same project and for the same chip, fits in the partition. -> list of problems (empty - usable)."""
    errs = []
    if img.project != PROJECT:
        errs.append('image project %r, expected %r' % (img.project, PROJECT))
    want = CHIP_IDS.get(chip)
    if want is None:
        errs.append('module chip %r is unknown to the installer' % chip)
    else:
        if img.chip_id != want:
            errs.append('image for chip %d, module has %s (%d)' % (img.chip_id, chip, want))
        if img.size > SLOT_MAX[chip]:
            errs.append('image of %d bytes is larger than the partition %d' % (img.size, SLOT_MAX[chip]))
    return errs
