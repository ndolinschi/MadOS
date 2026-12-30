#ifndef HENGEVM_SHARE_H
#define HENGEVM_SHARE_H

#include <stddef.h>
#include <stdint.h>

/* What the Mac and the device share: a folder and the clipboard (see share.c). The guest reaches this
   at HV_SHARE_ADDR, port 80, which the network hands to the Unix socket. Returns 0, or -1 if the socket
   can't be made. agent is the gzipped helper that runs inside macOS, served to the guest; it may be NULL. */
#define HV_SHARE_ADDR "10.0.2.4"
#define HV_SHARE_MOUNT_RDONLY 1u
int hv_share_start(const char *folder, const char *socket_path, const char *agent);
/* Dynamic WebDAV mounts routed longest-prefix-first alongside the primary folder. */
int hv_share_mount(const char *prefix, const char *host_dir, unsigned flags);
int hv_share_unmount(const char *prefix);
void hv_share_clear_mounts(void);

/* The device's clipboard, for the guest to pick up. */
void hv_share_set_clipboard(const char *text);
/* What the guest last copied, once: a malloc'd string, or NULL if nothing is new. */
char *hv_share_take_clipboard(void);
/* Seconds since the helper in macOS was last heard from, or -1 if it never has been. */
long hv_share_agent_seen(void);
/* Guest text-field focus state (HV_SHARE_FOCUS_* in share_focus.h), expiring when stale. */
int hv_share_text_focus(uint64_t *generation);
/* Bounded guest window catalog, frame cache, watch list, and command queue (share_windows.h). */
size_t hv_share_windows_catalog(char *out, size_t cap, uint64_t *generation);
int hv_share_windows_frame(uint32_t win_id, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h, uint64_t *seq);
int hv_share_windows_enqueue(const char *json_cmd);
void hv_share_windows_set_watch(const uint32_t *ids, size_t count, uint32_t fps, uint32_t scale);
/* Protected read-only /.henge/apps/ manifest roots and busy-guarded /.henge/appdata/ control. */
void hv_share_set_apps_roots(const char *apps_dir, const char *appdata_dir);
void hv_share_set_appdata_busy(int busy);

#endif
