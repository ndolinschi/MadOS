/* SPDX-License-Identifier: GPL-2.0-or-later */
// Runs inside macOS on a Henge virtual Mac, as a LaunchAgent. It keeps the clipboard in step with the device,
// keeps the shared folder mounted, reports editable text focus tokens, and bridges individual app windows to iPadOS.
// It talks to host/share.c at 10.0.2.4, which only exists inside Henge.
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define HOST "10.0.2.4"

static int send_all(int fd, const void *p, size_t n) {
    const char *c = p;
    while (n) {
        ssize_t w = send(fd, c, n, 0);
        if (w <= 0) return -1;
        c += w, n -= (size_t)w;
    }
    return 0;
}

// One request on its own connection. A plain socket: the server is ours, and URLSession refuses plain HTTP.
static NSData *requestWithTimeout(NSString *method, NSString *path, NSData *body, int *status, unsigned long *seq, int timeoutSec) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval timeout = {.tv_sec = timeoutSec};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(80)};
    inet_pton(AF_INET, HOST, &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return nil;
    }
    NSString *head = [NSString stringWithFormat:@"%@ %@ HTTP/1.1\r\nHost: " HOST "\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n", method, path,
                                                (unsigned long)body.length];
    const char *text = head.UTF8String;
    if (send_all(fd, text, strlen(text)) != 0 || (body.length && send_all(fd, body.bytes, body.length) != 0)) {
        close(fd);
        return nil;
    }
    NSMutableData *all = [NSMutableData data];
    char piece[16384];
    for (;;) {
        ssize_t got = recv(fd, piece, sizeof piece, 0);
        if (got <= 0) break;
        [all appendBytes:piece length:(NSUInteger)got];
    }
    close(fd);
    NSRange end = [all rangeOfData:[NSData dataWithBytes:"\r\n\r\n" length:4] options:0 range:NSMakeRange(0, all.length)];
    if (end.location == NSNotFound) return nil;
    NSString *headers = [[NSString alloc] initWithData:[all subdataWithRange:NSMakeRange(0, end.location)] encoding:NSUTF8StringEncoding];
    if (sscanf(headers.UTF8String, "HTTP/1.1 %d", status) != 1) return nil;
    NSRange found = [headers rangeOfString:@"X-Henge-Seq: "];
    if (found.location != NSNotFound && seq) *seq = strtoul(headers.UTF8String + NSMaxRange(found), NULL, 10);
    NSUInteger start = NSMaxRange(end);
    return [all subdataWithRange:NSMakeRange(start, all.length - start)];
}

static NSData *request(NSString *method, NSString *path, NSData *body, int *status, unsigned long *seq) {
    return requestWithTimeout(method, path, body, status, seq, 40);
}

// ---- Editable text focus observation (fixed vocabulary only, no text/titles/app names) ----

typedef enum FocusTokenState {
    FocusStateUnknown = 0,
    FocusStateDenied = 1,
    FocusStateNone = 2,
    FocusStateEditable = 3,
} FocusTokenState;

static dispatch_queue_t focusQueue;
static dispatch_queue_t axQueue;
static _Atomic int axCheckQueued;
/* Accessed exclusively on axQueue. */
static FocusTokenState lastFocusState = FocusStateUnknown;
static AXUIElementRef lastEditableElem;
static CFAbsoluteTime lastFocusSent;
/* Accessed exclusively on the main thread. */
static AXObserverRef focusObserver;
static pid_t focusObserverPid;
static unsigned long focusPollTick;

static BOOL axBoolAttr(AXUIElementRef elem, CFStringRef attr, BOOL *outValue) {
    CFTypeRef value = NULL;
    if (AXUIElementCopyAttributeValue(elem, attr, &value) != kAXErrorSuccess || !value) return NO;
    BOOL ok = CFGetTypeID(value) == CFBooleanGetTypeID();
    if (ok && outValue) *outValue = CFBooleanGetValue((CFBooleanRef)value);
    CFRelease(value);
    return ok;
}

static BOOL axStringEquals(AXUIElementRef elem, CFStringRef attr, CFStringRef expected) {
    CFTypeRef value = NULL;
    if (AXUIElementCopyAttributeValue(elem, attr, &value) != kAXErrorSuccess || !value) return NO;
    BOOL match = CFGetTypeID(value) == CFStringGetTypeID() && CFEqual((CFStringRef)value, expected);
    CFRelease(value);
    return match;
}

// Never reads kAXValueAttribute, window titles, or application names.
static BOOL isElementEditable(AXUIElementRef elem) {
    AXUIElementSetMessagingTimeout(elem, 0.5f);
    BOOL enabled = YES;
    if (axBoolAttr(elem, kAXEnabledAttribute, &enabled) && !enabled) return NO;
    BOOL editable = NO;
    if (axBoolAttr(elem, CFSTR("AXEditable"), &editable)) return editable;
    if (axStringEquals(elem, kAXSubroleAttribute, CFSTR("AXSecureTextField")) ||
        axStringEquals(elem, kAXSubroleAttribute, CFSTR("AXSearchField"))) {
        return YES;
    }
    if (axStringEquals(elem, kAXRoleAttribute, kAXTextFieldRole) ||
        axStringEquals(elem, kAXRoleAttribute, kAXComboBoxRole) ||
        axStringEquals(elem, kAXRoleAttribute, CFSTR("AXSearchField"))) {
        Boolean settable = false;
        AXError err = AXUIElementIsAttributeSettable(elem, kAXValueAttribute, &settable);
        return err == kAXErrorSuccess ? (settable ? YES : NO) : YES;
    }
    if (axStringEquals(elem, kAXRoleAttribute, kAXTextAreaRole)) {
        Boolean settable = false;
        if (AXUIElementIsAttributeSettable(elem, kAXValueAttribute, &settable) == kAXErrorSuccess && settable) return YES;
        Boolean selSettable = false;
        if (AXUIElementIsAttributeSettable(elem, kAXSelectedTextAttribute, &selSettable) == kAXErrorSuccess && selSettable) return YES;
    }
    return NO;
}

static void sendFocusToken(const char *token) {
    NSData *payload = [NSData dataWithBytes:token length:strlen(token)];
    dispatch_async(focusQueue, ^{
        @autoreleasepool {
            int status = 0;
            requestWithTimeout(@"PUT", @"/.henge/focus", payload, &status, NULL, 5);
        }
    });
}

static void clearLastEditable(void) {
    if (lastEditableElem) {
        CFRelease(lastEditableElem);
        lastEditableElem = NULL;
    }
}

static void checkTextFocusOnAXQueue(void) {
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    BOOL keepaliveDue = (now - lastFocusSent) >= 8.0;
    if (!AXIsProcessTrusted()) {
        clearLastEditable();
        if (lastFocusState != FocusStateDenied || keepaliveDue) {
            lastFocusState = FocusStateDenied;
            lastFocusSent = now;
            sendFocusToken("denied");
        }
        return;
    }
    AXUIElementRef systemWide = AXUIElementCreateSystemWide();
    AXUIElementSetMessagingTimeout(systemWide, 0.5f);
    CFTypeRef focusedRef = NULL;
    AXError err = AXUIElementCopyAttributeValue(systemWide, kAXFocusedUIElementAttribute, &focusedRef);
    CFRelease(systemWide);

    BOOL editable = NO;
    AXUIElementRef focusedElem = NULL;
    if (err == kAXErrorSuccess && focusedRef && CFGetTypeID(focusedRef) == AXUIElementGetTypeID()) {
        focusedElem = (AXUIElementRef)focusedRef;
        AXUIElementSetMessagingTimeout(focusedElem, 0.5f);
        editable = isElementEditable(focusedElem);
    }

    if (!editable) {
        clearLastEditable();
        if (lastFocusState != FocusStateNone || keepaliveDue) {
            lastFocusState = FocusStateNone;
            lastFocusSent = now;
            sendFocusToken("none");
        }
    } else {
        BOOL sameElement = lastEditableElem != NULL && CFEqual(focusedElem, lastEditableElem);
        if (lastFocusState != FocusStateEditable) {
            clearLastEditable();
            lastEditableElem = (AXUIElementRef)CFRetain(focusedElem);
            lastFocusState = FocusStateEditable;
            lastFocusSent = now;
            sendFocusToken("editable");
        } else if (!sameElement) {
            clearLastEditable();
            lastEditableElem = (AXUIElementRef)CFRetain(focusedElem);
            lastFocusSent = now;
            sendFocusToken("refocus");
        } else if (keepaliveDue) {
            lastFocusSent = now;
            sendFocusToken("editable");
        }
    }

    if (focusedRef) CFRelease(focusedRef);
}

