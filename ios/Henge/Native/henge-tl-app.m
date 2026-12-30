/* Mac apps with windows (experimental): an AppKit app loaded by Henge's translation layer and run on the main thread
   against Henge's AppKit (tl/shim/appkit), its windows shown by MacScreenView (Swift) through the calls below. */
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <string.h>

#include "henge-ios-jit.h"
#include "henge-tl.h"
#include "henge-vm.h"
#include "../../../tl/dmg/tl_policy.h"
#include "../../../tl/loader/tl_loader.h"
#include "../../../tl/shim/appkit/HKShim.h"

HengeDualMapping *henge_ios_jit_get_mapping(void);
extern _Atomic int henge_tl_ran;
void henge_tl_mark_ran(void); /* henge-tl.c: one program or app per launch */

static TlImage *g_exe;
static NSString *g_app;
static NSString *g_app_home;
static NSString *g_app_tmp;
static NSArray<NSString *> *g_args;
static void (*g_changed)(void);
static HKPresenter g_presenter = {{1180, 680}, 3, NULL};

static void log_line(const char *line) { fprintf(stderr, "%s\n", line); }

/* Henge's AppKit for what iOS lacks; iOS's own libraries for the rest. A library iOS keeps elsewhere (AudioUnit's
   calls are in AudioToolbox) is found by name among what is loaded. */
static void *shim_lookup(const char *install_name, const char *symbol) {
    void *s = hk_lookup(install_name, symbol);
    if (s) return s;
    char buf[1024];
    if (install_name && *install_name && !tl_ios_map_install_name(install_name, buf, sizeof buf) && strncmp(symbol, "_OBJC_", 6))
        return dlsym(RTLD_DEFAULT, symbol + 1);
    return NULL;
}

/* iOS's library names. Built for the Mac (tests/test_tl_app), the frameworks whose Mac versions load the real
   AppKit are refused as well, as tl/tools/tlios does: on iOS they don't, and with AppKit loaded UIFoundation draws
   text the AppKit way, which iOS never does. */
static const char *map_name(const char *name, char *buf, size_t len) {
#if TARGET_OS_OSX
    static const char *const appkit_loaders[] = {"/AuthenticationServices.framework/", "/ScreenCaptureKit.framework/",
                                                 "/MediaPlayer.framework/", "/SafariServices.framework/",
                                                 "/LocalAuthenticationEmbeddedUI.framework/", "/Accessibility.framework/",
                                                 "/MetalKit.framework/", "/WebKit.framework/", "/AVKit.framework/", "/StoreKit.framework/", NULL};
    for (int i = 0; appkit_loaders[i]; i++)
        if (strstr(name, appkit_loaders[i])) return NULL;
#endif
    return tl_ios_map_install_name(name, buf, len);
}

/* A process the app starts inside Henge (processes as threads) runs as its own .app: a helper's bundle. */
static void process_started(int ns, const char *path) {
    const char *macos = strstr(path, ".app/Contents/MacOS/");
    if (!macos) return;
    char app[4096];
    snprintf(app, sizeof app, "%.*s", (int)(macos - path + 4), path);
    tl_adopt_ns_bundle(ns, app);
    fprintf(stderr, "henge: tl: process %d runs %s\n", ns, app);
}

/* Where each of the app's libraries went, for reading a crash's addresses later. */
static void image_linked(TlImage *im) {
    fprintf(stderr, "henge: tl: image %s at %p (%zu MB)\n", tl_image_path(im), tl_image_base(im), tl_image_size(im) >> 20);
}

static void window_changed(NSWindow *window, int visible) {
    (void)window, (void)visible;
    if (g_changed) g_changed();
}

/* Google Chrome itself (not Chromium): its pages need renderer processes. */
static BOOL is_branded_chrome(NSString *app) {
    NSString *fw = [app stringByAppendingPathComponent:@"Contents/Frameworks/Google Chrome Framework.framework"];
    return [[NSFileManager defaultManager] fileExistsAtPath:fw];
}

