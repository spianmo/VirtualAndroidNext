// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0 on iOS: a minimal app that checks in with a window (so the launch
// watchdog is satisfied), runs the probes on a background thread with the
// launch arguments (none: all of them), and exits with their status.
#import <UIKit/UIKit.h>

int m0_main(int argc, char** argv);

@interface M0AppDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation M0AppDelegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options
{
    (void)application;
    (void)options;
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UIViewController* vc = [[UIViewController alloc] init];
    UILabel* label = [[UILabel alloc] initWithFrame:vc.view.bounds];
    label.text = @"M0 spike: running probes";
    label.textAlignment = NSTextAlignmentCenter;
    [vc.view addSubview:label];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        int argc = (int)args.count;
        char** argv = calloc((size_t)argc + 1, sizeof(char*));
        for (int i = 0; i < argc; i++)
            argv[i] = strdup(args[(NSUInteger)i].UTF8String);
        int rc = m0_main(argc, argv);
        exit(rc);
    });
    return YES;
}
@end

int main(int argc, char* argv[])
{
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([M0AppDelegate class]));
    }
}
