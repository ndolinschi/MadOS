/* SPDX-License-Identifier: GPL-2.0-or-later */
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "tl_policy.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static size_t append_chunk(uint8_t *dst, const char type[4], const uint8_t *payload, size_t plen) {
    memcpy(dst, type, 4);
    put_be32(dst + 4, (uint32_t)(8 + plen));
    if (plen) memcpy(dst + 8, payload, plen);
    return 8 + plen;
}

static void mkdir_p_simple(const char *path) {
    assert(mkdir(path, 0755) == 0);
}

static void write_file(const char *path, const char *s) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, s, strlen(s)) == (ssize_t)strlen(s));
    close(fd);
}

static void test_entry_names(void) {
    assert(tl_entry_name_valid("Info.plist") == 1);
    assert(tl_entry_name_valid("Foo.app") == 1);
    assert(tl_entry_name_valid(".hidden") == 1);
    assert(tl_entry_name_valid("a-b_c.1") == 1);

    assert(tl_entry_name_valid(NULL) == 0);
    assert(tl_entry_name_valid("") == 0);
    assert(tl_entry_name_valid(".") == 0);
    assert(tl_entry_name_valid("..") == 0);
    assert(tl_entry_name_valid("a/b") == 0);
    assert(tl_entry_name_valid("a\\b") == 0);
    assert(tl_entry_name_valid("a\nb") == 0);
    assert(tl_entry_name_valid("a\x1f" "b") == 0);
    assert(tl_entry_name_valid("a\x7f" "b") == 0);

    char maxok[256];
    memset(maxok, 'a', 255);
    maxok[255] = '\0';
    assert(tl_entry_name_valid(maxok) == 1);

    char toolong[257];
    memset(toolong, 'a', 256);
    toolong[256] = '\0';
    assert(tl_entry_name_valid(toolong) == 0);
}

static void test_exec_names(void) {
    assert(tl_exec_name_valid("MyApp") == 1);
    assert(tl_exec_name_valid("Helpers/MyHelper") == 1);
    assert(tl_exec_name_valid("a.b_c-1") == 1);

    assert(tl_exec_name_valid(NULL) == 0);
    assert(tl_exec_name_valid("") == 0);
    assert(tl_exec_name_valid(".") == 0);
    assert(tl_exec_name_valid("..") == 0);
    assert(tl_exec_name_valid("../evil") == 0);
    assert(tl_exec_name_valid("a/../b") == 0);
    assert(tl_exec_name_valid("./MyApp") == 0);
    assert(tl_exec_name_valid("/bin/sh") == 0);
    assert(tl_exec_name_valid("a//b") == 0);
    assert(tl_exec_name_valid("a/") == 0);
    assert(tl_exec_name_valid("a\\b") == 0);
    assert(tl_exec_name_valid("a\tb") == 0);
    assert(tl_exec_name_valid("a\x7f" "b") == 0);

    char toolong[257];
    memset(toolong, 'x', 256);
    toolong[256] = '\0';
    assert(tl_exec_name_valid(toolong) == 0);
}

static void test_symlink_confined(void) {
    char out[512];
    assert(tl_symlink_confined("Contents/Frameworks/Foo.framework/Versions/Current", "A", out, sizeof out) == 1);
    assert(strcmp(out, "Contents/Frameworks/Foo.framework/Versions/A") == 0);

    assert(tl_symlink_confined("Contents/Frameworks/Foo.framework/Foo", "Versions/Current/Foo", out, sizeof out) == 1);
    assert(strcmp(out, "Contents/Frameworks/Foo.framework/Versions/Current/Foo") == 0);

    assert(tl_symlink_confined("Contents/Frameworks/Foo.framework/Helpers/Bar", "../Versions/Current/Foo", out, sizeof out) == 1);
    assert(strcmp(out, "Contents/Frameworks/Foo.framework/Versions/Current/Foo") == 0);

    assert(tl_symlink_confined("a/b", "../c", out, sizeof out) == 1);
    assert(strcmp(out, "c") == 0);

    assert(tl_symlink_confined("a/b", ".", out, sizeof out) == 1);
    assert(strcmp(out, "a") == 0);

    /* Reject escapes, including transient dip below root. */
    assert(tl_symlink_confined("Foo", "../Bar", out, sizeof out) == 0);
    assert(tl_symlink_confined("a/b", "../../a/c", out, sizeof out) == 0);
    assert(tl_symlink_confined("a/b", "/etc/passwd", out, sizeof out) == 0);
    assert(tl_symlink_confined("/a/b", "c", out, sizeof out) == 0);
    assert(tl_symlink_confined("../a/b", "c", out, sizeof out) == 0);
    assert(tl_symlink_confined("a/b", "c\\d", out, sizeof out) == 0);
    assert(tl_symlink_confined("a/b", "c\nd", out, sizeof out) == 0);
    assert(tl_symlink_confined("", "a", out, sizeof out) == 0);
    assert(tl_symlink_confined("a", "", out, sizeof out) == 0);
    assert(tl_symlink_confined(NULL, "a", out, sizeof out) == 0);
    assert(tl_symlink_confined("a", NULL, out, sizeof out) == 0);
    assert(tl_symlink_confined("Contents/Frameworks/Foo.framework/Versions/Current", "A", out, 4) == 0);
}

