// SPDX-License-Identifier: GPL-2.0-or-later
//
// VanHostCheck: the kernel host's checks on an iPhone (README.md). A
// minimal application that shows a window, keeps the screen on, runs one
// check of VanHostCheck.framework (runtime/tests/host_check/) on a thread
// of its own as its launch arguments say, and exits with its status:
//
//   darwin                 runtime-kernel-host-darwin's checks
//   image [<mode>]         runtime-kernel-host-darwin-image's (mode: smp,
//                          release, stop, stuck)
//   kernel <seconds> <vcpus> <command line...>
//                          the kernel package VanKernel.framework run as
//                          van-kernel runs it, stopped after <seconds>
//
// Its standard error (the checks' reports) also goes to
// Documents/<check>.log.
#import <UIKit/UIKit.h>

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "van_host_check.h"

static int tee_in = -1, tee_out = -1, tee_log = -1;

static void* tee_thread(void* arg)
{
    (void)arg;
    char buf[4096];
    for (;;) {
        ssize_t n = read(tee_in, buf, sizeof(buf));
        if (n <= 0)
            break;
        if (write(tee_out, buf, (size_t)n) < 0 || (tee_log >= 0 && write(tee_log, buf, (size_t)n) < 0))
            break;
        if (tee_log >= 0)
            fsync(tee_log);
    }
    return NULL;
}

/* standard error to the console and Documents/<name>.log */
static void start_tee(const char* name)
{
    const char* home = getenv("HOME");
    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/%s.log", home ? home : ".", name);
    tee_log = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    tee_out = dup(STDERR_FILENO);
    int fds[2];
    if (pipe(fds) != 0)
        return;
    tee_in = fds[0];
    dup2(fds[1], STDERR_FILENO);
    close(fds[1]);
    setvbuf(stderr, NULL, _IONBF, 0);
    pthread_t t;
    pthread_create(&t, NULL, tee_thread, NULL);
    pthread_detach(t);
}

static NSString* framework(NSString* name)
{
    return [NSString stringWithFormat:@"%@/%@.framework/%@", NSBundle.mainBundle.privateFrameworksPath, name, name];
}

static void* run_check(void* arg)
{
    (void)arg;
    NSMutableArray<NSString*>* args = [NSProcessInfo.processInfo.arguments mutableCopy];
    [args removeObjectAtIndex:0];
    if (args.count && [args[0] isEqualToString:@"--"]) /* devicectl passes it on */
        [args removeObjectAtIndex:0];
    NSString* check = args.count ? args[0] : @"darwin";
    NSString* name = check;
    if ([check isEqualToString:@"image"] && args.count > 1)
        name = [NSString stringWithFormat:@"image-%@", args[1]];
    start_tee(name.UTF8String);
    fprintf(stderr, "host-check: %s\n", [args componentsJoinedByString:@" "].UTF8String);
    int rc = 2;
    if ([check isEqualToString:@"darwin"]) {
        rc = van_host_check_darwin(framework(@"VanKernelTestText").UTF8String);
    } else if ([check isEqualToString:@"image"]) {
        const char* mode = args.count > 1 ? args[1].UTF8String : "";
        rc = van_host_check_image(framework(@"VanKernelTestImage").UTF8String, 0, mode);
    } else if ([check isEqualToString:@"kernel"] && args.count >= 4) {
        unsigned long long seconds = strtoull(args[1].UTF8String, NULL, 0);
        unsigned long long vcpus = strtoull(args[2].UTF8String, NULL, 0);
        NSString* cmdline = [[args subarrayWithRange:NSMakeRange(3, args.count - 3)] componentsJoinedByString:@" "];
        int64_t r = van_host_check_kernel(framework(@"VanKernel").UTF8String, cmdline.UTF8String, vcpus, seconds);
        rc = r < 0 ? 1 : 0;
    } else {
        fprintf(stderr, "usage: darwin | image [smp|release|stop|stuck] | kernel <s> <vcpus> <cmdline>\n");
    }
    fprintf(stderr, "host-check: exit %d\n", rc);
    sleep(1); /* let the copy drain */
    exit(rc);
}

@interface VanHostCheckDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation VanHostCheckDelegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options
{
    (void)options;
    application.idleTimerDisabled = YES;
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UIViewController* vc = [[UIViewController alloc] init];
    UILabel* label = [[UILabel alloc] initWithFrame:vc.view.bounds];
    label.text = @"VanHostCheck: running";
    label.textAlignment = NSTextAlignmentCenter;
    [vc.view addSubview:label];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED, 0);
    pthread_t t;
    pthread_create(&t, &attr, run_check, NULL);
    pthread_attr_destroy(&attr);
    pthread_detach(t);
    return YES;
}
@end

int main(int argc, char* argv[])
{
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([VanHostCheckDelegate class]));
    }
}
