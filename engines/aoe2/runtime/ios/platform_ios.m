#import <UIKit/UIKit.h>
#include <SDL3/SDL.h>

#include "../win32/win32.h"

/* iPhone and iPad: the window, the Pencil and the on-screen keyboard. recast's runtime starts the
   game (recast_entry.c); its data ships read-only in the bundle and what it writes goes to Documents. */

static SDL_Window *window;
static bool text_input_on;

bool platform_fullscreen(void) { return true; }

@interface AoePencilDelegate : NSObject <UIPencilInteractionDelegate>
@end

@implementation AoePencilDelegate
- (void)report:(UIPencilHoverPose *)pose API_AVAILABLE(ios(17.5)) {
    touch_pencil_action(pose != nil, pose ? (float)pose.location.x : 0, pose ? (float)pose.location.y : 0);
}
- (void)pencilInteraction:(UIPencilInteraction *)interaction
        didReceiveSqueeze:(UIPencilInteractionSqueeze *)squeeze API_AVAILABLE(ios(17.5)) {
    if (squeeze.phase == UIPencilInteractionPhaseEnded) [self report:squeeze.hoverPose];
}
- (void)pencilInteraction:(UIPencilInteraction *)interaction
            didReceiveTap:(UIPencilInteractionTap *)tap API_AVAILABLE(ios(17.5)) {
    [self report:tap.hoverPose];
}
@end

/* SDL can swap the root view when a renderer claims the window, taking any
   interaction on the old view with it, so this is re-checked every pump. */
static void install_pencil(void) {
    if (!window) return;
    UIWindow *ui = (__bridge UIWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                                SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
    UIView *view = ui.rootViewController.view ?: ui;
    if (!view) return;
    static AoePencilDelegate *delegate;
    static UIPencilInteraction *interaction;
    if (interaction && interaction.view == view) return;
    if (!interaction) {
        delegate = [AoePencilDelegate new];
        interaction = [[UIPencilInteraction alloc] init];
        interaction.delegate = delegate;
    }
    [interaction.view removeInteraction:interaction];
    [view addInteraction:interaction];
}

void platform_window_created(SDL_Window *w) {
    window = w;
    install_pencil();
}

/* The on-screen keyboard comes up only while one of the game's text fields
   (player name, chat) has focus; SDL slides the game up so the field stays
   visible above it. */
void platform_pump(const SDL_Rect *text_field) {
    install_pencil();
    if (!window) return;
    if (text_field) SDL_SetTextInputArea(window, text_field, 0);
    if ((text_field != NULL) == text_input_on) return;
    text_input_on = text_field != NULL;
    if (text_input_on) SDL_StartTextInput(window);
    else SDL_StopTextInput(window);
}