static BOOL is_chromium_app(NSString *app, BOOL *outBranded, BOOL *outElectron) {
    NSString *fw = [app stringByAppendingPathComponent:@"Contents/Frameworks"];
    NSArray *names = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:fw error:nil];
    BOOL chromium = NO, branded = NO, electron = NO;
    for (NSString *n in names) {
        /* Chromium-based browsers ship "<Name> Framework.framework" with Chromium's helper apps inside (Chrome,
           Chromium, Helium, Brave, Edge...); CEF and Electron apps carry their framework by name. */
        NSString *helpers = [fw stringByAppendingPathComponent:[n stringByAppendingPathComponent:@"Versions/Current/Helpers"]];
        if ([n isEqualToString:@"Chromium Embedded Framework.framework"] || [n isEqualToString:@"Electron Framework.framework"] ||
            ([n hasSuffix:@" Framework.framework"] && [[NSFileManager defaultManager] fileExistsAtPath:helpers]))
            chromium = YES;
        if ([n isEqualToString:@"Google Chrome Framework.framework"] || [n hasPrefix:@"Google Chrome for Testing"]) branded = YES;
        if ([n isEqualToString:@"Electron Framework.framework"]) electron = YES;
    }
    if (outBranded) *outBranded = branded;
    if (outElectron) *outElectron = electron;
    return chromium;
}

static BOOL browser_trust_enabled(void) {
    return tl_browser_trust_enabled() != 0;
}

int henge_tl_is_chromium_app(const char *app_path) {
    if (!app_path || !*app_path) return 0;
    @autoreleasepool {
        return is_chromium_app(@(app_path), NULL, NULL) ? 1 : 0;
    }
}

static int is_png_bytes(const uint8_t *buf, size_t len) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    return buf && len >= 8 && !memcmp(buf, sig, 8);
}

static NSString *resolve_icon_path(NSString *app_path) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *res_dir = [app_path stringByAppendingPathComponent:@"Contents/Resources"];
    NSString *plist_path = [app_path stringByAppendingPathComponent:@"Contents/Info.plist"];
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:plist_path];
    for (NSString *key in @[@"CFBundleIconFile", @"CFBundleIconName"]) {
        id raw = info[key];
        if (![raw isKindOfClass:[NSString class]]) continue;
        NSString *name = (NSString *)raw;
        if (!name.length || [name containsString:@"/"] || [name containsString:@"\\"] || [name containsString:@".."]) continue;
        if (tl_entry_name_valid(name.UTF8String)) {
            NSString *direct = [res_dir stringByAppendingPathComponent:name];
            if ([fm fileExistsAtPath:direct]) return direct;
        }
        NSString *with_icns = [name.pathExtension.lowercaseString isEqualToString:@"icns"] ? name : [name stringByAppendingPathExtension:@"icns"];
        if (tl_entry_name_valid(with_icns.UTF8String)) {
            NSString *p = [res_dir stringByAppendingPathComponent:with_icns];
            if ([fm fileExistsAtPath:p]) return p;
        }
    }
    NSArray<NSString *> *entries = [fm contentsOfDirectoryAtPath:res_dir error:nil];
    for (NSString *entry in entries) {
        if ([entry.pathExtension.lowercaseString isEqualToString:@"icns"] && tl_entry_name_valid(entry.UTF8String))
            return [res_dir stringByAppendingPathComponent:entry];
    }
    return nil;
}

int henge_tl_extract_icon_png(const char *app_path, uint8_t *out, size_t cap, size_t *out_len) {
    if (!app_path || !*app_path || !out || !cap || !out_len) return -1;
    *out_len = 0;
    @autoreleasepool {
        NSString *path = resolve_icon_path(@(app_path));
        if (!path) return -1;
        NSDictionary *attrs = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil];
        unsigned long long fsize = [attrs fileSize];
        if (fsize == 0 || fsize > (16ULL << 20)) return -1;
        NSData *data = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil];
        if (!data || data.length == 0 || data.length > (16u << 20)) return -1;
        const uint8_t *bytes = data.bytes;
        if (is_png_bytes(bytes, data.length)) {
            if (data.length > cap) return -1;
            memcpy(out, bytes, data.length);
            *out_len = data.length;
            return 0;
        }
        size_t off = 0, len = 0;
        if (tl_icns_find_best_png(bytes, data.length, &off, &len) != 0) return -1;
        if (len > cap || off > data.length || len > data.length - off) return -1;
        memcpy(out, bytes + off, len);
        *out_len = len;
        return 0;
    }
}

