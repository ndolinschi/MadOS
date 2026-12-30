/* What a Mac app is, read from its bundle: Info.plist, and which CPUs its executable has code for. */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tl_dmg_private.h"
#include "tl_policy.h"

#ifndef __APPLE__
#define MH_MAGIC_64 0xfeedfacfu
#define FAT_CIGAM 0xbebafecau
#define FAT_CIGAM_64 0xbfbafecau
#define CPU_TYPE_X86_64 0x01000007u
#define CPU_TYPE_ARM64 0x0100000cu
#define CPU_SUBTYPE_MASK 0xff000000u
#define CPU_SUBTYPE_ARM64_V8 1u
#define LC_VERSION_MIN_MACOSX 0x24u
#define LC_BUILD_VERSION 0x32u
#define PLATFORM_MACOS 1u

struct mach_header_64 {
    uint32_t magic;
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct load_command {
    uint32_t cmd;
    uint32_t cmdsize;
};

struct version_min_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t version;
    uint32_t sdk;
};

struct build_version_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t platform;
    uint32_t minos;
    uint32_t sdk;
    uint32_t ntools;
};

struct fat_header {
    uint32_t magic;
    uint32_t nfat_arch;
};

struct fat_arch {
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t offset;
    uint32_t size;
    uint32_t align;
};

struct fat_arch_64 {
    uint32_t cputype;
    uint32_t cpusubtype;
    uint64_t offset;
    uint64_t size;
    uint32_t align;
    uint32_t reserved;
};

static uint32_t swap_be32(uint32_t v) {
    const uint8_t *p = (const uint8_t *)&v;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t swap_be64(uint64_t v) {
    const uint8_t *p = (const uint8_t *)&v;
    return (uint64_t)p[0] << 56 | (uint64_t)p[1] << 48 | (uint64_t)p[2] << 40 | (uint64_t)p[3] << 32 |
           (uint64_t)p[4] << 24 | (uint64_t)p[5] << 16 | (uint64_t)p[6] << 8 | p[7];
}
#define OSSwapBigToHostInt32 swap_be32
#define OSSwapBigToHostInt64 swap_be64
#endif

static int pread_exact(int fd, void *buf, size_t len, uint64_t off) {
    uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd, p + done, len - done, (off_t)(off + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        done += (size_t)r;
    }
    return 0;
}

#ifdef __APPLE__
static void cfstr(CFDictionaryRef d, CFStringRef key, char *out, size_t len) {
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, out, (CFIndex)len, kCFStringEncodingUTF8);
}
#else
static void xml_unescape(const char *src, size_t slen, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < slen && o + 1 < cap; i++) {
        if (src[i] == '&') {
            if (slen - i >= 5 && !memcmp(src + i, "&amp;", 5)) { out[o++] = '&'; i += 4; continue; }
            if (slen - i >= 4 && !memcmp(src + i, "&lt;", 4)) { out[o++] = '<'; i += 3; continue; }
            if (slen - i >= 4 && !memcmp(src + i, "&gt;", 4)) { out[o++] = '>'; i += 3; continue; }
            if (slen - i >= 6 && !memcmp(src + i, "&quot;", 6)) { out[o++] = '"'; i += 5; continue; }
            if (slen - i >= 6 && !memcmp(src + i, "&apos;", 6)) { out[o++] = '\''; i += 5; continue; }
        }
        out[o++] = src[i];
    }
    out[o] = '\0';
}

/* Minimal XML plist reader for Linux builds: reads top-level <dict> string keys. */
static int parse_xml_plist(const uint8_t *buf, size_t len, TlAppInfo *info) {
    char *text = malloc(len + 1);
    if (!text) return -1;
    memcpy(text, buf, len);
    text[len] = '\0';
    const char *p = strstr(text, "<dict>");
    if (!p) { free(text); return -1; }
    p += 6;
    int depth = 1;
    char key[128] = "";
    int have_key = 0;

    while (*p && depth > 0) {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        if (!strncmp(p, "<!--", 4)) {
            const char *c = strstr(p + 4, "-->");
            if (!c) break;
            p = c + 3;
            continue;
        }
        if (*p != '<') { p++; continue; }
        if (!strncmp(p, "<dict>", 6) || !strncmp(p, "<array>", 7)) {
            depth++;
            have_key = 0;
            p = strchr(p, '>') + 1;
        } else if (!strncmp(p, "</dict>", 7) || !strncmp(p, "</array>", 8)) {
            depth--;
            have_key = 0;
            p = strchr(p, '>') + 1;
        } else if (depth == 1 && !strncmp(p, "<key>", 5)) {
            const char *ks = p + 5;
            const char *ke = strstr(ks, "</key>");
            if (!ke) break;
            xml_unescape(ks, (size_t)(ke - ks), key, sizeof key);
            have_key = 1;
            p = ke + 6;
        } else if (depth == 1 && have_key && !strncmp(p, "<string>", 8)) {
            const char *vs = p + 8;
            const char *ve = strstr(vs, "</string>");
            if (!ve) break;
            if (!strcmp(key, "CFBundleExecutable")) xml_unescape(vs, (size_t)(ve - vs), info->executable, sizeof info->executable);
            else if (!strcmp(key, "CFBundleIdentifier")) xml_unescape(vs, (size_t)(ve - vs), info->identifier, sizeof info->identifier);
            else if (!strcmp(key, "LSMinimumSystemVersion")) xml_unescape(vs, (size_t)(ve - vs), info->min_macos, sizeof info->min_macos);
            else if (!strcmp(key, "CFBundleDisplayName")) xml_unescape(vs, (size_t)(ve - vs), info->name, sizeof info->name);
            else if (!strcmp(key, "CFBundleName") && !info->name[0]) xml_unescape(vs, (size_t)(ve - vs), info->name, sizeof info->name);
            have_key = 0;
            p = ve + 9;
        } else {
            const char *gt = strchr(p, '>');
            if (!gt) break;
            p = gt + 1;
            if (depth == 1 && have_key && strncmp(p - 2, "/>", 2) == 0) have_key = 0;
        }
    }
    free(text);
    return depth == 0 ? 0 : -1;
}
#endif