static void test_validate_bundle_symlinks(void) {
    char tmpl[] = "/tmp/tl_policy_test.XXXXXX";
    char *root = mkdtemp(tmpl);
    assert(root != NULL);

    char p[512], err[256];
    snprintf(p, sizeof p, "%s/Contents", root); mkdir_p_simple(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks", root); mkdir_p_simple(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework", root); mkdir_p_simple(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions", root); mkdir_p_simple(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/A", root); mkdir_p_simple(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/A/Foo", root); write_file(p, "bin");
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/Current", root); assert(symlink("A", p) == 0);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Foo", root); assert(symlink("Versions/Current/Foo", p) == 0);

    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == 0);

    /* Escaping symlink */
    snprintf(p, sizeof p, "%s/Contents/Escape", root);
    assert(symlink("../../etc/passwd", p) == 0);
    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == -1);
    assert(unlink(p) == 0);

    /* Absolute symlink */
    snprintf(p, sizeof p, "%s/Contents/Abs", root);
    assert(symlink("/etc/hosts", p) == 0);
    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == -1);
    assert(unlink(p) == 0);

    /* Multi-hop escape: Contents/up -> .., Contents/esc -> up/../secret */
    char up[512], esc[512];
    snprintf(up, sizeof up, "%s/Contents/up", root);
    snprintf(esc, sizeof esc, "%s/Contents/esc", root);
    assert(symlink("..", up) == 0);
    assert(symlink("up/../secret", esc) == 0);
    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == -1);
    assert(unlink(esc) == 0);
    assert(unlink(up) == 0);

    /* Symlink loop */
    char la[512], lb[512];
    snprintf(la, sizeof la, "%s/Contents/la", root);
    snprintf(lb, sizeof lb, "%s/Contents/lb", root);
    assert(symlink("lb", la) == 0);
    assert(symlink("la", lb) == 0);
    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == -1);
    assert(unlink(la) == 0);
    assert(unlink(lb) == 0);

    /* FIFO rejected */
    snprintf(p, sizeof p, "%s/Contents/fifo", root);
    assert(mkfifo(p, 0600) == 0);
    assert(tl_validate_bundle_symlinks(root, err, sizeof err) == -1);
    assert(unlink(p) == 0);

    /* Clean up valid fixture */
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Foo", root); unlink(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/Current", root); unlink(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/A/Foo", root); unlink(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions/A", root); rmdir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework/Versions", root); rmdir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Foo.framework", root); rmdir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks", root); rmdir(p);
    snprintf(p, sizeof p, "%s/Contents", root); rmdir(p);
    rmdir(root);
}

static void assert_safe_id_invariants(const char *id, size_t max_cap) {
    size_t n = strlen(id);
    assert(n >= 1 && n <= 96 && n < max_cap);
    assert(id[0] != '.' && id[0] != '-');
    assert(strstr(id, "..") == NULL);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        assert(ok);
    }
}

static void test_safe_app_id(void) {
    char id1[128], id2[128], id3[16];
    assert(tl_safe_app_id("com.example.App", "MyApp", NULL, sizeof id1) == -1);
    assert(tl_safe_app_id("com.example.App", "MyApp", id1, 15) == -1);

    assert(tl_safe_app_id("com.example.App", "MyApp", id1, sizeof id1) == 0);
    assert(strcmp(id1, "com.example.App") == 0);
    assert_safe_id_invariants(id1, sizeof id1);

    /* Fallback to bundle_name + deterministic hash */
    assert(tl_safe_app_id("", "My App!", id1, sizeof id1) == 0);
    assert(tl_safe_app_id(NULL, "My App!", id2, sizeof id2) == 0);
    assert(strcmp(id1, id2) == 0);
    assert_safe_id_invariants(id1, sizeof id1);

    /* Distinct unsafe IDs must not collide */
    assert(tl_safe_app_id("com.foo/bar", "X", id1, sizeof id1) == 0);
    assert(tl_safe_app_id("com.foo:bar", "X", id2, sizeof id2) == 0);
    assert(strcmp(id1, id2) != 0);
    assert_safe_id_invariants(id1, sizeof id1);
    assert_safe_id_invariants(id2, sizeof id2);

    /* Leading dots/dashes and ".." sanitized */
    assert(tl_safe_app_id("..--evil..id", "X", id1, sizeof id1) == 0);
    assert_safe_id_invariants(id1, sizeof id1);

    /* Long bundle id truncated with hash suffix */
    char longid[200];
    memset(longid, 'z', sizeof longid - 1);
    longid[sizeof longid - 1] = '\0';
    assert(tl_safe_app_id(longid, "Long", id1, sizeof id1) == 0);
    assert_safe_id_invariants(id1, sizeof id1);

    /* Small 16-byte buffer */
    assert(tl_safe_app_id("com.example.VeryLongApp", "App", id3, sizeof id3) == 0);
    assert_safe_id_invariants(id3, sizeof id3);
}

