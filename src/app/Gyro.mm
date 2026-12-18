#import "Gyro.h"

#import <AudioToolbox/AudioToolbox.h>
#import <CoreMotion/CoreMotion.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#import "Alert.h"
#import "Shared.h"
#import "Sheet.h"

#include "../core/log.h"

namespace {
// An angle in degrees as -180 .. 180.
double Wrap(double a) {
  a = std::fmod(a + 180.0, 360.0);
  if (a < 0) a += 360.0;
  return a - 180.0;
}

CMMotionManager* Manager() {
  static CMMotionManager* m;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ m = [CMMotionManager new]; });
  return m;
}

// Where level is: 0 follows the phone, 1 the screen's landscape left (gravity along the phone's +x),
// 2 its landscape right (along -x).
std::atomic<int> g_level{0};
int LevelOf(UIInterfaceOrientation o) {
  return o == UIInterfaceOrientationLandscapeLeft ? 1 : o == UIInterfaceOrientationLandscapeRight ? 2 : 0;
}
}  // namespace

@implementation PSGyro

+ (BOOL)available { return Manager().deviceMotionAvailable; }

+ (void)setLandscape:(UIInterfaceOrientation)landscape { g_level = LevelOf(landscape); }

// The phone's axes (CoreMotion): x to the right and y to the top of it held upright, z out of the
// screen. Turned clockwise as you look at it, gravity turns the other way in those axes, so its
// angle in the screen's plane grows: that is the roll. Lying flat, gravity is nearly all z and that
// angle means nothing.
+ (void)startOn:(NSOperationQueue*)queue landscape:(UIInterfaceOrientation)landscape reading:(void (^)(PSGyroReading))reading {
  CMMotionManager* m = Manager();
  if (!m.deviceMotionAvailable) return;
  [m stopDeviceMotionUpdates];
  g_level = LevelOf(landscape);
  m.deviceMotionUpdateInterval = 1.0 / 100;
  __block double level = 0, roll = 0;
  __block bool found = false;  // (a level, when it follows the phone)
  [m startDeviceMotionUpdatesToQueue:queue
                         withHandler:^(CMDeviceMotion* motion, NSError* error) {
                           if (!motion) return;
                           const CMAcceleration g = motion.gravity;
                           const double upright = std::min(1.0, std::hypot(g.x, g.y));
                           const double a = std::atan2(g.y, g.x) * 180.0 / M_PI;
                           switch (g_level.load()) {
                             case 1: level = 0, found = true; break;
                             case 2: level = 180, found = true; break;
                             default:
                               if (upright > 0.5 && (!found || std::fabs(Wrap(a - level)) > 135))
                                 level = g.x >= 0 ? 0 : 180, found = true;
                           }
                           if (found && upright >= 0.25) roll = Wrap(a - level);
                           const CMRotationRate r = motion.rotationRate;
                           reading({roll, upright, std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z)});
                         }];
}

+ (void)stop { [Manager() stopDeviceMotionUpdates]; }

+ (double)steering:(double)roll center:(double)center maxRotation:(double)maxRotation deadzone:(double)deadzone {
  const double half = std::max(1.0, maxRotation / 2), dz = std::clamp(deadzone, 0.0, half / 2);
  const double from = Wrap(roll - center), past = std::fabs(from) - dz;
  if (past <= 0) return 0;
  return std::copysign(std::min(1.0, past / (half - dz)), from);
}

@end

#pragma mark - Calibration

// The steering, as a bar from the middle; `mark` (0..1) puts a line each way where the turn is held.
@interface PSSteerBar : UIView
@property(nonatomic) double value;
@property(nonatomic) double mark;
@end

@implementation PSSteerBar {
  UIView* _track;
  UIView* _fill;
  UIView* _middle;
  UIView* _marks[2];
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    _track = [UIView new];
    _track.backgroundColor = [UIColor colorWithWhite:1 alpha:0.12];
    _track.layer.cornerRadius = 6;
    _track.clipsToBounds = YES;
    [self addSubview:_track];
    _fill = [UIView new];
    _fill.backgroundColor = PS_ACCENT;
    [_track addSubview:_fill];
    _middle = [UIView new];
    _middle.backgroundColor = UIColor.whiteColor;
    [self addSubview:_middle];
    for (int i = 0; i < 2; i++) {
      UIView* m = _marks[i] = [UIView new];
      m.backgroundColor = [UIColor colorWithWhite:1 alpha:0.7];
      m.layer.cornerRadius = 1;
      m.hidden = YES;
      [self addSubview:m];
    }
    self.isAccessibilityElement = YES;
    self.accessibilityLabel = @"Steering";
  }
  return self;
}