static void scheduleCheckTextFocus(void) {
    if (atomic_exchange(&axCheckQueued, 1) != 0) return;
    dispatch_async(axQueue, ^{
        @autoreleasepool {
            atomic_store(&axCheckQueued, 0);
            checkTextFocusOnAXQueue();
        }
    });
}

static void promptAccessibilityOnce(void) {
    if (AXIsProcessTrusted()) return;
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    if ([defaults boolForKey:@"HengeAXPromptedOnce"]) return;
    [defaults setBool:YES forKey:@"HengeAXPromptedOnce"];
    [defaults synchronize];
    NSDictionary *opts = @{ (__bridge id)kAXTrustedCheckOptionPrompt : @YES };
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
}

static void detachFocusObserver(void) {
    if (focusObserver) {
        CFRunLoopRemoveSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(focusObserver), kCFRunLoopCommonModes);
        CFRelease(focusObserver);
        focusObserver = NULL;
        focusObserverPid = 0;
    }
}

static void onFocusChanged(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *refcon) {
    (void)observer;
    (void)element;
    (void)notification;
    (void)refcon;
    scheduleCheckTextFocus();
}

static void attachFocusObserverForFrontApp(void) {
    if (!AXIsProcessTrusted()) {
        detachFocusObserver();
        return;
    }
    NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
    pid_t pid = front ? front.processIdentifier : 0;
    if (pid <= 0 || pid == focusObserverPid) return;
    detachFocusObserver();
    AXObserverRef obs = NULL;
    if (AXObserverCreate(pid, onFocusChanged, &obs) != kAXErrorSuccess || !obs) return;
    AXUIElementRef appElem = AXUIElementCreateApplication(pid);
    AXUIElementSetMessagingTimeout(appElem, 0.5f);
    AXError err = AXObserverAddNotification(obs, appElem, kAXFocusedUIElementChangedNotification, NULL);
    CFRelease(appElem);
    if (err != kAXErrorSuccess && err != kAXErrorNotificationAlreadyRegistered) {
        CFRelease(obs);
        return;
    }
    focusObserver = obs;
    focusObserverPid = pid;
    CFRunLoopAddSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(obs), kCFRunLoopCommonModes);
}

// ---- Individual guest window catalog, demand-driven capture, and safe command execution ----

static dispatch_queue_t windowCatalogQueue;
static dispatch_queue_t windowCaptureQueue;
static dispatch_queue_t windowCommandQueue;
static id windowStateLock;
/* Protected by windowStateLock. */
static NSArray<NSNumber *> *watchedWindowIDs;
static uint32_t watchTargetFPS;
static uint32_t watchCaptureScale = 1;
static NSDictionary<NSNumber *, NSDictionary *> *cachedWindowMeta;
/* Accessed exclusively on windowCaptureQueue. */
static NSMutableDictionary<NSNumber *, NSNumber *> *lastFrameHashes;
static uint64_t frameSeqCounter;

static BOOL isValidBundleIdentifier(NSString *bundle) {
    if (!bundle || bundle.length == 0 || bundle.length > 128) return NO;
    const char *s = bundle.UTF8String;
    if (!s || !*s) return NO;
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        BOOL ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                  ch == '.' || ch == '_' || ch == '-';
        if (!ok) return NO;
        if (ch == '.' && i + 1 < n && s[i + 1] == '.') return NO;
    }
    return YES;
}

static BOOL isValidSharedAppName(NSString *name) {
    if (![name isKindOfClass:NSString.class]) return NO;
    NSData *utf8 = [name dataUsingEncoding:NSUTF8StringEncoding];
    if (!utf8 || utf8.length < 5 || utf8.length > 128) return NO;
    const unsigned char *s = utf8.bytes;
    size_t n = utf8.length;
    if (s[0] == '.') return NO;
    if (memcmp(s + n - 4, ".app", 4) != 0) return NO;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = s[i];
        if (ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\') return NO;
        if (ch == '.' && i + 1 < n && s[i + 1] == '.') return NO;
    }
    NSArray<NSString *> *parts = name.pathComponents;
    return parts.count == 1 && [name.lastPathComponent isEqualToString:name];
}

static BOOL relativeLinkTargetConfined(const char *target, size_t targetLen, int parentDepth, BOOL *outHasDotDot) {
    if (!target || targetLen == 0 || target[0] == '/') return NO;
    if (memchr(target, 0, targetLen) || memchr(target, '\\', targetLen)) return NO;
    int depth = parentDepth;
    BOOL hasDotDot = NO;
    size_t i = 0;
    while (i < targetLen) {
        while (i < targetLen && target[i] == '/') i++;
        if (i >= targetLen) break;
        size_t start = i;
        while (i < targetLen && target[i] != '/') i++;
        size_t segLen = i - start;
        if (segLen == 1 && target[start] == '.') {
            continue;
        }
        if (segLen == 2 && target[start] == '.' && target[start + 1] == '.') {
            hasDotDot = YES;
            if (depth == 0) return NO;
            depth--;
        } else {
            depth++;
        }
    }
    if (outHasDotDot) *outHasDotDot = hasDotDot;
    return YES;
}

static BOOL checkBundleSymlinksDir(NSFileManager *fm, const char *rootReal, size_t rootLen, NSString *dirPath, int depth) {
    if (depth > 64) return NO;
    NSError *err = nil;
    NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:dirPath error:&err];
    if (!items || err) return NO;
    for (NSString *entry in items) {
        if ([entry isEqualToString:@"."] || [entry isEqualToString:@".."]) continue;
        NSString *fullPath = [dirPath stringByAppendingPathComponent:entry];
        const char *fsPath = fullPath.fileSystemRepresentation;
        if (!fsPath) return NO;
        struct stat st;
        if (lstat(fsPath, &st) != 0) return NO;
        if (S_ISLNK(st.st_mode)) {
            char linkBuf[PATH_MAX + 1];
            ssize_t r = readlink(fsPath, linkBuf, sizeof linkBuf - 1);
            if (r <= 0 || r >= (ssize_t)(sizeof linkBuf - 1)) return NO;
            linkBuf[r] = '\0';
            BOOL hasDotDot = NO;
            if (!relativeLinkTargetConfined(linkBuf, (size_t)r, depth, &hasDotDot)) return NO;
            char targetReal[PATH_MAX];
            if (realpath(fsPath, targetReal) != NULL) {
                BOOL inside = (strcmp(targetReal, rootReal) == 0) ||
                              (strncmp(targetReal, rootReal, rootLen) == 0 && targetReal[rootLen] == '/');
                if (!inside) return NO;
            } else if (errno != ENOENT || hasDotDot) {
                return NO;
            }
        } else if (S_ISDIR(st.st_mode)) {
            if (!checkBundleSymlinksDir(fm, rootReal, rootLen, fullPath, depth + 1)) return NO;
        }
    }
    return YES;
}

static BOOL bundleSymlinksConfined(NSString *bundlePath) {
    const char *fsPath = bundlePath.fileSystemRepresentation;
    if (!fsPath) return NO;
    struct stat st;
    if (lstat(fsPath, &st) != 0 || !S_ISDIR(st.st_mode)) return NO;
    char rootReal[PATH_MAX];
    if (!realpath(fsPath, rootReal)) return NO;
    NSString *rootPath = [NSFileManager.defaultManager stringWithFileSystemRepresentation:rootReal length:strlen(rootReal)];
    if (!rootPath) return NO;
    return checkBundleSymlinksDir(NSFileManager.defaultManager, rootReal, strlen(rootReal), rootPath, 0);
}

