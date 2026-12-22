#pragma once
void usb_link_poll(void);                       /* call after usb_poll(): control requests on EP2 → protocol → EP2 */
void usb_link_reset(void);                      /* fresh protocol state (USB off/on) */
