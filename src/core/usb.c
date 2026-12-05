#include "core/usb.h"
#include <stdio.h>

void usb_pump(void) {}
int usb_drive(UsbDrive *out) { (void)out; return 0; }
int usb_cache_on(UsbDrive *out) { (void)out; return 0; }
int usb_unreachable(char *name, size_t n) { if (name && n) name[0] = 0; return 0; }
unsigned usb_serial(void) { return 0; }
void usb_shutdown(void) {}
int usb_seen(char *out, size_t n) { if (out && n) out[0] = 0; return 0; }
void usb_mask_path(const char *path, const char *label, char *out, size_t n) {
  (void)label;
  if (out && n) snprintf(out, n, "%s", path ? path : "");
}
int usb_blocked(void) { return 0; }