static dispatch_queue_t appSyncQueue;
static NSString *const kMadOSAppsSubdir = @"Applications/MadOS";
static NSString *const kMadOSSyncStateFile = @".mados-sync-state.json";

static BOOL isValidSafeRelativePath(NSString *rel) {
    if (![rel isKindOfClass:NSString.class] || rel.length == 0 || rel.length > 512) return NO;
    if ([rel hasPrefix:@"/"] || [rel hasSuffix:@"/"]) return NO;
    if ([rel rangeOfString:@"\\"].location != NSNotFound) return NO;
    for (NSUInteger i = 0; i < rel.length; i++) {
        unichar ch = [rel characterAtIndex:i];
        if (ch < 0x20 || ch == 0x7f) return NO;
    }
    NSArray<NSString *> *parts = [rel componentsSeparatedByString:@"/"];
    for (NSString *part in parts) {
        if (part.length == 0 || [part isEqualToString:@"."] || [part isEqualToString:@".."]) return NO;
    }
    return YES;
}

static NSString *percentEncodeURLPath(NSString *rel) {
    static NSCharacterSet *allowed;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        NSMutableCharacterSet *cs = [NSMutableCharacterSet alphanumericCharacterSet];
        [cs addCharactersInString:@"-._~/"];
        allowed = [cs copy];
    });
    return [rel stringByAddingPercentEncodingWithAllowedCharacters:allowed];
}

static NSString *madosAppsDir(void) {
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:kMadOSAppsSubdir];
    NSFileManager *fm = NSFileManager.defaultManager;
    [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
    struct stat st;
    if (lstat(dir.fileSystemRepresentation, &st) != 0 || !S_ISDIR(st.st_mode)) return nil;
    return dir;
}

static BOOL downloadFileToPath(NSString *urlPath, NSString *dstPath, mode_t mode, int timeoutSec) {
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) return NO;
    struct timeval tv = {.tv_sec = timeoutSec};
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int on = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(80)};
    inet_pton(AF_INET, HOST, &addr.sin_addr);
    if (connect(sockfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(sockfd);
        return NO;
    }
    NSString *req = [NSString stringWithFormat:@"GET %@ HTTP/1.1\r\nHost: " HOST "\r\nConnection: close\r\n\r\n", urlPath];
    const char *reqBytes = req.UTF8String;
    if (!reqBytes || send_all(sockfd, reqBytes, strlen(reqBytes)) != 0) {
        close(sockfd);
        return NO;
    }

    int outfd = -1;
    BOOL headerDone = NO;
    BOOL ok = NO;
    long long expected = -1;
    long long written = 0;
    NSMutableData *hdrBuf = [NSMutableData data];
    uint8_t buf[32768];

    for (;;) {
        ssize_t got = recv(sockfd, buf, sizeof buf, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { ok = NO; break; }
        if (got == 0) {
            ok = headerDone && (expected < 0 || written == expected);
            break;
        }
        if (!headerDone) {
            [hdrBuf appendBytes:buf length:(NSUInteger)got];
            if (hdrBuf.length > 32768) { ok = NO; break; }
            NSData *sep = [NSData dataWithBytes:"\r\n\r\n" length:4];
            NSRange found = [hdrBuf rangeOfData:sep options:0 range:NSMakeRange(0, hdrBuf.length)];
            if (found.location == NSNotFound) continue;
            NSString *headers = [[NSString alloc] initWithData:[hdrBuf subdataWithRange:NSMakeRange(0, found.location)]
                                                      encoding:NSUTF8StringEncoding];
            int status = 0;
            if (!headers || sscanf(headers.UTF8String, "HTTP/1.1 %d", &status) != 1 || status != 200) {
                ok = NO;
                break;
            }
            for (NSString *line in [headers componentsSeparatedByString:@"\r\n"]) {
                if ([[line lowercaseString] hasPrefix:@"content-length:"]) {
                    NSString *val = [[line substringFromIndex:15] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
                    expected = val.longLongValue;
                }
            }
            outfd = open(dstPath.fileSystemRepresentation, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                         (mode & 0111) ? 0755 : 0644);
            if (outfd < 0) { ok = NO; break; }
            headerDone = YES;
            NSUInteger bodyOff = NSMaxRange(found);
            if (bodyOff < hdrBuf.length) {
                const uint8_t *tail = (const uint8_t *)hdrBuf.bytes + bodyOff;
                size_t tailLen = hdrBuf.length - bodyOff;
                size_t pos = 0;
                while (pos < tailLen) {
                    ssize_t w = write(outfd, tail + pos, tailLen - pos);
                    if (w < 0 && errno == EINTR) continue;
                    if (w <= 0) { ok = NO; goto done; }
                    pos += (size_t)w;
                    written += w;
                }
            }
            hdrBuf = nil;
        } else {
            size_t pos = 0;
            while (pos < (size_t)got) {
                ssize_t w = write(outfd, buf + pos, (size_t)got - pos);
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) { ok = NO; goto done; }
                pos += (size_t)w;
                written += w;
            }
        }
    }
done:
    if (outfd >= 0) close(outfd);
    close(sockfd);
    if (!ok && outfd >= 0) unlink(dstPath.fileSystemRepresentation);
    return ok;
}

static NSMutableDictionary<NSString *, NSString *> *loadSyncState(NSString *appsDir) {
    NSString *statePath = [appsDir stringByAppendingPathComponent:kMadOSSyncStateFile];
    NSData *data = [NSData dataWithContentsOfFile:statePath];
    if (!data) return [NSMutableDictionary dictionary];
    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![obj isKindOfClass:NSDictionary.class]) return [NSMutableDictionary dictionary];
    NSMutableDictionary<NSString *, NSString *> *out = [NSMutableDictionary dictionary];
    for (id key in (NSDictionary *)obj) {
        id val = ((NSDictionary *)obj)[key];
        if ([key isKindOfClass:NSString.class] && [val isKindOfClass:NSString.class]) {
            out[key] = val;
        }
    }
    return out;
}

static void saveSyncState(NSString *appsDir, NSDictionary<NSString *, NSString *> *state) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:state options:NSJSONWritingSortedKeys error:NULL];
    if (!data) return;
    NSString *statePath = [appsDir stringByAppendingPathComponent:kMadOSSyncStateFile];
    [data writeToFile:statePath options:NSDataWritingAtomic error:NULL];
}

