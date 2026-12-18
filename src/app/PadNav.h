#pragma once
#import <UIKit/UIKit.h>

// The launcher with a controller (docs/DESIGN.md, "Controller"): a white outline on the control it
// is at, moved with the D-pad or the left stick. Touch works as it does without one.

BOOL PSPadConnected(void);
extern NSNotificationName const PSPadChanged;  // the first one was connected, or the last one has gone

// The controller's buttons, by the number of their icon (icons/xbox-btns).
typedef NS_ENUM(NSInteger, PSPadKey) { PSPadA = 1, PSPadB, PSPadX, PSPadY, PSPadLB, PSPadRB };
UIImage* PSPadIcon(PSPadKey key, CGFloat size);

@interface UIView (PSPad)
@property(nonatomic) PSPadKey padKey;  // a button: pressed with this one, wherever the outline is
@property(nonatomic) BOOL padSkip;     // the outline doesn't go to it, or to anything in it
@property(nonatomic) BOOL padFirst;    // where the outline starts
@property(nonatomic) float padStep;    // a slider: how far left and right move it
// The outline goes around all of it, not to what is in it. A and Y press the buttons in it with those
// as their padKey. The one for Y only shows while the outline is there.
@property(nonatomic) BOOL padCard;
@property(nonatomic) BOOL padTop;  // a scroll view: what the outline goes to is always scrolled to its top
@end

// A button whose menu a controller can use too. With one, it gets a list of our own: nothing can
// move through the system's menu. (B also closes the system's, when a tap opened it.)
// It is a whole setting: `row` is what it shows, with the help texts under it.
@interface PSMenuButton : UIButton
- (instancetype)initWithRow:(UIView*)row;
- (void)addHelp:(UILabel*)help;
@property(nonatomic, readonly) UIStackView* rows;
@end

// Looks after `root` and whatever is shown over it, between start and stop, while there is a controller.
@interface PSPadNav : NSObject
- (instancetype)initWithRoot:(UIViewController*)root;
- (void)start;
- (void)stop;
@property(nonatomic) BOOL blocked;  // (something is being imported)
@end