static void test_icns(void) {
    static const uint8_t png1[] = "\x89PNG\r\n\x1a\nAAA";
    static const uint8_t png2[] = "\x89PNG\r\n\x1a\nBBBBBB";
    static const uint8_t notpng[] = "NOTAPNG123456";
    uint8_t buf[256];
    size_t pos = 8;

    memcpy(buf, "icns", 4);
    pos += append_chunk(buf + pos, "TOC ", notpng, 4);
    size_t off07 = pos + 8;
    pos += append_chunk(buf + pos, "ic07", png1, sizeof png1 - 1);
    size_t off09 = pos + 8;
    pos += append_chunk(buf + pos, "ic09", png2, sizeof png2 - 1);
    pos += append_chunk(buf + pos, "ic10", notpng, sizeof notpng - 1); /* skipped: not PNG */
    put_be32(buf + 4, (uint32_t)pos);

    size_t off = 0, len = 0;
    assert(tl_icns_find_best_png(buf, pos, &off, &len) == 0);
    assert(off == off09 && len == sizeof png2 - 1);

    /* Add valid ic10: must beat ic09 */
    size_t off10 = pos + 8;
    pos += append_chunk(buf + pos, "ic10", png1, sizeof png1 - 1);
    put_be32(buf + 4, (uint32_t)pos);
    assert(tl_icns_find_best_png(buf, pos, &off, &len) == 0);
    assert(off == off10 && len == sizeof png1 - 1);
    (void)off07;

    /* Truncated total length */
    assert(tl_icns_find_best_png(buf, pos - 1, &off, &len) == -1);
    /* Wrong magic */
    uint8_t bad[32];
    memcpy(bad, buf, sizeof bad);
    bad[0] = 'x';
    assert(tl_icns_find_best_png(bad, sizeof bad, &off, &len) == -1);
    /* Header total < 8 */
    memcpy(bad, "icns", 4);
    put_be32(bad + 4, 4);
    assert(tl_icns_find_best_png(bad, 16, &off, &len) == -1);
    /* Oversized chunk */
    memcpy(bad, "icns", 4);
    put_be32(bad + 4, 24);
    memcpy(bad + 8, "ic10", 4);
    put_be32(bad + 12, 999);
    assert(tl_icns_find_best_png(bad, 24, &off, &len) == -1);
    /* Chunk size < 8 */
    put_be32(bad + 12, 4);
    assert(tl_icns_find_best_png(bad, 24, &off, &len) == -1);
    /* Only non-PNG chunks */
    size_t npos = 8;
    npos += append_chunk(bad + npos, "is32", notpng, 8);
    put_be32(bad + 4, (uint32_t)npos);
    assert(tl_icns_find_best_png(bad, npos, &off, &len) == -1);
}

static void test_guest_path_blocked(void) {
    assert(tl_guest_path_blocked(NULL) == 0);
    assert(tl_guest_path_blocked("") == 0);
    assert(tl_guest_path_blocked("/var/mobile/Containers/Data/Application/UUID/Documents/Machines/mac.img") == 1);
    assert(tl_guest_path_blocked("/var/mobile/Documents/Mac Apps/../Machines/aux.bin") == 1);
    assert(tl_guest_path_blocked("/var/mobile/Documents/StikJIT/pairingFile.plist") == 1);
    assert(tl_guest_path_blocked("/tmp/pairingfile.plist") == 1);
    assert(tl_guest_path_blocked("/tmp/PAIRINGFILE.PLIST") == 1);
    assert(tl_guest_path_blocked("/var/mobile/Documents/./stikjit/other.txt") == 1);
    assert(tl_guest_path_blocked("/var/mobile/Documents/App Data/com.example/prefs.json") == 0);
    assert(tl_guest_path_blocked("/var/mobile/Documents/Shared/notes.txt") == 0);
    assert(tl_guest_path_blocked("/var/mobile/Documents/Mac Apps/Hello.app/Contents/Info.plist") == 0);
}

int main(void) {
    test_entry_names();
    test_exec_names();
    test_symlink_confined();
    test_validate_bundle_symlinks();
    test_safe_app_id();
    test_icns();
    test_guest_path_blocked();
    printf("test_tl_policy: all passed\n");
    return 0;
}
