// Runs inside macOS on a Henge virtual Mac, as a LaunchAgent. It keeps the clipboard in step with the device,
// and keeps the shared folder mounted. It talks to host/share.c at 10.0.2.4, which only exists inside Henge.
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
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
        focusQueue = dispatch_queue_create("com.henge.agent.focus", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(focusQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        axQueue = dispatch_queue_create("com.henge.agent.ax", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(axQueue, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ followDevice(); });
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
        [NSTimer scheduledTimerWithTimeInterval:30 repeats:YES block:^(NSTimer *timer) { (void)timer; keepMounted(); }];
        [NSRunLoop.mainRunLoop run];
    }
    return 0;
}
