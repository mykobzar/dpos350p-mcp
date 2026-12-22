/* Weak defaults for parts provided by other drivers (USB: usb_musb.c, ESP link: spi_esp.c / proto*.c). */
#include "hw.h"

WEAK void usb_poll(void) {}
WEAK int usb_init(u32 init_flags) { (void)init_flags; return -1; }
WEAK void esp_poll(void) {}
WEAK void usb_deinit(void) { usb_quiesce(); }
WEAK int esp_busy(void) { return 0; }
WEAK void fpga_gen_safe(int at_exit) { (void)at_exit; }
