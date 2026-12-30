/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HENGE_TL_ZIP_IMPORT_H
#define HENGE_TL_ZIP_IMPORT_H

#include <stddef.h>

/* Safely imports top-level .app bundles (or .app bundles inside one wrapper folder,
   skipping __MACOSX/) from a ZIP archive into dest_dir.
   Rejects zip-slip, escaping/absolute symlinks, special files, encrypted entries,
   and zip bombs. Preserves confined relative symlinks (validated in a second pass).
   Returns count of imported .app bundles (0 if none), or -1 with reason in err. */
int tl_zip_import(const char *zip_path, const char *dest_dir, char *err, size_t errlen);

#endif