void henge_tl_set_file_panel_callback(int (*cb)(int is_save, int can_choose_dirs, int allows_multiple,
                                                const char *default_name, const char *initial_dir,
                                                char *out_path, size_t out_cap)) {
    hk_set_file_panel_handler(cb);
}

static NSString *safe_app_data_root(NSString *app_path, const HengeTlInfo *info, char *suite_out, size_t suite_cap) {
    char safe_id[128] = "";
    const char *fallback = app_path.lastPathComponent.UTF8String;
    tl_safe_app_id(info ? info->identifier : NULL, (info && info->name[0]) ? info->name : fallback, safe_id, sizeof safe_id);
    if (suite_out && suite_cap) snprintf(suite_out, suite_cap, "mados.app.%s", safe_id);
    NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    if (!docs.length) docs = NSTemporaryDirectory();
    return [[docs stringByAppendingPathComponent:@"App Data"] stringByAppendingPathComponent:@(safe_id)];
}

/* What the app's main is given: for a browser built on Chromium (Chrome's open-source build, Electron and CEF apps
   alike) the switches that keep it in one process, without a JIT, drawing in software: what iOS allows. */
static NSArray<NSString *> *arguments_for(NSString *app, NSString *exe, NSString *data_root) {
    NSMutableArray *args = [NSMutableArray arrayWithObject:exe];
    BOOL branded = NO, electron = NO;
    BOOL chromium = is_chromium_app(app, &branded, &electron);
    if (chromium) {
        NSString *data = [data_root stringByAppendingPathComponent:@"Chromium"];
        [[NSFileManager defaultManager] createDirectoryAtPath:data withIntermediateDirectories:YES attributes:nil error:nil];
        [args addObject:[@"--user-data-dir=" stringByAppendingString:data]];
        if (electron && !getenv("HENGE_TL_ELECTRON_SINGLE"))
            /* Electron does not run as one process (its windows wait for a renderer that never comes): its helpers run
               as processes inside Henge, as few as it allows. */
            [args addObjectsFromArray:@[
                @"--in-process-gpu", @"--enable-features=NetworkServiceInProcess2", @"--renderer-process-limit=1",
                @"--disable-site-isolation-trials", @"--disable-features=RemoteCoreAnimationAPI,SpareRendererForSitePerProcess",
            ]];
        else if (branded)
            /* Google builds Chrome without its in-process renderer (content/browser/browser_main_loop.cc), so its
               renderers run as processes inside Henge, as few as Chrome allows: the GPU and network services in
               the browser, one renderer, no site isolation, no extensions, no WebUI toolbar or preloaded WebUI
               (each would be another renderer, another copy of Chrome's 250 MB of code). */
            [args addObjectsFromArray:@[
                @"--in-process-gpu", @"--enable-features=NetworkServiceInProcess2", @"--renderer-process-limit=1",
                @"--process-per-site", @"--disable-site-isolation-trials", @"--disable-extensions",
                @"--disable-component-extensions-with-background-pages", @"--disable-default-apps",
                @"--disable-features=RemoteCoreAnimationAPI,SpareRendererForSitePerProcess,PreloadTopChromeWebUI,"
                @"WebUIToolbar,WebUIReloadButton,WebUIBackForwardButton,WebUIHomeButton,WebUISplitTabsButton,"
                @"InitialWebUI,InitialWebUIWithoutExtensions",
            ]];
        else if (electron)
            /* Electron as one process (HENGE_TL_ELECTRON_SINGLE): its Node.js has already enabled V8's WebAssembly
               trap handler in this process, and the renderer's second enabling would be fatal. */
            [args addObjectsFromArray:@[@"--single-process", @"--disable-features=RemoteCoreAnimationAPI,WebAssemblyTrapHandler"]];
        else
            [args addObjectsFromArray:@[@"--single-process", @"--disable-features=RemoteCoreAnimationAPI"]];
        if (browser_trust_enabled()) [args addObject:@"--no-sandbox"];
        [args addObjectsFromArray:@[
            @"--test-type", /* no "unsupported command-line flag" bar over the page */
            @"--js-flags=--jitless", @"--use-mock-keychain", @"--no-first-run",
            @"--no-default-browser-check", @"--disable-component-update", @"--disable-background-networking",
            @"--disable-gpu", @"--disable-gpu-compositing", @"--disable-software-rasterizer", @"--window-position=0,0",
            [NSString stringWithFormat:@"--window-size=%d,%d", (int)g_presenter.screen_size.width, (int)g_presenter.screen_size.height],
        ]];
    }
#if TARGET_OS_OSX
    if (getenv("HENGE_TL_EXTRA_ARGS")) /* the Mac test only: more switches, space-separated */
        for (NSString *a in [@(getenv("HENGE_TL_EXTRA_ARGS")) componentsSeparatedByString:@" "])
            if (a.length) [args addObject:a];
#endif
    return args;
}