static BOOL downloadAndStageBundle(NSString *appsDir, NSString *name) {
    NSString *encodedName = percentEncodeURLPath(name);
    if (!encodedName) return NO;
    int status = 0;
    NSData *listData = requestWithTimeout(@"GET", [NSString stringWithFormat:@"/.henge/apps/list/%@", encodedName], nil, &status, NULL, 20);
    if (!listData || status != 200) return NO;
    NSDictionary *listObj = [NSJSONSerialization JSONObjectWithData:listData options:0 error:NULL];
    NSArray *entries = [listObj isKindOfClass:NSDictionary.class] ? listObj[@"entries"] : nil;
    if (![entries isKindOfClass:NSArray.class] || entries.count == 0 || entries.count > 16384) return NO;

    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *stageName = [NSString stringWithFormat:@".stage-%@.app", NSUUID.UUID.UUIDString];
    NSString *stagePath = [appsDir stringByAppendingPathComponent:stageName];
    NSURL *stageURL = [NSURL fileURLWithPath:stagePath isDirectory:YES];
    if (![fm createDirectoryAtPath:stagePath withIntermediateDirectories:NO attributes:@{ NSFilePosixPermissions: @0755 } error:NULL]) {
        return NO;
    }

    BOOL ok = YES;
    // Pass 1: directories
    for (id raw in entries) {
        if (![raw isKindOfClass:NSDictionary.class]) { ok = NO; break; }
        NSDictionary *entry = raw;
        if (![entry[@"type"] isEqualToString:@"dir"]) continue;
        NSString *rel = entry[@"path"];
        if (!isValidSafeRelativePath(rel)) { ok = NO; break; }
        NSString *dst = [stagePath stringByAppendingPathComponent:rel];
        if (![fm createDirectoryAtPath:dst withIntermediateDirectories:YES attributes:@{ NSFilePosixPermissions: @0755 } error:NULL]) {
            ok = NO;
            break;
        }
    }
    // Pass 2: regular files
    if (ok) {
        for (id raw in entries) {
            NSDictionary *entry = raw;
            if (![entry[@"type"] isEqualToString:@"file"]) continue;
            NSString *rel = entry[@"path"];
            if (!isValidSafeRelativePath(rel)) { ok = NO; break; }
            NSString *encRel = percentEncodeURLPath(rel);
            if (!encRel) { ok = NO; break; }
            NSString *dst = [stagePath stringByAppendingPathComponent:rel];
            NSString *parent = dst.stringByDeletingLastPathComponent;
            [fm createDirectoryAtPath:parent withIntermediateDirectories:YES attributes:nil error:NULL];
            mode_t mode = (mode_t)([entry[@"mode"] unsignedIntValue] & 0777);
            NSString *urlPath = [NSString stringWithFormat:@"/.henge/apps/file/%@/%@", encodedName, encRel];
            if (!downloadFileToPath(urlPath, dst, mode, 60)) {
                ok = NO;
                break;
            }
        }
    }
    // Pass 3: confined relative symlinks
    if (ok) {
        for (id raw in entries) {
            NSDictionary *entry = raw;
            if (![entry[@"type"] isEqualToString:@"symlink"]) continue;
            NSString *rel = entry[@"path"];
            NSString *target = entry[@"target"];
            if (!isValidSafeRelativePath(rel) || ![target isKindOfClass:NSString.class]) { ok = NO; break; }
            NSArray<NSString *> *parts = [rel componentsSeparatedByString:@"/"];
            int parentDepth = (int)parts.count - 1;
            const char *tUtf8 = target.UTF8String;
            if (!tUtf8 || !relativeLinkTargetConfined(tUtf8, strlen(tUtf8), parentDepth, NULL)) { ok = NO; break; }
            NSString *dst = [stagePath stringByAppendingPathComponent:rel];
            NSString *parent = dst.stringByDeletingLastPathComponent;
            [fm createDirectoryAtPath:parent withIntermediateDirectories:YES attributes:nil error:NULL];
            if (symlink(tUtf8, dst.fileSystemRepresentation) != 0) {
                ok = NO;
                break;
            }
        }
    }

    if (!ok || !bundleSymlinksConfined(stagePath)) {
        [fm removeItemAtURL:stageURL error:NULL];
        return NO;
    }

    NSString *dstPath = [appsDir stringByAppendingPathComponent:name];
    NSURL *dstURL = [NSURL fileURLWithPath:dstPath isDirectory:YES];
    struct stat dstSt;
    BOOL dstExists = (lstat(dstPath.fileSystemRepresentation, &dstSt) == 0);
    if (dstExists && !S_ISDIR(dstSt.st_mode)) {
        [fm removeItemAtURL:stageURL error:NULL];
        return NO;
    }
    BOOL swapped = NO;
    if (dstExists) {
        swapped = [fm replaceItemAtURL:dstURL withItemAtURL:stageURL backupItemName:nil options:0 resultingItemURL:NULL error:NULL];
    } else {
        swapped = [fm moveItemAtURL:stageURL toURL:dstURL error:NULL];
    }
    if (!swapped) {
        [fm removeItemAtURL:stageURL error:NULL];
        return NO;
    }
    return YES;
}

/* Returns HTTP status of /.henge/apps/manifest (200 on sync check, 404 if host lacks endpoint, 0 on network error). */
static int syncHostApps(NSString *onlyAppName) {
    if (onlyAppName && !isValidSharedAppName(onlyAppName)) return 400;
    NSString *appsDir = madosAppsDir();
    if (!appsDir) return 0;

    int status = 0;
    NSData *manifestData = requestWithTimeout(@"GET", @"/.henge/apps/manifest", nil, &status, NULL, 10);
    if (!manifestData || status != 200) return status;

    NSDictionary *manifest = [NSJSONSerialization JSONObjectWithData:manifestData options:0 error:NULL];
    NSArray *apps = [manifest isKindOfClass:NSDictionary.class] ? manifest[@"apps"] : nil;
    if (![apps isKindOfClass:NSArray.class]) return 200;

    NSMutableDictionary<NSString *, NSString *> *state = loadSyncState(appsDir);
    BOOL dirty = NO;
    for (id raw in apps) {
        if (![raw isKindOfClass:NSDictionary.class]) continue;
        NSDictionary *item = raw;
        NSString *name = item[@"name"];
        NSString *fp = item[@"fingerprint"];
        if (!isValidSharedAppName(name) || ![fp isKindOfClass:NSString.class] || fp.length == 0) continue;
        if (onlyAppName && ![name isEqualToString:onlyAppName]) continue;

        NSString *dstPath = [appsDir stringByAppendingPathComponent:name];
        struct stat st;
        BOOL exists = (lstat(dstPath.fileSystemRepresentation, &st) == 0 && S_ISDIR(st.st_mode));
        if (exists && [state[name] isEqualToString:fp] && bundleSymlinksConfined(dstPath)) {
            continue;
        }
        if (downloadAndStageBundle(appsDir, name)) {
            state[name] = fp;
            dirty = YES;
        }
    }
    if (dirty) saveSyncState(appsDir, state);
    return 200;
}

static void legacyCopySharedAppToLocal(NSString *name, NSString *appsDir) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *homeMount = [NSHomeDirectory() stringByAppendingPathComponent:@"Henge/Mac Apps"];
    NSString *srcPath = nil;
    struct stat srcRootSt, srcSt;
    for (NSString *candidateRoot in @[ homeMount, @"/Volumes/Henge/Mac Apps" ]) {
        NSString *candidatePath = [candidateRoot stringByAppendingPathComponent:name];
        if (lstat(candidateRoot.fileSystemRepresentation, &srcRootSt) == 0 && S_ISDIR(srcRootSt.st_mode) &&
            lstat(candidatePath.fileSystemRepresentation, &srcSt) == 0 && S_ISDIR(srcSt.st_mode)) {
            srcPath = candidatePath;
            break;
        }
    }
    if (!srcPath) return;
    NSDictionary *srcAttrs = [fm attributesOfItemAtPath:srcPath error:NULL];
    if (!srcAttrs || ![srcAttrs.fileType isEqualToString:NSFileTypeDirectory]) return;

    NSString *dstPath = [appsDir stringByAppendingPathComponent:name];
    struct stat dstSt;
    errno = 0;
    BOOL dstExists = (lstat(dstPath.fileSystemRepresentation, &dstSt) == 0);
    if (dstExists && !S_ISDIR(dstSt.st_mode)) return;
    if (!dstExists && errno != ENOENT) return;

    BOOL needsCopy = YES;
    if (dstExists) {
        NSDictionary *dstAttrs = [fm attributesOfItemAtPath:dstPath error:NULL];
        NSDate *srcDate = srcAttrs[NSFileModificationDate];
        NSDate *dstDate = dstAttrs[NSFileModificationDate];
        if (srcDate && dstDate && [srcDate compare:dstDate] != NSOrderedDescending) needsCopy = NO;
    }
    if (!needsCopy) return;

    NSURL *dstURL = [NSURL fileURLWithPath:dstPath isDirectory:YES];
    NSString *stageName = [NSString stringWithFormat:@".stage-%@.app", NSUUID.UUID.UUIDString];
    NSString *stagePath = [appsDir stringByAppendingPathComponent:stageName];
    NSURL *stageURL = [NSURL fileURLWithPath:stagePath isDirectory:YES];
    if (![fm copyItemAtURL:[NSURL fileURLWithPath:srcPath isDirectory:YES] toURL:stageURL error:NULL] ||
        !bundleSymlinksConfined(stagePath)) {
        [fm removeItemAtURL:stageURL error:NULL];
        return;
    }
    BOOL swapped = dstExists
                       ? [fm replaceItemAtURL:dstURL withItemAtURL:stageURL backupItemName:nil options:0 resultingItemURL:NULL error:NULL]
                       : [fm moveItemAtURL:stageURL toURL:dstURL error:NULL];
    if (!swapped) [fm removeItemAtURL:stageURL error:NULL];
}

