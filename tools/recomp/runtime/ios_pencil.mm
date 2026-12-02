// Apple Pencil gestures SDL doesn't report: squeeze (Pencil Pro, press and release) and double-tap
// (Pencil 2), passed to touch.inc with the point the Pencil hovers over, when it is near the screen.
#import <UIKit/UIKit.h>

// kind: 0 squeeze pressed, 1 squeeze released, 2 double-tap.
extern "C" void IosPencilSqueeze(int kind, int hasPos, float x, float y);

@interface HP2PencilDelegate : NSObject <UIPencilInteractionDelegate>
@end

@implementation HP2PencilDelegate
- (void)report:(int)kind pose:(UIPencilHoverPose*)pose API_AVAILABLE(ios(17.5))
{
	if (pose) IosPencilSqueeze(kind, 1, (float)pose.location.x, (float)pose.location.y);
	else IosPencilSqueeze(kind, 0, 0, 0);
}
- (void)pencilInteraction:(UIPencilInteraction*)interaction didReceiveSqueeze:(UIPencilInteractionSqueeze*)squeeze API_AVAILABLE(ios(17.5))
{
	switch (squeeze.phase)
	{
	case UIPencilInteractionPhaseBegan: [self report:0 pose:squeeze.hoverPose]; break;
	case UIPencilInteractionPhaseEnded:
	case UIPencilInteractionPhaseCancelled: [self report:1 pose:squeeze.hoverPose]; break;
	default: break;
	}
}
- (void)pencilInteraction:(UIPencilInteraction*)interaction didReceiveTap:(UIPencilInteractionTap*)tap API_AVAILABLE(ios(17.5))
{
	[self report:2 pose:tap.hoverPose];
}
@end

// SDL replaces the view controller's view when the GPU claims the window (SDL_uikitview.m
// setSDLWindow), taking any interaction on the old view with it, so this is called every frame and
// moves the interaction to whichever view is current.
extern "C" void IosInstallPencil(void* uiWindow)
{
	UIWindow* window = (__bridge UIWindow*)uiWindow;
	if (!window) return;
	static HP2PencilDelegate* delegate = [HP2PencilDelegate new];
	static UIPencilInteraction* interaction;
	UIView* view = window.rootViewController.view ?: window;
	if (interaction && interaction.view == view) return;
	if (!interaction)
	{
		interaction = [[UIPencilInteraction alloc] init];
		interaction.delegate = delegate;
	}
	[interaction.view removeInteraction:interaction];
	[view addInteraction:interaction];
	NSLog(@"pencil interaction on %@", NSStringFromClass([view class]));
}