void henge_tl_app_set_screen(double width, double height, double scale) {
    g_presenter.screen_size = CGSizeMake(width, height);
    g_presenter.scale = scale;
}

void henge_tl_app_on_change(void (*callback)(void)) { g_changed = callback; }

static void (*g_finished_cb)(int);
static void app_exit_handler(int code) {
    fprintf(stderr, "henge: tl: app requested exit(%d)\n", code);
    if (g_finished_cb) g_finished_cb(code);
}

int henge_tl_app_load(const char *app_path, char *err, size_t errlen) {
    @autoreleasepool {
        if (!tl_is_allowed())
            return snprintf(err, errlen, "Mac apps without macOS are turned off in Settings."), -1;
        if (atomic_load(&henge_tl_ran)) return snprintf(err, errlen, "One Mac app per launch: quit Henge (swipe it away) and open it again."), -1;
        int vm = henge_vm_state();
        if (vm == 1 || vm == 3 || vm == 4) return snprintf(err, errlen, "Stop the Mac first: a Mac app and a Mac cannot run at once."), -1;
        HengeDualMapping *jit = henge_ios_jit_get_mapping();
        if (!jit || !jit->rw_addr || !jit->rx_addr) return snprintf(err, errlen, "Turn on JIT first."), -1;
        if (jit->size < (size_t)400 << 20) return snprintf(err, errlen, "The JIT region is too small (Settings > Performance > Code cache: 1 GB or more)."), -1;
        /* Google Chrome runs a renderer and a storage helper beside the browser, each with its own copy of Chrome's
           code (about 250 MB): four copies need the largest code cache. */
        if (is_branded_chrome(@(app_path)) && jit->size < (size_t)1400 << 20)
            return snprintf(err, errlen, "Google Chrome needs the largest code cache (Settings > Performance > Code cache: 1.5 GB). Chromium runs in less."), -1;
        if (is_chromium_app(@(app_path), NULL, NULL) && !browser_trust_enabled())
            return snprintf(err, errlen, "Chromium and Electron apps need Chromium browser compatibility enabled in Settings > Mac Apps."), -1;
        if (tl_validate_bundle_symlinks(app_path, err, errlen) != 0) return -1;
        HengeTlInfo info;
        if (henge_tl_info(app_path, &info, err, errlen)) return -1;
        if (!info.arm64)
            return snprintf(err, errlen, "This app has no runnable arm64 slice (arm64e-only or Intel). Open it in Desktop mode."), -1;
        hk_set_browser_trust(browser_trust_enabled() ? 1 : 0);
        char suite[160] = "";
        NSString *data_root = safe_app_data_root(@(app_path), &info, suite, sizeof suite);
        g_app_home = [data_root stringByAppendingPathComponent:@"Home"];
        g_app_tmp = [data_root stringByAppendingPathComponent:@"tmp"];
        tl_set_app_container(g_app_home.UTF8String, g_app_tmp.UTF8String, suite);
        tl_set_exit_handler(app_exit_handler);
        static TlHost host;
        memset(&host, 0, sizeof host);
        size_t keep = (size_t)16 << 20; /* the region's start stays QEMU's way of finding it; the rest is the app's */
        tl_host_init_region(&host, jit->rx_addr + keep, jit->rw_addr + keep, jit->size - keep);
        host.map_install_name = map_name;
        host.shim_lookup = shim_lookup;
        host.log = log_line;
        host.soft_missing = 1;
        host.no_processes = 1; /* iOS starts no processes: the app's own programs run inside Henge (below) */
        host.processes_as_threads = 1;
        host.process_started = process_started;
        host.image_linked = image_linked;
        host.high_rooms = henge_ios_take_high_room(host.high_room, host.high_room_bytes); /* Chromium's large reservations */
        g_presenter.window_changed = window_changed;
        hk_set_presenter(&g_presenter);
#if !TARGET_OS_OSX
        /* AppKit's font methods onto UIKit's font class (only those it lacks), now that a Mac app runs. Not on a Mac:
           there CoreText fonts are plain CF objects, and macOS's UIFoundation would take them for AppKit's. */
        hk_font_adopt(nil);
        hk_surfaces_as_images(); /* a compositor's IOSurface frames, shown */
        hk_layer_autoresizing(); /* and layers sized by their autoresizing masks, as on a Mac */
#else
        if (getenv("HK_SURFACE_COPY")) hk_surfaces_as_images(); /* the Mac test of the iOS way */
#endif
        atomic_store(&henge_tl_ran, 1);
        henge_tl_mark_ran();
        fprintf(stderr, "henge: tl: loading the app %s\n", info.executable);
        g_exe = tl_load(&host, info.executable, err, errlen);
        if (!g_exe) return -1;
        g_app = @(app_path);
#if TARGET_OS_OSX
        tl_main_bundle_for_everyone(); /* the Mac test only: see tl_loader.h */
#endif
        /* The app's code sees its bundle as the main bundle; Henge keeps its own (tl_bundle.m). */
        if (tl_adopt_main_bundle(app_path)) fprintf(stderr, "henge: tl: %s has no bundle identifier\n", app_path);
        g_args = arguments_for(g_app, @(info.executable), data_root);
        fprintf(stderr, "henge: tl: loaded %zu MB at %p\n", tl_image_size(g_exe) >> 20, tl_image_base(g_exe));
        return 0;
    }
}