static void openSharedApp(NSString *name) {
    if (!isValidSharedAppName(name)) return;
    NSString *appsDir = madosAppsDir();
    if (!appsDir) return;

    __block int syncStatus = 0;
    dispatch_sync(appSyncQueue, ^{
        syncStatus = syncHostApps(name);
        if (syncStatus == 404) {
            legacyCopySharedAppToLocal(name, appsDir);
        }
    });

    NSString *dstPath = [appsDir stringByAppendingPathComponent:name];
    struct stat dstSt;
    if (lstat(dstPath.fileSystemRepresentation, &dstSt) != 0 || !S_ISDIR(dstSt.st_mode)) return;
    if (!bundleSymlinksConfined(dstPath)) return;

    NSURL *dstURL = [NSURL fileURLWithPath:dstPath isDirectory:YES];
    NSWorkspaceOpenConfiguration *cfg = [NSWorkspaceOpenConfiguration configuration];
    cfg.activates = YES;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:dstURL
                                        configuration:cfg
                                    completionHandler:^(NSRunningApplication *app, NSError *openErr) {
                                        (void)app;
                                        (void)openErr;
                                    }];
}

static uint64_t fnv1aHash(const uint8_t *bytes, size_t len) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

static BOOL shouldSkipOwnerName(NSString *owner) {
    if (!owner || owner.length == 0) return YES;
    static NSSet<NSString *> *skipped;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        skipped = [NSSet setWithObjects:@"Window Server", @"Dock", @"Control Center", @"Notification Center",
                                        @"Spotlight", @"SystemUIServer", @"screencaptureui", nil];
    });
    return [skipped containsObject:owner];
}

static NSString *safeJSONString(id obj, NSUInteger maxLen) {
    if (![obj isKindOfClass:NSString.class]) return @"";
    NSString *s = (NSString *)obj;
    if (s.length > maxLen) s = [s substringToIndex:maxLen];
    return s;
}

static NSArray<NSDictionary *> *collectWindowsAndUpdateCache(void) {
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (!list) return @[];
    NSArray *raw = (__bridge_transfer NSArray *)list;
    NSMutableArray<NSDictionary *> *windows = [NSMutableArray array];
    NSMutableDictionary<NSNumber *, NSDictionary *> *meta = [NSMutableDictionary dictionary];

    for (NSDictionary *entry in raw) {
        if (windows.count >= 32) break;
        NSNumber *layer = entry[(__bridge id)kCGWindowLayer];
        if (!layer || layer.intValue != 0) continue;
        NSString *owner = safeJSONString(entry[(__bridge id)kCGWindowOwnerName], 80);
        if (shouldSkipOwnerName(owner)) continue;
        NSDictionary *boundsDict = entry[(__bridge id)kCGWindowBounds];
        CGRect bounds = CGRectZero;
        if (!boundsDict || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)boundsDict, &bounds)) continue;
        if (bounds.size.width < 60.0 || bounds.size.height < 40.0) continue;
        NSNumber *widNum = entry[(__bridge id)kCGWindowNumber];
        NSNumber *pidNum = entry[(__bridge id)kCGWindowOwnerPID];
        if (!widNum || widNum.unsignedIntValue == 0 || !pidNum || pidNum.intValue <= 0) continue;

        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:(pid_t)pidNum.intValue];
        NSString *bundle = safeJSONString(app.bundleIdentifier, 128);
        NSString *title = safeJSONString(entry[(__bridge id)kCGWindowName], 120);
        NSDictionary *item = @{
            @"id" : widNum,
            @"pid" : pidNum,
            @"app" : owner,
            @"bundle" : bundle,
            @"title" : title,
            @"x" : @(floor(bounds.origin.x)),
            @"y" : @(floor(bounds.origin.y)),
            @"w" : @(floor(bounds.size.width)),
            @"h" : @(floor(bounds.size.height)),
        };
        [windows addObject:item];
        meta[widNum] = item;
    }

    @synchronized (windowStateLock) {
        cachedWindowMeta = meta;
    }
    return windows;
}

static NSArray<NSDictionary *> *collectInstalledApps(void) {
    NSMutableDictionary<NSString *, NSDictionary *> *byBundle = [NSMutableDictionary dictionary];
    NSMutableSet<NSString *> *runningBundles = [NSMutableSet set];
    for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications) {
        if (app.activationPolicy != NSApplicationActivationPolicyRegular) continue;
        NSString *bundle = app.bundleIdentifier;
        if (!isValidBundleIdentifier(bundle)) continue;
        [runningBundles addObject:bundle];
        NSString *name = safeJSONString(app.localizedName, 80);
        if (name.length == 0) name = bundle;
        byBundle[bundle] = @{ @"bundle" : bundle, @"name" : name, @"running" : @YES };
    }

    NSFileManager *fm = NSFileManager.defaultManager;
    NSArray<NSString *> *dirs = @[
        @"/Applications",
        [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"],
        [NSHomeDirectory() stringByAppendingPathComponent:kMadOSAppsSubdir],
    ];
    for (NSString *dir in dirs) {
        if (byBundle.count >= 64) break;
        NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:dir error:NULL];
        for (NSString *name in items) {
            if (byBundle.count >= 64) break;
            if (![name.pathExtension.lowercaseString isEqualToString:@"app"]) continue;
            NSString *plistPath = [[dir stringByAppendingPathComponent:name] stringByAppendingPathComponent:@"Contents/Info.plist"];
            NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:plistPath];
            if (![info isKindOfClass:NSDictionary.class]) continue;
            NSString *bundle = info[@"CFBundleIdentifier"];
            if (!isValidBundleIdentifier(bundle)) continue;
            if (byBundle[bundle]) continue;
            NSString *display = safeJSONString(info[@"CFBundleDisplayName"], 80);
            if (display.length == 0) display = safeJSONString(info[@"CFBundleName"], 80);
            if (display.length == 0) display = safeJSONString(name.stringByDeletingPathExtension, 80);
            byBundle[bundle] = @{
                @"bundle" : bundle,
                @"name" : display,
                @"running" : @([runningBundles containsObject:bundle]),
            };
        }
    }

    NSArray<NSDictionary *> *sorted = [byBundle.allValues sortedArrayUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        return [a[@"name"] localizedCaseInsensitiveCompare:b[@"name"]];
    }];
    if (sorted.count > 64) sorted = [sorted subarrayWithRange:NSMakeRange(0, 64)];
    return sorted;
}

static void publishWindowCatalogOnce(void) {
    NSArray<NSDictionary *> *windows = collectWindowsAndUpdateCache();
    NSArray<NSDictionary *> *apps = collectInstalledApps();
    NSDictionary *payloadObj = @{
        @"screenRecording" : @(CGPreflightScreenCaptureAccess() ? YES : NO),
        @"accessibility" : @(AXIsProcessTrusted() ? YES : NO),
        @"windows" : windows,
        @"apps" : apps,
    };
    NSError *err = nil;
    NSData *json = [NSJSONSerialization dataWithJSONObject:payloadObj options:0 error:&err];
    if (!json || json.length == 0 || json.length > 60u * 1024u) return;
    int status = 0;
    requestWithTimeout(@"PUT", @"/.henge/windows/catalog", json, &status, NULL, 5);
}

static void runWindowCatalogLoop(void) {
    for (;;) {
        @autoreleasepool {
            publishWindowCatalogOnce();
        }
        BOOL activeWatch = NO;
        @synchronized (windowStateLock) {
            activeWatch = watchedWindowIDs.count > 0 && watchTargetFPS > 0;
        }
        usleep(activeWatch ? 1500000u : 5000000u);
    }
}

@interface HengeShotBox : NSObject
@property (nonatomic, strong) NSLock *lock;
@property (nonatomic, assign) CGImageRef image;
@property (nonatomic, assign) BOOL completed;
@property (nonatomic, assign) BOOL timedOut;
@end