- (CGSize)intrinsicContentSize { return CGSizeMake(UIViewNoIntrinsicMetric, 28); }

- (void)setValue:(double)value {
  _value = std::clamp(value, -1.0, 1.0);
  self.accessibilityValue = [NSString stringWithFormat:@"%ld%%", lround(_value * 100)];
  [self setNeedsLayout];
}

- (void)setMark:(double)mark {
  _mark = mark;
  [self setNeedsLayout];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGRect b = self.bounds;
  const CGFloat h = 12, w = b.size.width, mid = w / 2;
  _track.frame = CGRectMake(0, (b.size.height - h) / 2, w, h);
  const CGFloat reach = CGFloat(_value) * mid;
  _fill.frame = CGRectMake(reach < 0 ? mid + reach : mid, 0, std::fabs(reach), h);
  _middle.frame = CGRectMake(mid - 1, 0, 2, b.size.height);
  for (int i = 0; i < 2; i++) {
    _marks[i].hidden = !(_mark > 0);
    _marks[i].frame = CGRectMake(mid + (i ? 1 : -1) * CGFloat(_mark) * mid - 1, 2, 2, b.size.height - 4);
  }
}

@end

// Where straight is, from the phone's last readings while the question is up.
@interface PSGyroStraight : NSObject
@end
@implementation PSGyroStraight {
 @public
  std::vector<std::pair<CFTimeInterval, double>> samples;  // (time, roll), the last second
  bool read, flat;
}
- (void)add:(PSGyroReading)r {
  const CFTimeInterval now = CACurrentMediaTime();
  read = true;
  flat = r.upright < 0.3;
  if (flat) return;
  samples.push_back({now, r.roll});
  while (!samples.empty() && samples.front().first < now - 1) samples.erase(samples.begin());
}
// Held before Start was pressed: the readings of 0.6 to 0.1 s ago (not the press's own jolt).
- (double)center {
  const CFTimeInterval now = CACurrentMediaTime();
  double first = 0, sum = 0;
  long n = 0;
  for (auto& [t, roll] : samples) {
    if (t < now - 0.6 || t > now - 0.1) continue;
    if (!n) first = roll;
    sum += Wrap(roll - first), n++;
  }
  if (!n) return samples.empty() ? 0 : samples.back().second;
  return Wrap(first + sum / n);
}
- (NSString*)text {
  if (!read) return @"Gyro straight: …";
  if (flat || samples.empty()) return @"Gyro straight: hold your phone more upright";
  const double now = samples.back().second;
  return [NSString stringWithFormat:@"Gyro straight: %.1f°", std::fabs(now) < 0.05 ? 0.0 : now];
}
@end

@implementation PSGyroCalibration {
  UILabel* _step;
  UILabel* _text;
  UIProgressView* _hold;
  PSSteerBar* _bar;
  UILabel* _angle;
  UIButton* _finish;
  int _page;              // 0 turn left, 1 turn right, 2 done
  double _center;         // degrees: straight
  double _half;           // degrees each way to full lock (Max. Rotation / 2)
  double _deadzone;       // degrees each way from straight that don't steer
  double _target;         // degrees each way the turn is held at: full lock, but no more than 90
  CFTimeInterval _since;  // held since (0: not held)
}

+ (void)calibrate:(UIInterfaceOrientation)landscape show:(void (^)(UIViewController*))show {
  PSAlert* a = [[PSAlert alloc] initWithTitle:@"Calibrate Gyro"
                                      message:@"This will calibrate your phone's gyro roll for better accuracy when used for "
                                              @"steering in the game. Hold your phone in a comfortable position and start "
                                              @"the calibration."];
  PSGyroStraight* straight = [PSGyroStraight new];
  a.detail = [straight text];
  a.preferred = @"Start";
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:^{ [PSGyro stop]; }];
  [a add:@"Start" style:UIAlertActionStyleDefault handler:^{
    const double center = std::clamp([straight center], -90.0, 90.0);
    [PSGyro stop];
    PSSettings* st = PSSettings.shared;
    st.gyroCenter = std::round(center * 10) / 10;
    st.gyroCalibrated = YES;
    [st save];
    PS_LOG("gyro", "calibrated: straight is %.1f degrees right of level", st.gyroCenter);
    show([PSGyroCalibration new]);
  }];
  show(a.controller);
  // (This keeps the alert's PSAlert, which updates the line, until the readings stop.)
  [PSGyro startOn:NSOperationQueue.mainQueue
        landscape:landscape
          reading:^(PSGyroReading r) {
            [straight add:r];
            a.detail = [straight text];
          }];
}