/* HENGE_TL_DUMP=1 (henge-env.txt on the phone): each shown window's layer tree, logged 15 and 40 s after the app starts,
   with where it hangs in Henge's screen: for seeing why something the app draws does not show. */
static const char *bg_text(CGColorRef c) {
    static char buf[96];
    if (!c) return "";
    const CGFloat *k = CGColorGetComponents(c);
    size_t n = CGColorGetNumberOfComponents(c);
    if (n >= 4) snprintf(buf, sizeof buf, " bg(%.2f,%.2f,%.2f a=%.2f)", k[0], k[1], k[2], k[3]);
    else if (n == 2) snprintf(buf, sizeof buf, " bg(gray %.2f a=%.2f)", k[0], k[1]);
    else snprintf(buf, sizeof buf, " bg(%zu comps)", n);
    return buf;
}

static void dump_layer(CALayer *l, int depth) {
    if (depth > 14) return;
    CGRect f = l.frame;
    id c = l.contents;
    const char *kind = !c ? "" : CFGetTypeID((__bridge CFTypeRef)c) == CGImageGetTypeID() ? " image" : " contents:other";
    if (c && CFGetTypeID((__bridge CFTypeRef)c) == CGImageGetTypeID())
        fprintf(stderr, "%*s%s {%.0f,%.0f,%.0f,%.0f}%s %zux%zu scale=%.1f grav=%s%s%s%s op=%.2f%s\n", depth * 2, "", object_getClassName(l),
                f.origin.x, f.origin.y, f.size.width, f.size.height, kind, CGImageGetWidth((__bridge CGImageRef)c),
                CGImageGetHeight((__bridge CGImageRef)c), l.contentsScale, l.contentsGravity.UTF8String, l.hidden ? " HIDDEN" : "",
                l.geometryFlipped ? " flipped" : "", l.masksToBounds ? " clip" : "", l.opacity,
                CATransform3DIsIdentity(l.transform) ? "" : " transform");
    else
        fprintf(stderr, "%*s%s {%.0f,%.0f,%.0f,%.0f}%s%s%s%s%s op=%.2f%s sub=%lu\n", depth * 2, "", object_getClassName(l), f.origin.x,
                f.origin.y, f.size.width, f.size.height, kind, bg_text(l.backgroundColor), l.hidden ? " HIDDEN" : "",
                l.geometryFlipped ? " flipped" : "", l.masksToBounds ? " clip" : "", l.opacity,
                CATransform3DIsIdentity(l.transform) ? "" : " transform", (unsigned long)l.sublayers.count);
    for (CALayer *sub in l.sublayers) dump_layer(sub, depth + 1);
}