@implementation HengeShotBox
- (instancetype)init {
    self = [super init];
    if (self) _lock = [NSLock new];
    return self;
}
- (void)dealloc {
    if (_image) {
        CGImageRelease(_image);
        _image = NULL;
    }
}
@end

typedef CGImageRef (*HengeCGWindowListCreateImageFn)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);

/* ScreenCaptureKit window lists are expensive; reuse for a short TTL across watched windows. */
static SCShareableContent *henge_shareable_cache;
static CFAbsoluteTime henge_shareable_cache_at;
static const CFTimeInterval kShareableCacheTTL = 2.0;

static SCWindow *henge_sc_window(CGWindowID wid) API_AVAILABLE(macos(14.0)) {
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!henge_shareable_cache || now - henge_shareable_cache_at > kShareableCacheTTL) {
        __block SCShareableContent *fresh = nil;
        dispatch_semaphore_t listSem = dispatch_semaphore_create(0);
        [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                                   onScreenWindowsOnly:YES
                                                     completionHandler:^(SCShareableContent *content, NSError *error) {
                                                         if (!error && content) fresh = content;
                                                         dispatch_semaphore_signal(listSem);
                                                     }];
        long listWait = dispatch_semaphore_wait(listSem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)));
        if (listWait == 0 && fresh) {
            henge_shareable_cache = fresh;
            henge_shareable_cache_at = now;
        }
    }
    for (SCWindow *w in henge_shareable_cache.windows) {
        if (w.windowID == wid) return w;
    }
    return nil;
}

static CGImageRef captureWindowImage(CGWindowID wid, uint32_t scale) CF_RETURNS_RETAINED {
    if (wid == 0) return NULL;
    if (scale < 1) scale = 1;
    if (scale > 2) scale = 2;

    if (@available(macOS 14.0, *)) {
        if (NSClassFromString(@"SCScreenshotManager") && NSClassFromString(@"SCShareableContent")) {
            SCWindow *target = henge_sc_window(wid);
            if (target && target.frame.size.width >= 1.0 && target.frame.size.height >= 1.0) {
                SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:target];
                SCStreamConfiguration *cfg = [[SCStreamConfiguration alloc] init];
                size_t pw = (size_t)llround(target.frame.size.width * (double)scale);
                size_t ph = (size_t)llround(target.frame.size.height * (double)scale);
                if (pw < 1) pw = 1;
                if (pw > 4096) pw = 4096;
                if (ph < 1) ph = 1;
                if (ph > 4096) ph = 4096;
                cfg.width = pw;
                cfg.height = ph;
                cfg.showsCursor = NO;
                cfg.ignoreShadowsSingleWindow = YES;
                HengeShotBox *box = [HengeShotBox new];
                dispatch_semaphore_t shotSem = dispatch_semaphore_create(0);
                [SCScreenshotManager captureImageWithFilter:filter
                                              configuration:cfg
                                          completionHandler:^(CGImageRef image, NSError *error) {
                                              (void)error;
                                              [box.lock lock];
                                              if (!box.timedOut && !box.completed) {
                                                  box.completed = YES;
                                                  if (image) box.image = CGImageRetain(image);
                                              }
                                              [box.lock unlock];
                                              dispatch_semaphore_signal(shotSem);
                                          }];
                long shotWait = dispatch_semaphore_wait(shotSem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)));
                CGImageRef result = NULL;
                [box.lock lock];
                if (shotWait == 0 && box.completed) {
                    result = box.image;
                    box.image = NULL;
                } else {
                    box.timedOut = YES;
                }
                [box.lock unlock];
                return result;
            }
        }
    }

    // Fallback for macOS 12-13 only: resolved via dlsym so macOS 15+ SDK builds stay clean.
    static HengeCGWindowListCreateImageFn legacyCreateImage;
    static dispatch_once_t symOnce;
    dispatch_once(&symOnce, ^{
        legacyCreateImage = (HengeCGWindowListCreateImageFn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    });
    if (!legacyCreateImage) return NULL;
    return legacyCreateImage(CGRectNull, kCGWindowListOptionIncludingWindow, wid,
                             kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
}

static NSData *encodeJPEG(CGImageRef image, CGFloat quality) {
    if (!image) return nil;
    NSMutableData *out = [NSMutableData data];
    CGImageDestinationRef dest = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)out, CFSTR("public.jpeg"), 1, NULL);
    if (!dest) return nil;
    NSDictionary *props = @{ (__bridge id)kCGImageDestinationLossyCompressionQuality : @(quality) };
    CGImageDestinationAddImage(dest, image, (__bridge CFDictionaryRef)props);
    BOOL ok = CGImageDestinationFinalize(dest);
    CFRelease(dest);
    return ok && out.length > 0 ? out : nil;
}

static void runWindowCaptureLoop(void) {
    lastFrameHashes = [NSMutableDictionary dictionary];
    for (;;) {
        NSArray<NSNumber *> *ids = nil;
        uint32_t fps = 0;
        uint32_t scale = 1;
        @synchronized (windowStateLock) {
            ids = watchedWindowIDs;
            fps = watchTargetFPS;
            scale = watchCaptureScale;
        }
        if (ids.count == 0 || fps == 0 || !CGPreflightScreenCaptureAccess()) {
            [lastFrameHashes removeAllObjects];
            usleep(250000u);
            continue;
        }
        if (fps > 30) fps = 30;
        NSSet<NSNumber *> *activeSet = [NSSet setWithArray:ids];
        for (NSNumber *existing in [lastFrameHashes allKeys]) {
            if (![activeSet containsObject:existing]) [lastFrameHashes removeObjectForKey:existing];
        }
        CFAbsoluteTime loopStart = CFAbsoluteTimeGetCurrent();
        for (NSNumber *widNum in ids) {
            @autoreleasepool {
                CGWindowID wid = (CGWindowID)widNum.unsignedIntValue;
                if (wid == 0) continue;
                CGImageRef img = captureWindowImage(wid, scale);
                if (!img) continue;
                size_t w = CGImageGetWidth(img);
                size_t h = CGImageGetHeight(img);
                NSData *jpeg = encodeJPEG(img, 0.78);
                CGImageRelease(img);
                if (!jpeg || jpeg.length == 0 || jpeg.length > 2u * 1024u * 1024u || w == 0 || h == 0) continue;
                uint64_t hash = fnv1aHash((const uint8_t *)jpeg.bytes, jpeg.length);
                NSNumber *prev = lastFrameHashes[widNum];
                if (prev && prev.unsignedLongLongValue == hash) continue;
                lastFrameHashes[widNum] = @(hash);
                uint64_t seq = ++frameSeqCounter;
                NSString *path = [NSString stringWithFormat:@"/.henge/windows/frame?id=%u&w=%zu&h=%zu&seq=%llu",
                                                            wid, w, h, (unsigned long long)seq];
                int status = 0;
                requestWithTimeout(@"PUT", path, jpeg, &status, NULL, 3);
            }
        }
        double targetPeriod = 1.0 / (double)fps;
        double elapsed = CFAbsoluteTimeGetCurrent() - loopStart;
        if (elapsed < targetPeriod) {
            useconds_t sleepUs = (useconds_t)((targetPeriod - elapsed) * 1000000.0);
            if (sleepUs > 0) usleep(sleepUs);
        }
    }
}

static NSDictionary *windowMetaForID(CGWindowID wid) {
    NSNumber *key = @(wid);
    NSDictionary *meta = nil;
    @synchronized (windowStateLock) {
        meta = cachedWindowMeta[key];
    }
    if (meta) return meta;
    collectWindowsAndUpdateCache();
    @synchronized (windowStateLock) {
        return cachedWindowMeta[key];
    }
}

