// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0 on iOS: a minimal app that checks in with a window (so the launch
// watchdog is satisfied), keeps the screen on, runs the probes on a
// background thread with the launch arguments (none: all of them, see
// m0_main.c), and exits with their status.
#import <UIKit/UIKit.h>

#include <pthread.h>

int m0_main(int argc, char** argv);

static void* run_probes(void* arg)
{
    (void)arg;
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    int argc = (int)args.count;
    char** argv = calloc((size_t)argc + 1, sizeof(char*));
    for (int i = 0; i < argc; i++)
        argv[i] = strdup(args[(NSUInteger)i].UTF8String);
    exit(m0_main(argc, argv));
}

@interface M0AppDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation M0AppDelegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options
{
    (void)options;
    /* the probes need the app in front: no screen lock while they run */
    application.idleTimerDisabled = YES;
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UIViewController* vc = [[UIViewController alloc] init];
    UILabel* label = [[UILabel alloc] initWithFrame:vc.view.bounds];
    label.text = @"M0 spike: running probes";
    label.textAlignment = NSTextAlignmentCenter;
    [vc.view addSubview:label];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];
    /* a thread of its own, not a dispatch worker: pthread_kill() cannot
       signal a workqueue thread, and the probes signal theirs */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED, 0);
    pthread_t t;
    pthread_create(&t, &attr, run_probes, NULL);
    pthread_attr_destroy(&attr);
    pthread_detach(t);
    return YES;
}
@end

int main(int argc, char* argv[])
{
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([M0AppDelegate class]));
    }
}