static void dump_windows(void) {
    NSArray<NSWindow *> *ws = hk_visible_windows();
    fprintf(stderr, "henge: tl: dump: %lu windows\n", (unsigned long)ws.count);
    for (NSWindow *w in ws) {
        CALayer *root = [w hk_rootLayer];
        fprintf(stderr, "henge: tl: dump: window %s frame {%.0f,%.0f,%.0f,%.0f}; hangs in:", object_getClassName(w), w.frame.origin.x,
                w.frame.origin.y, w.frame.size.width, w.frame.size.height);
        for (CALayer *up = root.superlayer; up; up = up.superlayer)
            fprintf(stderr, " %s{%.0f,%.0f,%.0f,%.0f}%s", object_getClassName(up), up.frame.origin.x, up.frame.origin.y, up.frame.size.width,
                    up.frame.size.height, up.geometryFlipped ? "F" : "");
        fprintf(stderr, "\n");
        dump_layer(root, 1);
    }
}

int henge_tl_app_run(void) {
    if (!g_exe) return -1;
    int argc = (int)g_args.count;
    const char **argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) return -1;
    for (int i = 0; i < argc; i++) argv[i] = strdup(g_args[i].UTF8String);
    char home_kv[1400], tmp_kv[1400];
    snprintf(home_kv, sizeof home_kv, "HOME=%s", g_app_home.length ? g_app_home.UTF8String : "/tmp");
    snprintf(tmp_kv, sizeof tmp_kv, "TMPDIR=%s", g_app_tmp.length ? g_app_tmp.UTF8String : "/tmp");
    const char *envp[] = {home_kv, tmp_kv, "LANG=en_US.UTF-8", NULL};
    if (getenv("HENGE_TL_DUMP"))
        for (int i = 0; i < 2; i++) {
            CFRunLoopTimerRef d = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent() + (i ? 40 : 15), 0, 0, 0,
                                                                  ^(CFRunLoopTimerRef timer) { dump_windows(); });
            CFRunLoopAddTimer(CFRunLoopGetMain(), d, kCFRunLoopCommonModes);
            CFRelease(d);
        }
    fprintf(stderr, "henge: tl: running the app's main on the main thread\n");
    int rc = tl_run_main(g_exe, argc, argv, envp);
    fprintf(stderr, "henge: tl: the app's main returned %d\n", rc);
    return rc;
}

/* Enters the app's main from a run-loop timer on the main thread, not from a main-queue block: the app's run loop
   then owns the main thread, and a block would keep every later main-queue block (SwiftUI's, Swift concurrency's
   main actor) waiting until the app quits. */
void henge_tl_app_run_soon(void (*finished)(int)) {
    g_finished_cb = finished;
    CFRunLoopTimerRef t = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent() + 0.05, 0, 0, 0, ^(CFRunLoopTimerRef timer) {
        (void)timer;
        int rc = henge_tl_app_run();
        if (finished) finished(rc);
    });
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
    CFRelease(t);
}

/* ---- windows, for MacScreenView ---- */

static NSArray<NSWindow *> *shown(void) { return hk_visible_windows(); }

int henge_tl_app_window_count(void) { return (int)shown().count; }

void *henge_tl_app_window_layer(int index) {
    NSArray *ws = shown();
    return index >= 0 && index < (int)ws.count ? (__bridge void *)[ws[index] hk_rootLayer] : NULL;
}

int henge_tl_app_window_frame(int index, double *x, double *y, double *w, double *h) {
    NSArray<NSWindow *> *ws = shown();
    if (index < 0 || index >= (int)ws.count) return -1;
    NSRect f = ws[index].frame;
    *x = f.origin.x, *y = f.origin.y, *w = f.size.width, *h = f.size.height;
    return 0;
}