static AXUIElementRef findAXWindow(pid_t pid, NSDictionary *meta) CF_RETURNS_RETAINED {
    if (pid <= 0 || !AXIsProcessTrusted()) return NULL;
    AXUIElementRef appElem = AXUIElementCreateApplication(pid);
    AXUIElementSetMessagingTimeout(appElem, 0.5f);
    CFTypeRef winsRef = NULL;
    AXError err = AXUIElementCopyAttributeValue(appElem, kAXWindowsAttribute, &winsRef);
    CFRelease(appElem);
    if (err != kAXErrorSuccess || !winsRef || CFGetTypeID(winsRef) != CFArrayGetTypeID()) {
        if (winsRef) CFRelease(winsRef);
        return NULL;
    }
    NSArray *wins = (__bridge_transfer NSArray *)winsRef;
    NSString *wantTitle = meta[@"title"];
    double wantX = [meta[@"x"] doubleValue], wantY = [meta[@"y"] doubleValue];
    double wantW = [meta[@"w"] doubleValue], wantH = [meta[@"h"] doubleValue];
    AXUIElementRef fallback = NULL;
    for (id obj in wins) {
        AXUIElementRef w = (__bridge AXUIElementRef)obj;
        if (!fallback) fallback = w;
        CFTypeRef titleRef = NULL;
        if (wantTitle.length > 0 && AXUIElementCopyAttributeValue(w, kAXTitleAttribute, &titleRef) == kAXErrorSuccess && titleRef) {
            BOOL match = CFGetTypeID(titleRef) == CFStringGetTypeID() && [(__bridge NSString *)titleRef isEqualToString:wantTitle];
            CFRelease(titleRef);
            if (match) return (AXUIElementRef)CFRetain(w);
        } else if (titleRef) {
            CFRelease(titleRef);
        }
        CFTypeRef posRef = NULL, sizeRef = NULL;
        CGPoint pos = CGPointZero;
        CGSize sz = CGSizeZero;
        BOOL gotPos = AXUIElementCopyAttributeValue(w, kAXPositionAttribute, &posRef) == kAXErrorSuccess && posRef &&
                      AXValueGetValue((AXValueRef)posRef, kAXValueCGPointType, &pos);
        BOOL gotSize = AXUIElementCopyAttributeValue(w, kAXSizeAttribute, &sizeRef) == kAXErrorSuccess && sizeRef &&
                       AXValueGetValue((AXValueRef)sizeRef, kAXValueCGSizeType, &sz);
        if (posRef) CFRelease(posRef);
        if (sizeRef) CFRelease(sizeRef);
        if (gotPos && gotSize && fabs(pos.x - wantX) <= 4.0 && fabs(pos.y - wantY) <= 4.0 &&
            fabs(sz.width - wantW) <= 4.0 && fabs(sz.height - wantH) <= 4.0) {
            return (AXUIElementRef)CFRetain(w);
        }
    }
    return fallback ? (AXUIElementRef)CFRetain(fallback) : NULL;
}

static void executeWindowCommand(NSDictionary *cmd) {
    if (![cmd isKindOfClass:NSDictionary.class]) return;
    NSString *action = cmd[@"action"];
    if (![action isKindOfClass:NSString.class]) return;

    if ([action isEqualToString:@"launch"]) {
        NSString *bundle = cmd[@"bundle"];
        if (!isValidBundleIdentifier(bundle)) return;
        NSURL *appURL = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:bundle];
        if (!appURL) return;
        NSWorkspaceOpenConfiguration *cfg = [NSWorkspaceOpenConfiguration configuration];
        cfg.activates = YES;
        [NSWorkspace.sharedWorkspace openApplicationAtURL:appURL configuration:cfg completionHandler:nil];
        return;
    }

    if ([action isEqualToString:@"open_shared_app"]) {
        openSharedApp(cmd[@"name"]);
        return;
    }

    if ([action isEqualToString:@"sync_apps"]) {
        NSString *name = [cmd[@"name"] isKindOfClass:NSString.class] ? cmd[@"name"] : nil;
        if (name && !isValidSharedAppName(name)) return;
        dispatch_async(appSyncQueue, ^{
            syncHostApps(name);
        });
        return;
    }

    NSNumber *widNum = cmd[@"id"];
    if (![widNum isKindOfClass:NSNumber.class] || widNum.unsignedIntValue == 0) return;
    CGWindowID wid = (CGWindowID)widNum.unsignedIntValue;
    NSDictionary *meta = windowMetaForID(wid);
    if (!meta) return;
    pid_t pid = (pid_t)[meta[@"pid"] intValue];

    if ([action isEqualToString:@"focus"]) {
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (app) {
            if (@available(macOS 14.0, *)) {
                [app activateWithOptions:0];
            } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                [app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
            }
        }
        AXUIElementRef win = findAXWindow(pid, meta);
        if (win) {
            AXUIElementPerformAction(win, kAXRaiseAction);
            CFRelease(win);
        }
        return;
    }

    if ([action isEqualToString:@"resize"]) {
        double w = [cmd[@"w"] doubleValue];
        double h = [cmd[@"h"] doubleValue];
        if (w < 200.0) w = 200.0;
        if (w > 4096.0) w = 4096.0;
        if (h < 200.0) h = 200.0;
        if (h > 4096.0) h = 4096.0;
        AXUIElementRef win = findAXWindow(pid, meta);
        if (win) {
            CGSize sz = CGSizeMake(w, h);
            AXValueRef val = AXValueCreate(kAXValueCGSizeType, &sz);
            if (val) {
                AXUIElementSetAttributeValue(win, kAXSizeAttribute, val);
                CFRelease(val);
            }
            CFRelease(win);
        }
        return;
    }

    if ([action isEqualToString:@"close"]) {
        AXUIElementRef win = findAXWindow(pid, meta);
        if (win) {
            CFTypeRef btnRef = NULL;
            if (AXUIElementCopyAttributeValue(win, kAXCloseButtonAttribute, &btnRef) == kAXErrorSuccess && btnRef) {
                if (CFGetTypeID(btnRef) == AXUIElementGetTypeID()) {
                    AXUIElementPerformAction((AXUIElementRef)btnRef, kAXPressAction);
                }
                CFRelease(btnRef);
            }
            CFRelease(win);
        }
        return;
    }

    double gx = [meta[@"x"] doubleValue] + [cmd[@"x"] doubleValue];
    double gy = [meta[@"y"] doubleValue] + [cmd[@"y"] doubleValue];
    double maxX = [meta[@"x"] doubleValue] + [meta[@"w"] doubleValue];
    double maxY = [meta[@"y"] doubleValue] + [meta[@"h"] doubleValue];
    if (gx < [meta[@"x"] doubleValue]) gx = [meta[@"x"] doubleValue];
    if (gx > maxX) gx = maxX;
    if (gy < [meta[@"y"] doubleValue]) gy = [meta[@"y"] doubleValue];
    if (gy > maxY) gy = maxY;
    CGPoint pt = CGPointMake(gx, gy);

    if ([action isEqualToString:@"mouse"]) {
        NSString *ev = cmd[@"event"];
        int button = [cmd[@"button"] intValue] == 1 ? 1 : 0;
        CGEventType type = kCGEventMouseMoved;
        CGMouseButton cgBtn = button == 1 ? kCGMouseButtonRight : kCGMouseButtonLeft;
        if ([ev isEqualToString:@"down"]) {
            type = button == 1 ? kCGEventRightMouseDown : kCGEventLeftMouseDown;
        } else if ([ev isEqualToString:@"up"]) {
            type = button == 1 ? kCGEventRightMouseUp : kCGEventLeftMouseUp;
        } else if ([ev isEqualToString:@"drag"]) {
            type = button == 1 ? kCGEventRightMouseDragged : kCGEventLeftMouseDragged;
        } else {
            type = kCGEventMouseMoved;
        }
        CGEventRef event = CGEventCreateMouseEvent(NULL, type, pt, cgBtn);
        if (event) {
            CGEventPost(kCGHIDEventTap, event);
            CFRelease(event);
        }
        return;
    }

    if ([action isEqualToString:@"scroll"]) {
        CGEventRef move = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, pt, kCGMouseButtonLeft);
        if (move) {
            CGEventPost(kCGHIDEventTap, move);
            CFRelease(move);
        }
        int32_t dy = (int32_t)[cmd[@"dy"] intValue];
        int32_t dx = (int32_t)[cmd[@"dx"] intValue];
        if (dy < -2000) dy = -2000;
        if (dy > 2000) dy = 2000;
        if (dx < -2000) dx = -2000;
        if (dx > 2000) dx = 2000;
        CGEventRef scroll = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, dy, dx);
        if (scroll) {
            CGEventPost(kCGHIDEventTap, scroll);
            CFRelease(scroll);
        }
        return;
    }

    if ([action isEqualToString:@"key"]) {
        int code = [cmd[@"keycode"] intValue];
        if (code < 0 || code > 127) return;
        BOOL down = [cmd[@"down"] boolValue];
        uint64_t mods = (uint64_t)[cmd[@"modifiers"] unsignedLongLongValue];
        CGEventRef key = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, down ? true : false);
        if (key) {
            CGEventFlags flags = 0;
            if (mods & 1u) flags |= kCGEventFlagMaskShift;
            if (mods & 2u) flags |= kCGEventFlagMaskControl;
            if (mods & 4u) flags |= kCGEventFlagMaskAlternate;
            if (mods & 8u) flags |= kCGEventFlagMaskCommand;
            if (flags) CGEventSetFlags(key, flags);
            CGEventPost(kCGHIDEventTap, key);
            CFRelease(key);
        }
    }
}