static void version_string(uint32_t v, char *out, size_t len) {
    snprintf(out, len, "%u.%u", v >> 16, (v >> 8) & 0xff);
    if (v & 0xff) snprintf(out + strlen(out), len - strlen(out), ".%u", v & 0xff);
}

/* LC_BUILD_VERSION / LC_VERSION_MIN_MACOSX of one thin slice. */
static void slice_min(int fd, uint64_t file_size, uint64_t off, char *out, size_t len) {
    struct mach_header_64 mh;
    if (off > file_size || sizeof mh > file_size - off) return;
    if (pread_exact(fd, &mh, sizeof mh, off) != 0) return;
    if (mh.magic != MH_MAGIC_64 || mh.sizeofcmds > (1u << 24)) return;
    if (mh.sizeofcmds > file_size - off - sizeof mh) return;
    if (mh.sizeofcmds == 0) return;
    uint8_t *cmds = malloc(mh.sizeofcmds);
    if (!cmds || pread_exact(fd, cmds, mh.sizeofcmds, off + sizeof mh) != 0) { free(cmds); return; }
    uint32_t at = 0;
    for (uint32_t i = 0; i < mh.ncmds; i++) {
        if (mh.sizeofcmds - at < sizeof(struct load_command)) break;
        struct load_command lc;
        memcpy(&lc, cmds + at, sizeof lc);
        if (lc.cmdsize < sizeof(struct load_command) || lc.cmdsize > mh.sizeofcmds - at) break;
        if (lc.cmd == LC_BUILD_VERSION && lc.cmdsize >= sizeof(struct build_version_command)) {
            struct build_version_command b;
            memcpy(&b, cmds + at, sizeof b);
            if (b.platform == PLATFORM_MACOS) version_string(b.minos, out, len);
        } else if (lc.cmd == LC_VERSION_MIN_MACOSX && lc.cmdsize >= sizeof(struct version_min_command)) {
            struct version_min_command v;
            memcpy(&v, cmds + at, sizeof v);
            version_string(v.version, out, len);
        }
        at += lc.cmdsize;
    }
    free(cmds);
}

