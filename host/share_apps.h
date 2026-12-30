/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Protected host <-> guest manifest, read-only .app sync, and busy-guarded App Data endpoints. */
#ifndef HENGEVM_SHARE_APPS_H
#define HENGEVM_SHARE_APPS_H

#include <stddef.h>
#include <stdint.h>

#define HV_SHARE_APPS_MAX_BUNDLES 128u
#define HV_SHARE_APPS_MAX_DEPTH 32
#define HV_SHARE_APPS_MAX_ENTRIES 16384u
#define HV_SHARE_APPS_MAX_META_BYTES (256u * 1024u)
#define HV_SHARE_APPS_MAX_REL_PATH 512u
#define HV_SHARE_APPS_MAX_APPDATA_PUT (64u * 1024u * 1024u)

/* Configures host directories for shared Mac Apps (read-only) and App Data (busy-guarded RW).
   Passing NULL clears the corresponding root. */
void hv_share_apps_set_roots(const char *apps_dir, const char *appdata_dir);

/* Sets whether an in-process tl/ app is currently active (1 = App Data writes/reads return 409). */
void hv_share_apps_set_appdata_busy(int busy);
int hv_share_apps_is_appdata_busy(void);

/* Builds JSON manifest {"version":1,"apps":[...]} for apps_dir.
   Returns 0 on success (caller frees *out_json), -1 with errno set on error (ENOENT if unconfigured). */
int hv_share_apps_build_manifest(char **out_json, size_t *out_len);

/* Builds JSON entry list for a single .app bundle without following symlinks.
   Returns 0 on success (caller frees *out_json), -1 with errno set (ENOENT, EACCES, EINVAL, ENAMETOOLONG). */
int hv_share_apps_build_bundle_list(const char *app_name, char **out_json, size_t *out_len);

/* Opens a regular file inside app_name at rel_path strictly read-only with O_NOFOLLOW at every segment.
   Returns 0 on success with *out_fd and *out_size set, or -1 with errno set. */
int hv_share_apps_open_bundle_file(const char *app_name, const char *rel_path, int *out_fd, uint64_t *out_size);

/* Validates "<safe-app-id>/<relpath>" (or "<safe-app-id>" when relpath is optional).
   Returns 1 if valid, 0 if rejected. */
int hv_share_apps_validate_appdata_path(const char *subpath, char *out_app_id, size_t id_cap,
                                        char *out_rel, size_t rel_cap);

/* Opens a regular file under appdata_dir/<safe-app-id>/<relpath> with O_NOFOLLOW checks.
   If busy flag is set, returns -1 and sets *out_http_status = 409.
   When write_mode != 0, creates missing parent directories and writes to a temp file path returned
   via caller-provided open helper (or directly opens O_RDWR|O_CREAT|O_NOFOLLOW).
   Returns 0 on success, -1 with *out_http_status set (400/403/404/409/500). */
int hv_share_apps_open_appdata_file(const char *subpath, int write_mode, int *out_fd, uint64_t *out_size,
                                    int *out_http_status);

/* Atomically writes data to appdata_dir/<safe-app-id>/<relpath> via temp file + renameat.
   Returns 0 on success, -1 with *out_http_status set (400/403/409/413/500). */
int hv_share_apps_write_appdata_file(const char *subpath, const uint8_t *data, size_t len, int *out_http_status);

/* Deletes a single regular file under appdata_dir/<safe-app-id>/<relpath> without following symlinks.
   Returns 0 on success, -1 with *out_http_status set (400/403/404/409/500). */
int hv_share_apps_delete_appdata_file(const char *subpath, int *out_http_status);

#endif