double henge_tl_app_screen_height(void) { return g_presenter.screen_size.height; }

int henge_tl_app_snapshot_jpeg(uint8_t *out, size_t cap, size_t *out_len, double *out_w, double *out_h) {
    if (!out || !cap || !out_len) return -1;
    *out_len = 0;
    @autoreleasepool {
        double sw = g_presenter.screen_size.width;
        double sh = g_presenter.screen_size.height;
        if (sw < 1 || sh < 1) return -1;
        double scale = sw > 1280.0 ? (1280.0 / sw) : 1.0;
        size_t pw = (size_t)(sw * scale + 0.5);
        size_t ph = (size_t)(sh * scale + 0.5);
        if (pw < 1 || ph < 1 || pw > 1280 || ph > 1280) return -1;
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (!cs) return -1;
        CGContextRef ctx = CGBitmapContextCreate(NULL, pw, ph, 8, pw * 4, cs,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(cs);
        if (!ctx) return -1;
        CGContextSetRGBFillColor(ctx, 0.12, 0.13, 0.16, 1.0);
        CGContextFillRect(ctx, CGRectMake(0, 0, (CGFloat)pw, (CGFloat)ph));
        NSArray<NSWindow *> *ws = shown();
        for (NSWindow *w in ws) {
            CALayer *root = [w hk_rootLayer];
            if (!root) continue;
            NSRect f = w.frame;
            CGContextSaveGState(ctx);
#if !TARGET_OS_OSX
            CGContextTranslateCTM(ctx, 0, (CGFloat)ph);
            CGContextScaleCTM(ctx, (CGFloat)scale, -(CGFloat)scale);
            CGContextTranslateCTM(ctx, f.origin.x, sh - (f.origin.y + f.size.height));
#else
            CGContextScaleCTM(ctx, (CGFloat)scale, (CGFloat)scale);
            CGContextTranslateCTM(ctx, f.origin.x, f.origin.y);
#endif
            [root renderInContext:ctx];
            CGContextRestoreGState(ctx);
        }
        CGImageRef img = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        if (!img) return -1;
        CFMutableDataRef jpeg = CFDataCreateMutable(NULL, 0);
        if (!jpeg) {
            CGImageRelease(img);
            return -1;
        }
        CGImageDestinationRef dst = CGImageDestinationCreateWithData(jpeg, CFSTR("public.jpeg"), 1, NULL);
        if (!dst) {
            CFRelease(jpeg);
            CGImageRelease(img);
            return -1;
        }
        NSDictionary *opts = @{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality : @(0.72)};
        CGImageDestinationAddImage(dst, img, (__bridge CFDictionaryRef)opts);
        bool ok = CGImageDestinationFinalize(dst);
        CFRelease(dst);
        CGImageRelease(img);
        if (!ok) {
            CFRelease(jpeg);
            return -1;
        }
        CFIndex jlen = CFDataGetLength(jpeg);
        if (jlen <= 0 || (size_t)jlen > cap) {
            CFRelease(jpeg);
            return -1;
        }
        memcpy(out, CFDataGetBytePtr(jpeg), (size_t)jlen);
        *out_len = (size_t)jlen;
        if (out_w) *out_w = sw;
        if (out_h) *out_h = sh;
        CFRelease(jpeg);
        return 0;
    }
}

/* A point on the screen (points, origin bottom left) to the frontmost window under it and a point in it. */
static NSWindow *window_at(double sx, double sy, CGPoint *local) {
    for (NSWindow *w in [shown() reverseObjectEnumerator]) {
        NSRect f = w.frame;
        if (sx >= f.origin.x && sx < NSMaxX(f) && sy >= f.origin.y && sy < NSMaxY(f)) {
            *local = CGPointMake(sx - f.origin.x, sy - f.origin.y);
            return w;
        }
    }
    return nil;
}

static __weak NSWindow *g_grab; /* the window a drag started in keeps it */

void henge_tl_app_mouse(int type, double sx, double sy, int clicks, unsigned long flags) {
    CGPoint local = CGPointZero;
    NSWindow *w = nil;
    if (g_grab && (type == NSEventTypeLeftMouseDragged || type == NSEventTypeLeftMouseUp)) {
        w = g_grab;
        local = CGPointMake(sx - w.frame.origin.x, sy - w.frame.origin.y);
    } else {
        w = window_at(sx, sy, &local);
    }
    if (getenv("HK_LOG_EVENTS") && type != NSEventTypeMouseMoved && type != NSEventTypeLeftMouseDragged)
        fprintf(stderr, "henge: tl: mouse %d at %.0f,%.0f (%d clicks): %s\n", type, sx, sy, clicks, w ? "a window" : "no window there");
    if (!w) return;
    if (type == NSEventTypeLeftMouseDown) g_grab = w;
    if (type == NSEventTypeLeftMouseUp) g_grab = nil;
    hk_post_mouse(w, (NSEventType)type, local, flags, clicks);
}

void henge_tl_app_scroll(double sx, double sy, double dx, double dy, int phase) {
    CGPoint local;
    NSWindow *w = window_at(sx, sy, &local);
    if (w) hk_post_scroll(w, local, dx, dy, (NSEventPhase)phase);
}

void henge_tl_app_key(int down, unsigned short keycode, const char *chars, unsigned long flags) {
    NSWindow *w = NSApp.keyWindow ?: shown().lastObject;
    if (!w) return;
    NSString *c = chars ? @(chars) : @"";
    hk_post_key(w, down ? NSEventTypeKeyDown : NSEventTypeKeyUp, keycode, c, c, flags);
}

/* ---- the menu bar's menus, for MacScreenView's menu button ---- */

static NSArray *menu_items(NSMenu *menu, NSArray<NSNumber *> *path, int depth) {
    if (depth) [menu hk_prepare]; /* menuNeedsUpdate: (menus filled as they open) and the items' enabling */
    NSMutableArray *out = [NSMutableArray array];
    NSArray<NSMenuItem *> *items = menu.itemArray;
    for (NSUInteger i = 0; i < items.count; i++) {
        NSMenuItem *it = items[i];
        if (it.isHidden || ([it respondsToSelector:NSSelectorFromString(@"isAlternate")] && ((BOOL (*)(id, SEL))objc_msgSend)(it, NSSelectorFromString(@"isAlternate")))) continue;
        NSArray *here = [path arrayByAddingObject:@(i)];
        if (it.isSeparatorItem) {
            [out addObject:@{@"separator" : @YES, @"path" : here}];
            continue;
        }
        NSString *title = it.title ?: @"";
        if (!depth && i == 0 && it.submenu) /* the application menu: titled with the app's name */
            title = [[g_app lastPathComponent] stringByDeletingPathExtension] ?: title;
        if (!title.length) continue;
        NSMutableDictionary *d = [@{@"title" : title, @"enabled" : @(it.isEnabled || (!depth && it.submenu)), @"state" : @(it.state),
                                    @"path" : here} mutableCopy];
        if (it.submenu && depth < 4) d[@"children"] = menu_items(it.submenu, here, depth + 1);
        [out addObject:d];
    }
    return out;
}

const void *henge_tl_app_main_menu(void) {
    NSMenu *bar = NSApp.mainMenu;
    if (!bar.numberOfItems) return NULL;
    @autoreleasepool {
        return (__bridge_retained const void *)menu_items(bar, @[], 0);
    }
}

void henge_tl_app_menu_choose(const int *path, int depth) {
    NSMenu *menu = NSApp.mainMenu;
    for (int d = 0; menu && d < depth; d++) {
        NSMenuItem *it = [menu itemAtIndex:path[d]];
        if (!it) return;
        if (d == depth - 1) {
            if (getenv("HK_LOG_EVENTS")) fprintf(stderr, "henge: tl: menu bar item \"%s\" chosen\n", it.title.UTF8String);
            if (!it.isEnabled) return;
            /* sent from the app's run loop, as a menu's action is, not from inside iOS's menu callback */
            NSMenu *m = menu;
            NSInteger at = path[d];
            CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ [m performActionForItemAtIndex:at]; });
            CFRunLoopWakeUp(CFRunLoopGetMain());
            return;
        }
        menu = it.submenu;
    }
}
