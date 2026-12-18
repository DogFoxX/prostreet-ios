#pragma once
#import <UIKit/UIKit.h>

// Gyro steering (docs/DESIGN.md, Controls, "Gyro Settings"): the phone turned like a steering
// wheel, as you look at its screen. The game's side is src/runtime/gyro.h.

// One reading of the phone.
struct PSGyroReading {
  double roll;     // degrees it is turned right (clockwise) from level in landscape, -180..180
  double upright;  // 0 (lying flat) .. 1 (screen standing up): when flat, roll keeps its last value
  double turning;  // how fast it turns, radians a second
};

@interface PSGyro : NSObject
@property(class, nonatomic, readonly) BOOL available;  // the phone has a gyroscope
// Reads the phone 100 times a second, `reading` on `queue`. Level is that of `landscape`
// (UIInterfaceOrientationLandscapeLeft or Right: the screen's); with any other, of the landscape
// the phone is held in, followed when it is turned over to the other one.
+ (void)startOn:(NSOperationQueue*)queue landscape:(UIInterfaceOrientation)landscape reading:(void (^)(PSGyroReading r))reading;
+ (void)setLandscape:(UIInterfaceOrientation)landscape;  // the screen turned (any thread)
+ (void)stop;
// What the game gets, -1 (full left) .. 1 (full right): `roll` from `center`, full at half of
// `maxRotation` each way. Within `deadzone` degrees of center each way it is 0, and from there it
// grows evenly to full lock.
+ (double)steering:(double)roll center:(double)center maxRotation:(double)maxRotation deadzone:(double)deadzone;
@end

// "Calibrate": first a question with Cancel and Start, which shows "Gyro straight: <degrees>" as the
// phone is held; Start saves that as straight. Then a sheet: turn left, then right, to full lock,
// each held for a second and ended with a vibration, and a last page that says it is done.
// `show` presents what it is given (the launcher's show:).
@interface PSGyroCalibration : UIViewController
+ (void)calibrate:(UIInterfaceOrientation)landscape show:(void (^)(UIViewController* vc))show;
@end
