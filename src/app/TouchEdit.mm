#import "TouchEdit.h"

#include <algorithm>
#include <cmath>

#import "Alert.h"
#import "PadNav.h"
#import "Shared.h"
#import "Sheet.h"
#import "TouchDrive.h"

// What the bars over and under the picture of the screen take.
static const CGFloat kTop = 50, kBottom = 52;

@implementation PSTouchEditor {
  UIView* _stage;         // the phone's whole screen, smaller: the picture in its middle, the controls on it
  UIImageView* _picture;  // 16:9
  PSTouchDrive* _controls;
  CAShapeLayer* _area;    // where the controls can be
  CAShapeLayer* _held;    // around the one that is dragged
  NSArray<UIButton*>* _tabs;
  UISlider* _slider;
  UILabel* _percent;
  UIButton* _scaleReset;  // back to 100%
  BOOL _drag;             // the tab shown
  NSInteger _item;        // dragged now, or NSNotFound
  CGPoint _grab;          // the finger from its middle
  CGSize _laidOut;
}

- (instancetype)init {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = @"Edit Positions";
    self.modalPresentationStyle = UIModalPresentationFullScreen;
    self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    _item = NSNotFound;
  }
  return self;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskLandscape;
}
- (BOOL)prefersStatusBarHidden {
  return YES;
}
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures {
  return UIRectEdgeAll;  // (a control dragged to the edge)
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = PS_BG;
  __weak PSTouchEditor* weakSelf = self;

  _stage = [UIView new];
  _stage.backgroundColor = UIColor.blackColor;
  _stage.layer.cornerRadius = 14;
  _stage.layer.cornerCurve = kCACornerCurveContinuous;
  _stage.clipsToBounds = YES;
  _stage.accessibilityLabel = @"Touch controls. Hold one and drag it to move it";
  _picture = [UIImageView new];
  _picture.contentMode = UIViewContentModeScaleAspectFit;
  [_stage addSubview:_picture];
  [self.view addSubview:_stage];
  auto outline = [&](CGFloat width) {
    CAShapeLayer* l = [CAShapeLayer layer];
    l.fillColor = nil;
    l.strokeColor = PS_ACCENT.CGColor;
    l.lineWidth = width;
    [self->_stage.layer addSublayer:l];
    return l;
  };
  _area = outline(1.5);
  _area.lineDashPattern = @[ @7, @5 ];
  _held = outline(2);
  _held.hidden = YES;
  // (they stay over the controls, which come once the screen's size is known)
  _area.zPosition = 1, _held.zPosition = 2;

  UILongPressGestureRecognizer* hold = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(dragged:)];
  hold.minimumPressDuration = 0.2;
  [_stage addGestureRecognizer:hold];

  // The bars: glass, with what is on them beside it (what is in glass gets its colours changed).
  UIView* close = PSSheetHeaderButton(PSSheetSymbol(@"xmark"), nil, PSPadB, @"Back",
                                      ^{ [weakSelf dismissViewControllerAnimated:YES completion:nil]; });
  UIView* reset = PSSheetHeaderButton(PSSheetSymbol(@"arrow.counterclockwise"), @"Reset", PSPadX, @"Reset", ^{ [weakSelf askReset]; });

  NSMutableArray* tabs = [NSMutableArray array];
  for (int i = 0; i < 2; i++) {
    UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
    [b setTitle:i ? @"Drag" : @"Normal" forState:UIControlStateNormal];
    b.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    b.padKey = i ? PSPadRB : PSPadLB;
    [b addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf showDrag:i == 1]; }] forControlEvents:UIControlEventTouchUpInside];
    [b.widthAnchor constraintEqualToConstant:96].active = YES;
    [tabs addObject:b];
  }
  _tabs = tabs;
  UIStackView* tabRow = [[UIStackView alloc] initWithArrangedSubviews:tabs];
  tabRow.spacing = 4;

  UILabel* scale = PSBody(@"Scale");
  scale.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
  _percent = PSBody(@"");
  _percent.font = [UIFont monospacedDigitSystemFontOfSize:15 weight:UIFontWeightSemibold];
  _percent.textAlignment = NSTextAlignmentRight;
  [_percent.widthAnchor constraintEqualToConstant:48].active = YES;
  _slider = [UISlider new];
  _slider.accessibilityLabel = @"Scale";
  _slider.minimumValue = 10;
  _slider.maximumValue = 200;
  _slider.value = float(PSSettings.shared.touchScale);
  _slider.padStep = 1;
  _slider.padFirst = YES;
  _slider.minimumTrackTintColor = PS_ACCENT;
  _slider.thumbTintColor = UIColor.whiteColor;
  [_slider addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf scaled]; }] forControlEvents:UIControlEventValueChanged];
  [_slider addAction:[UIAction actionWithHandler:^(UIAction*) { [PSSettings.shared save]; }]
      forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  [_slider.widthAnchor constraintEqualToConstant:260].active = YES;
  _scaleReset = [UIButton buttonWithType:UIButtonTypeSystem];
  [_scaleReset setImage:PSSymbol(@"arrow.counterclockwise", 15, UIImageSymbolWeightSemibold) forState:UIControlStateNormal];
  _scaleReset.tintColor = UIColor.whiteColor;
  _scaleReset.accessibilityLabel = @"Reset scale to 100%";
  [_scaleReset addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf resetScale]; }] forControlEvents:UIControlEventTouchUpInside];
  [_scaleReset.widthAnchor constraintEqualToConstant:40].active = YES;
  [_scaleReset.heightAnchor constraintEqualToConstant:40].active = YES;
  UIStackView* scaleRow = [[UIStackView alloc] initWithArrangedSubviews:@[ scale, _slider, _percent, _scaleReset ]];
  scaleRow.spacing = 12;
  scaleRow.alignment = UIStackViewAlignmentCenter;
  [scaleRow setCustomSpacing:4 afterView:_percent];

  UIVisualEffectView *tabGlass = PSGlassBox(19), *scaleGlass = PSGlassBox(20);
  for (UIView* v in @[ tabGlass, scaleGlass, tabRow, scaleRow, close, reset ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:v];
  }
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  auto around = [](UIView* glass, UIView* row, CGFloat left, CGFloat right) {
    return @[
      [glass.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:-left],
      [glass.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:right],
    ];
  };
  [NSLayoutConstraint activateConstraints:around(tabGlass, tabRow, 3, 3)];
  [NSLayoutConstraint activateConstraints:around(scaleGlass, scaleRow, 18, 4)];
  [NSLayoutConstraint activateConstraints:@[
    [tabGlass.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
    [tabGlass.topAnchor constraintEqualToAnchor:g.topAnchor constant:6],
    [tabGlass.heightAnchor constraintEqualToConstant:38],
    [tabRow.topAnchor constraintEqualToAnchor:tabGlass.topAnchor constant:3],
    [tabRow.bottomAnchor constraintEqualToAnchor:tabGlass.bottomAnchor constant:-3],
    [scaleGlass.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
    [scaleGlass.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor constant:-6],
    [scaleGlass.heightAnchor constraintEqualToConstant:40],
    [scaleRow.centerYAnchor constraintEqualToAnchor:scaleGlass.centerYAnchor],
    [close.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:4],
    [close.topAnchor constraintEqualToAnchor:g.topAnchor constant:4],
    [reset.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-4],
    [reset.topAnchor constraintEqualToAnchor:g.topAnchor constant:4],
  ]];
  [self showDrag:NO];
  [self showPercent];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [self.view.window.rootViewController setNeedsUpdateOfScreenEdgesDeferringSystemGestures];  // (the launcher answers for this screen)
  [self setNeedsUpdateOfSupportedInterfaceOrientations];
  UIWindowSceneGeometryPreferencesIOS* p =
      [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
  [self.view.window.windowScene requestGeometryUpdateWithPreferences:p errorHandler:nil];
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  [PSSettings.shared save];
}

- (void)viewSafeAreaInsetsDidChange {
  [super viewSafeAreaInsetsDidChange];
  _laidOut = CGSizeZero;  // (the controls' places go by it)
  [self.view setNeedsLayout];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  const CGSize screen = self.view.bounds.size;
  if (screen.width <= screen.height) return;  // (still turning)
  const CGFloat top = self.view.safeAreaInsets.top + kTop, room = screen.height - top - kBottom;
  const CGFloat small = std::min(room / screen.height, (screen.width - 16) / screen.width);
  const CGSize size = CGSizeMake(std::round(screen.width * small), std::round(screen.height * small));
  _stage.frame = CGRectMake((screen.width - size.width) / 2, top + (room - size.height) / 2, size.width, size.height);
  // The game's 16:9 picture, as it is on the whole screen.
  const CGFloat w = std::min(size.width, size.height * 16 / 9), h = w * 9 / 16;
  _picture.frame = CGRectMake((size.width - w) / 2, (size.height - h) / 2, w, h);
  if (!_controls || !CGSizeEqualToSize(_laidOut, screen)) {
    _laidOut = screen;
    [_controls removeFromSuperview];
    _controls = [[PSTouchDrive alloc] initForScreen:screen safeArea:self.view.safeAreaInsets];
    [_controls setDragRace:_drag];
    [_stage addSubview:_controls];
  }
  _controls.frame = _stage.bounds;
  [_controls layoutIfNeeded];
  _area.frame = _held.frame = _stage.bounds;
  _area.path = [UIBezierPath bezierPathWithRoundedRect:_controls.safeArea cornerRadius:10].CGPath;
}

- (void)showDrag:(BOOL)drag {
  _drag = drag;
  for (NSUInteger i = 0; i < _tabs.count; i++) {
    PSStyleChoice(_tabs[i], (i == 1) == drag);
    UIAccessibilityTraits traits = UIAccessibilityTraitButton;
    if ((i == 1) == drag) traits |= UIAccessibilityTraitSelected;
    _tabs[i].accessibilityTraits = traits;
  }
  [self letGo];
  NSString* path = [NSBundle.mainBundle pathForResource:drag ? @"touch-drag" : @"touch-normal" ofType:@"jpg"];
  _picture.image = path ? [UIImage imageWithContentsOfFile:path] : nil;
  [_controls setDragRace:drag];
  [_controls layoutIfNeeded];
}

- (void)showPercent {
  _percent.text = [NSString stringWithFormat:@"%ld%%", (long)PSSettings.shared.touchScale];
  _scaleReset.enabled = PSSettings.shared.touchScale != 100;
}

- (void)scaled {
  const NSInteger to = std::clamp<NSInteger>(lround(_slider.value), 10, 200);
  _slider.value = float(to);
  [self scaleTo:to];
}

- (void)scaleTo:(NSInteger)to {
  if (to == PSSettings.shared.touchScale) return;
  PSSettings.shared.touchScale = to;
  [self showPercent];
  [self letGo];
  [_controls edited];
}

- (void)askReset {
  if (self.presentedViewController) return;
  PSAlert* a = [[PSAlert alloc] initWithTitle:@"Reset Positions"
                                      message:[NSString stringWithFormat:@"Reset Current puts the controls of the %@ tab back where they "
                                                                         @"were. Reset All does it for both tabs.",
                                                                         _drag ? @"Drag" : @"Normal"]];
  __weak PSTouchEditor* weakSelf = self;
  NSString* current = _drag ? @"drag" : @"normal";
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  [a add:@"Reset Current" style:UIAlertActionStyleDefault handler:^{ [weakSelf reset:@[ current ]]; }];
  [a add:@"Reset All" style:UIAlertActionStyleDestructive handler:^{ [weakSelf reset:@[ @"normal", @"drag" ]]; }];
  [self presentViewController:a.controller animated:YES completion:nil];
}

// The positions only: the scale has a button of its own.
- (void)reset:(NSArray<NSString*>*)layouts {
  PSSettings* st = PSSettings.shared;
  NSMutableDictionary* all = [st.touchLayouts mutableCopy];
  [all removeObjectsForKeys:layouts];
  st.touchLayouts = all;
  [st save];
  [self letGo];
  [_controls edited];
}

- (void)resetScale {
  [_slider setValue:100 animated:YES];
  [self scaleTo:100];
  [PSSettings.shared save];
}

- (void)letGo {
  _item = NSNotFound;
  _held.hidden = YES;
}

- (void)dragged:(UILongPressGestureRecognizer*)g {
  const CGPoint p = [g locationInView:_controls];
  if (g.state == UIGestureRecognizerStateBegan) {
    _item = [_controls itemAt:p];
    if (_item == NSNotFound) return;
    const CGRect f = [_controls frameOf:_item];
    _grab = CGPointMake(p.x - CGRectGetMidX(f), p.y - CGRectGetMidY(f));
    _held.hidden = NO;
    [[[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium] impactOccurred];
  } else if (_item == NSNotFound) {
    return;
  } else if (g.state == UIGestureRecognizerStateChanged) {
    [_controls move:_item to:CGPointMake(p.x - _grab.x, p.y - _grab.y)];
  } else {
    [_controls keepMoves];
    return [self letGo];
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _held.path = [UIBezierPath bezierPathWithRoundedRect:CGRectInset([_controls frameOf:_item], -3, -3)
                                          cornerRadius:[_controls cornerOf:_item] + 3].CGPath;
  [CATransaction commit];
}

@end