static void runWindowCommandLoop(void) {
    for (;;) {
        @autoreleasepool {
            int status = 0;
            NSData *body = requestWithTimeout(@"GET", @"/.henge/windows/commands?wait=15000", nil, &status, NULL, 25);
            if (!body || status != 200) {
                usleep(1000000u);
                continue;
            }
            NSError *err = nil;
            NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:body options:0 error:&err];
            if (![obj isKindOfClass:NSDictionary.class]) continue;

            NSDictionary *watch = obj[@"watch"];
            if ([watch isKindOfClass:NSDictionary.class]) {
                uint32_t fps = (uint32_t)[watch[@"fps"] unsignedIntValue];
                uint32_t scale = (uint32_t)[watch[@"scale"] unsignedIntValue];
                if (fps > 35) fps = 35;
                scale = scale >= 2 ? 2u : 1u;
                NSMutableArray<NSNumber *> *ids = [NSMutableArray array];
                NSArray *rawIDs = watch[@"ids"];
                if ([rawIDs isKindOfClass:NSArray.class]) {
                    for (id item in rawIDs) {
                        if ([item isKindOfClass:NSNumber.class] && ((NSNumber *)item).unsignedIntValue > 0 && ids.count < 8) {
                            [ids addObject:(NSNumber *)item];
                        }
                    }
                }
                @synchronized (windowStateLock) {
                    watchedWindowIDs = ids;
                    watchTargetFPS = fps;
                    watchCaptureScale = scale;
                }
            }

            NSArray *commands = obj[@"commands"];
            if ([commands isKindOfClass:NSArray.class]) {
                for (id cmd in commands) {
                    executeWindowCommand(cmd);
                }
            }
        }
    }
}

static NSInteger lastChange;

// The device's clipboard, as it changes. The server holds each request until there is something new.
static void followDevice(void) {
    unsigned long seq = 0;
    for (BOOL first = YES;; first = NO) {
        int status = 0;
        unsigned long now = seq;
        NSData *body = request(@"GET", [NSString stringWithFormat:@"/.henge/clipboard?since=%lu", first ? ULONG_MAX >> 1 : seq], nil, &status, &now);
        if (!body) {
            sleep(5);
            continue;
        }
        BOOL news = !first && status == 200 && now != seq;
        seq = now; // what the device had before this helper started isn't news
        if (!news) continue;
        NSString *text = [[NSString alloc] initWithData:body encoding:NSUTF8StringEncoding];
        if (!text) continue;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSPasteboard *board = NSPasteboard.generalPasteboard;
            [board clearContents];
            [board setString:text forType:NSPasteboardTypeString];
            lastChange = board.changeCount;
        });
    }
}

// The Mac's clipboard goes to the device, unless the app that copied it marked it as secret.
static void checkClipboard(void) {
    NSPasteboard *board = NSPasteboard.generalPasteboard;
    if (board.changeCount == lastChange) return;
    lastChange = board.changeCount;
    if ([board.types containsObject:@"org.nspasteboard.ConcealedType"]) return;
    NSString *text = [board stringForType:NSPasteboardTypeString];
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    if (!data.length) return;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        int status = 0;
        request(@"PUT", @"/.henge/clipboard", data, &status, NULL);
    });
}

static NSString *mountPoint(void) { return [NSHomeDirectory() stringByAppendingPathComponent:@"Henge"]; }

// The shared folder, at ~/Henge. mount_webdav needs an empty folder it owns, and is a no-op failure if it is mounted.
static void keepMounted(void) {
    NSString *point = mountPoint();
    [NSFileManager.defaultManager createDirectoryAtPath:point withIntermediateDirectories:YES attributes:nil error:NULL];
    struct stat folder, parent;
    if (stat(point.fileSystemRepresentation, &folder) != 0 || stat(NSHomeDirectory().fileSystemRepresentation, &parent) != 0) return;
    if (folder.st_dev != parent.st_dev) return; // already something else's volume: mounted
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:@"/sbin/mount_webdav"];
    task.arguments = @[ @"-S", @"-v", @"Henge", @"http://" HOST "/", point ];
    task.standardOutput = NSFileHandle.fileHandleWithNullDevice;
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
    [task launchAndReturnError:NULL];
}

int main(void) {
    @autoreleasepool {
        lastChange = NSPasteboard.generalPasteboard.changeCount;
        windowStateLock = [NSObject new];
        watchedWindowIDs = @[];
        cachedWindowMeta = @{};
        focusQueue = dispatch_queue_create("com.henge.agent.focus", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(focusQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        axQueue = dispatch_queue_create("com.henge.agent.ax", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(axQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        windowCatalogQueue = dispatch_queue_create("com.henge.agent.window.catalog", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(windowCatalogQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        windowCaptureQueue = dispatch_queue_create("com.henge.agent.window.capture", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(windowCaptureQueue, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
        windowCommandQueue = dispatch_queue_create("com.henge.agent.window.command", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(windowCommandQueue, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
        appSyncQueue = dispatch_queue_create("com.henge.agent.appsync", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(appSyncQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));

        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ followDevice(); });
        dispatch_async(windowCatalogQueue, ^{ runWindowCatalogLoop(); });
        dispatch_async(windowCaptureQueue, ^{ runWindowCaptureLoop(); });
        dispatch_async(windowCommandQueue, ^{ runWindowCommandLoop(); });
        dispatch_async(appSyncQueue, ^{
            sleep(3);
            syncHostApps(nil);
        });
        keepMounted();
        promptAccessibilityOnce();
        attachFocusObserverForFrontApp();
        scheduleCheckTextFocus();
        NSNotificationCenter *wc = NSWorkspace.sharedWorkspace.notificationCenter;
        [wc addObserverForName:NSWorkspaceDidActivateApplicationNotification
                        object:nil
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification *note) {
                        (void)note;
                        attachFocusObserverForFrontApp();
                        scheduleCheckTextFocus();
                    }];
        [wc addObserverForName:NSWorkspaceDidTerminateApplicationNotification
                        object:nil
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification *note) {
                        NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
                        if (app && app.processIdentifier == focusObserverPid) {
                            detachFocusObserver();
                            attachFocusObserverForFrontApp();
                            scheduleCheckTextFocus();
                        }
                    }];
        [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer *timer) {
            (void)timer;
            focusPollTick++;
            if (focusObserver && focusObserverPid > 0 && kill(focusObserverPid, 0) != 0) {
                detachFocusObserver();
            }
            if (!focusObserver) attachFocusObserverForFrontApp();
            // Poll every 2 s when an AX observer is attached, or every 1 s otherwise.
            if (!focusObserver || (focusPollTick % 2) == 0) {
                scheduleCheckTextFocus();
            }
        }];
        [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *timer) { (void)timer; checkClipboard(); }];
        [NSTimer scheduledTimerWithTimeInterval:30 repeats:YES block:^(NSTimer *timer) {
            (void)timer;
            keepMounted();
            dispatch_async(appSyncQueue, ^{ syncHostApps(nil); });
        }];
        [NSRunLoop.mainRunLoop run];
    }
    return 0;
}
