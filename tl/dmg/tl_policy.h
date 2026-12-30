/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HENGE_TL_POLICY_H
#define HENGE_TL_POLICY_H

#include <stddef.h>
#include <stdint.h>

/* Pure C11 validation and security policies for macOS app bundle import. */

/* Valid single path component name (no NULL, empty, ".", "..", >255, '/', '\\', or control chars).
   Returns 1 if valid, 0 if rejected. */
int tl_entry_name_valid(const char *name);

/* Valid CFBundleExecutable relative path (non-empty, len <= 255, no leading '/',
   no '\\', no control chars, no "." or ".." segment, no "//" or trailing '/').
   Returns 1 if valid, 0 if rejected. */
int tl_exec_name_valid(const char *name);

/* Validates that a relative symlink at rel_link_path pointing to target stays strictly
   confined within the bundle root (never pops above depth 0 at any step).
   If resolved_out && out_cap, writes the normalized relative path without leading '/'.
   Returns 1 if confined/valid, 0 if rejected. */
int tl_symlink_confined(const char *rel_link_path, const char *target, char *resolved_out, size_t out_cap);

/* Walks bundle_root without following symlinks and rejects unconfined symlinks,
   multi-hop symlink escapes/loops, special files (FIFOs/devices/sockets),
   excessive depth (>32), or excessive entry count (>20000).
   Returns 0 on success, -1 with reason in err. */
int tl_validate_bundle_symlinks(const char *bundle_root, char *err, size_t errlen);

/* Produces a deterministic filesystem-safe ASCII id ([A-Za-z0-9._-], max 96 chars,
   no "..", no leading '.' or '-'). Falls back to sanitized bundle_name plus FNV-1a
   32-bit hex suffix when bundle_id is empty, sanitized, or truncated.
   Returns 0 on success, -1 if out == NULL || out_cap < 16. */
int tl_safe_app_id(const char *bundle_id, const char *bundle_name, char *out, size_t out_cap);

/* Finds the highest-resolution PNG-encoded icon chunk inside an Apple 'icns' blob.
   Preference: ic10 > ic09 > ic14 > ic08 > ic13 > ic07 > ic12 > ic11.
   Returns 0 on success, -1 if none found or container is malformed. */
int tl_icns_find_best_png(const uint8_t *data, size_t len, size_t *out_off, size_t *out_len);

/* Defense-in-depth check for guest libc file calls inside in-process tl/.
   Normalizes '.' and '..' segments and returns 1 if path targets Documents/Machines,
   Documents/StikJIT, or any filename matching pairingFile.plist (case-insensitive). */
int tl_guest_path_blocked(const char *path);

#endif