static int arch_scan(const char *exe, TlAppInfo *info) {
    int fd = open(exe, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 4) { close(fd); return -1; }
    uint64_t file_size = (uint64_t)st.st_size;
    uint32_t magic = 0;
    if (pread_exact(fd, &magic, 4, 0) != 0) { close(fd); return -1; }
    if (magic == FAT_CIGAM || magic == FAT_CIGAM_64) {
        struct fat_header fh;
        if (file_size < sizeof fh || pread_exact(fd, &fh, sizeof fh, 0) != 0) { close(fd); return -1; }
        uint32_t n = OSSwapBigToHostInt32(fh.nfat_arch);
        int wide = (magic == FAT_CIGAM_64);
        for (uint32_t i = 0; i < n && i < 32; i++) {
            uint32_t cpu, sub;
            uint64_t off;
            if (wide) {
                struct fat_arch_64 a;
                uint64_t pos = sizeof fh + (uint64_t)i * sizeof a;
                if (pos > file_size || sizeof a > file_size - pos || pread_exact(fd, &a, sizeof a, pos) != 0) break;
                cpu = OSSwapBigToHostInt32(a.cputype), sub = OSSwapBigToHostInt32(a.cpusubtype), off = OSSwapBigToHostInt64(a.offset);
            } else {
                struct fat_arch a;
                uint64_t pos = sizeof fh + (uint64_t)i * sizeof a;
                if (pos > file_size || sizeof a > file_size - pos || pread_exact(fd, &a, sizeof a, pos) != 0) break;
                cpu = OSSwapBigToHostInt32(a.cputype), sub = OSSwapBigToHostInt32(a.cpusubtype), off = OSSwapBigToHostInt32(a.offset);
            }
            if (cpu == CPU_TYPE_X86_64) info->has_x86_64 = 1;
            if (cpu == CPU_TYPE_ARM64) {
                if ((sub & ~CPU_SUBTYPE_MASK) > CPU_SUBTYPE_ARM64_V8) info->has_arm64e = 1; /* 2, or 12 on macOS 27 */
                else info->has_arm64 = 1, slice_min(fd, file_size, off, info->build_min_macos, sizeof info->build_min_macos);
            }
        }
    } else if (magic == MH_MAGIC_64) {
        struct mach_header_64 mh;
        if (file_size < sizeof mh || pread_exact(fd, &mh, sizeof mh, 0) != 0) { close(fd); return -1; }
        if (mh.cputype == CPU_TYPE_X86_64) info->has_x86_64 = 1;
        if (mh.cputype == CPU_TYPE_ARM64) {
            if ((mh.cpusubtype & ~CPU_SUBTYPE_MASK) > CPU_SUBTYPE_ARM64_V8) info->has_arm64e = 1;
            else info->has_arm64 = 1, slice_min(fd, file_size, 0, info->build_min_macos, sizeof info->build_min_macos);
        }
    } else {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int tl_app_info(const char *path, TlAppInfo *info, char *err, size_t errlen) {
    if (!path || !info) { tl_set_err(err, errlen, "invalid arguments"); return -1; }
    memset(info, 0, sizeof *info);
    struct stat st;
    if (stat(path, &st)) { tl_set_err(err, errlen, "%s does not exist", path); return -1; }
    if (S_ISREG(st.st_mode)) {
        const char *slash = strrchr(path, '/');
        snprintf(info->executable, sizeof info->executable, "%s", slash ? slash + 1 : path);
        snprintf(info->name, sizeof info->name, "%s", info->executable);
        if (arch_scan(path, info)) { tl_set_err(err, errlen, "%s is not a Mach-O executable", path); return -1; }
        return 0;
    }
    char plist_path[PATH_MAX];
    int pn = snprintf(plist_path, sizeof plist_path, "%s/Contents/Info.plist", path);
    if (pn < 0 || (size_t)pn >= sizeof plist_path) { tl_set_err(err, errlen, "path too long"); return -1; }
    uint8_t *buf = NULL;
    size_t blen = 0;
    int fd = open(plist_path, O_RDONLY | O_NOFOLLOW);
    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 0 && st.st_size < (16 << 20)) {
        blen = (size_t)st.st_size;
        buf = malloc(blen ? blen : 1);
        if (buf && blen > 0 && pread_exact(fd, buf, blen, 0) != 0) {
            free(buf);
            buf = NULL;
        }
    }
    if (fd >= 0) close(fd);
    if (!buf) { tl_set_err(err, errlen, "%s has no Contents/Info.plist: not a Mac app", path); return -1; }

#ifdef __APPLE__
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, buf, (CFIndex)blen, kCFAllocatorNull);
    CFPropertyListRef pl = data ? CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL) : NULL;
    if (data) CFRelease(data);
    free(buf);
    if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID()) {
        if (pl) CFRelease(pl);
        tl_set_err(err, errlen, "%s: Info.plist cannot be read", path);
        return -1;
    }
    cfstr(pl, CFSTR("CFBundleExecutable"), info->executable, sizeof info->executable);
    cfstr(pl, CFSTR("CFBundleIdentifier"), info->identifier, sizeof info->identifier);
    cfstr(pl, CFSTR("LSMinimumSystemVersion"), info->min_macos, sizeof info->min_macos);
    cfstr(pl, CFSTR("CFBundleDisplayName"), info->name, sizeof info->name);
    if (!info->name[0]) cfstr(pl, CFSTR("CFBundleName"), info->name, sizeof info->name);
    CFRelease(pl);
#else
    int prc = parse_xml_plist(buf, blen, info);
    free(buf);
    if (prc != 0) {
        tl_set_err(err, errlen, "%s: Info.plist cannot be read", path);
        return -1;
    }
#endif

    if (!info->executable[0]) { tl_set_err(err, errlen, "%s: Info.plist names no executable", path); return -1; }
    if (!tl_exec_name_valid(info->executable)) {
        tl_set_err(err, errlen, "%s: Info.plist names an invalid executable", path);
        return -1;
    }
    char exe[PATH_MAX];
    int en = snprintf(exe, sizeof exe, "%s/Contents/MacOS/%s", path, info->executable);
    if (en < 0 || (size_t)en >= sizeof exe) { tl_set_err(err, errlen, "executable path too long"); return -1; }
    if (arch_scan(exe, info)) { tl_set_err(err, errlen, "%s: the executable is missing or not Mach-O", path); return -1; }
    return 0;
}
