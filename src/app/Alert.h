#pragma once
#import <UIKit/UIKit.h>

// The launcher's alerts: the system's, or while a controller is connected one of our own like it
// (nothing can press the buttons of the system's).
@interface PSAlert : NSObject
- (instancetype)initWithTitle:(NSString*)title message:(NSString*)message;
- (void)add:(NSString*)title style:(UIAlertActionStyle)style handler:(void (^)(void))handler;
- (UIViewController*)controller;  // what to show
// The choice with this title is the primary one: in the accent colour (the system's alert: in bold).
@property(nonatomic, copy) NSString* preferred;
// A line under the message, which can change while it is shown (on the main thread).
@property(nonatomic, copy) NSString* detail;
@end