- (instancetype)init {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = @"Gyro Calibration";
    PSGlassSheet(self, NO);
  }
  return self;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  PSGlassBackdrop(self);
  _half = std::max(1.0, double(PSSettings.shared.gyroMaxRotation) / 2);
  _target = std::min(_half, 90.0);
  _center = PSSettings.shared.gyroCenter;
  _deadzone = PSSettings.shared.gyroDeadzone;

  _step = PSBody(@"");
  _step.font = [UIFont systemFontOfSize:22 weight:UIFontWeightBold];
  _text = PSHelp(@"");
  _text.font = [UIFont systemFontOfSize:15];
  _text.textColor = PS_CAPTION;
  _hold = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  _hold.progressTintColor = PS_ACCENT;
  _hold.trackTintColor = [UIColor colorWithWhite:1 alpha:0.12];
  _bar = [PSSteerBar new];
  _angle = PSBody(@"");
  _angle.font = [UIFont monospacedDigitSystemFontOfSize:15 weight:UIFontWeightSemibold];
  _angle.textAlignment = NSTextAlignmentCenter;

  UIStackView* form = [[UIStackView alloc] initWithArrangedSubviews:@[ _step, _text, _hold, _bar, _angle ]];
  form.axis = UILayoutConstraintAxisVertical;
  form.spacing = 10;
  [form setCustomSpacing:24 afterView:_text];
  [form setCustomSpacing:24 afterView:_hold];
  __weak PSGyroCalibration* weakSelf = self;
  _finish = PSSheetTextButton(@"Done", nil, YES, ^{
    PSGyroCalibration* me = weakSelf;
    [me.presentingViewController dismissViewControllerAnimated:YES completion:nil];
  });
  _finish.hidden = YES;
  UIView* close = PSSheetHeader(self, @[]);
  for (UIView* v in @[ form, _finish ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:v];
  }
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [form.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:16],
    [form.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:24],
    [form.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-24],
    [_finish.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:20],
    [_finish.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-20],
    [_finish.bottomAnchor constraintLessThanOrEqualToAnchor:g.bottomAnchor constant:-12],
    [_finish.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20],  // (its round corners)
    [_finish.topAnchor constraintGreaterThanOrEqualToAnchor:form.bottomAnchor constant:16],
    [_finish.heightAnchor constraintEqualToConstant:44],
  ]];
  [self show:0];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  __weak PSGyroCalibration* weakSelf = self;
  UIInterfaceOrientation o = self.view.window.windowScene.interfaceOrientation;
  [PSGyro startOn:NSOperationQueue.mainQueue
        landscape:o
          reading:^(PSGyroReading r) { [weakSelf read:r]; }];
  PS_LOG("gyro", "calibration: turns to %g degrees, max rotation %ld, deadzone %g", _target,
         (long)PSSettings.shared.gyroMaxRotation, _deadzone);
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  [PSGyro stop];
}

- (void)show:(int)page {
  _page = page;
  _since = 0;
  _hold.progress = 0;
  NSString* where = _target < _half ? [NSString stringWithFormat:@"%g°", _target] : @"full lock";
  if (page < 2) {
    _step.text = page == 0 ? @"Turn Left" : @"Turn Right";
    _text.text = [NSString stringWithFormat:@"Turn to %@ and hold.", where];
  } else {
    _step.text = @"Done";
    _text.text = [NSString stringWithFormat:@"Full lock is %g° each way. Turn your phone to try it.", _half];
    _hold.hidden = YES;
    _finish.hidden = NO;
  }
  _bar.mark = page < 2 ? _target / _half : 0;
  UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification, _step);
}

// A buzz when a step is done: the phone is in both hands, away from the eyes.
static void Buzz() { AudioServicesPlaySystemSound(kSystemSoundID_Vibrate); }

- (void)read:(PSGyroReading)r {
  const CFTimeInterval now = CACurrentMediaTime();
  const double from = Wrap(r.roll - _center);
  _bar.value = [PSGyro steering:r.roll center:_center maxRotation:_half * 2 deadzone:_deadzone];
  _angle.text = std::fabs(from) <= _deadzone
                    ? @"Straight"
                    : [NSString stringWithFormat:@"%@ %.0f°", from < 0 ? @"Left" : @"Right", std::fabs(from)];
  if (_page == 2) return;
  const bool there = _page == 0 ? from <= -_target * 0.95 : from >= _target * 0.95;
  if (!there) {
    _since = 0;
    _hold.progress = 0;
    return;
  }
  if (!_since) _since = now;
  _hold.progress = float(std::min(1.0, now - _since));
  if (now - _since < 1) return;
  Buzz();
  [self show:_page + 1];
}

@end
