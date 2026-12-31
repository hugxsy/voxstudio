// Vox Studio - point d'entrée macOS (Cocoa + Metal)
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <AVFoundation/AVFoundation.h>
#include "imgui.h"
#include "imgui_impl_metal.h"
#include "imgui_impl_osx.h"
#include "ui.h"
#include "updater.h"

@interface VoxViewController : NSViewController <MTKViewDelegate>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, strong) id<MTLCommandQueue> queue;
@property (nonatomic, assign) App* app;
@end

@implementation VoxViewController

- (instancetype)init {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        _device = MTLCreateSystemDefaultDevice();
        _queue = [_device newCommandQueue];
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        CGFloat scale = NSScreen.mainScreen.backingScaleFactor ?: 2.0;
        uiSetup(1.0f, (float)scale);   // points macOS ; polices rendues à la densité de l'écran
        ImGui_ImplMetal_Init(_device);
    }
    return self;
}

- (void)loadView {
    MTKView* v = [[MTKView alloc] initWithFrame:NSMakeRect(0, 0, 1400, 900) device:self.device];
    v.clearColor = MTLClearColorMake(0, 0, 0, 1);
    v.preferredFramesPerSecond = 60;
    self.view = v;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    MTKView* v = (MTKView*)self.view;
    v.delegate = self;
    ImGui_ImplOSX_Init(self.view);
}

- (void)drawInMTKView:(MTKView*)view {
    if (!self.app) return;
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)view.bounds.size.width, (float)view.bounds.size.height);
    CGFloat fb = view.window.screen.backingScaleFactor ?: NSScreen.mainScreen.backingScaleFactor;
    io.DisplayFramebufferScale = ImVec2((float)fb, (float)fb);

    id<MTLCommandBuffer> cb = [self.queue commandBuffer];
    MTLRenderPassDescriptor* rp = view.currentRenderPassDescriptor;
    if (!rp) { [cb commit]; return; }
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;

    ImGui_ImplMetal_NewFrame(rp);
    ImGui_ImplOSX_NewFrame(view);
    ImGui::NewFrame();
    appDraw(self.app);
    ImGui::Render();

    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cb, enc);
    [enc endEncoding];
    [cb presentDrawable:view.currentDrawable];
    [cb commit];
}

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size {}

@end

@interface VoxAppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow* window;
@property (nonatomic, strong) VoxViewController* controller;
@property (nonatomic, strong) NSTimer* timer;
@property (nonatomic, strong) id<NSObject> activity;
@end

@implementation VoxAppDelegate

// Fermer la fenêtre ne quitte pas : Vox Studio continue de traiter la voix et de basculer les sorties en arrière-plan.
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender { return NO; }
- (BOOL)windowShouldClose:(NSWindow*)w { [w orderOut:nil]; return NO; }
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible {
    if (!visible) [self.window makeKeyAndOrderFront:nil];
    return YES;
}
- (void)tick {
    App* a = self.controller.app;
    if (!a) return;
    // fenêtre invisible : inutile de dessiner
    BOOL shown = self.window.visible && (self.window.occlusionState & NSWindowOcclusionStateVisible);
    MTKView* mv = (MTKView*)self.controller.view;
    if (mv.paused == shown) mv.paused = !shown;
    appTick(a);
    if (appWantsRelaunch(a)) {
        appPrepareExit(a);
        appRelaunch(a);
        exit(0);   // fermeture immédiate : l'ancienne version ne doit plus rien traiter
    }
}

- (void)buildMenu {
    NSMenu* bar = [[NSMenu alloc] init];
    NSMenuItem* appItem = [[NSMenuItem alloc] init];
    [bar addItem:appItem];
    NSMenu* appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"Masquer Vox Studio" action:@selector(hide:) keyEquivalent:@"h"];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Quitter Vox Studio" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = appMenu;
    NSMenuItem* winItem = [[NSMenuItem alloc] init];
    [bar addItem:winItem];
    NSMenu* winMenu = [[NSMenu alloc] initWithTitle:@"Fenêtre"];
    [winMenu addItemWithTitle:@"Afficher Vox Studio" action:@selector(showMain:) keyEquivalent:@"0"];
    [winMenu addItemWithTitle:@"Réduire" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [winMenu addItemWithTitle:@"Fermer" action:@selector(performClose:) keyEquivalent:@"w"];
    winItem.submenu = winMenu;
    NSApp.mainMenu = bar;
}

- (void)showMain:(id)sender { [self.window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES]; }

- (void)applicationDidFinishLaunching:(NSNotification*)n {
    Updater::cleanupOld();
    [self buildMenu];
    self.controller = [[VoxViewController alloc] init];
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1400, 900)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"Vox Studio";
    self.window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    self.window.backgroundColor = NSColor.blackColor;
    self.window.titlebarAppearsTransparent = YES;
    self.window.minSize = NSMakeSize(1100, 700);
    self.window.contentViewController = self.controller;
    self.window.delegate = self;
    self.window.releasedWhenClosed = NO;
    [self.window setContentSize:NSMakeSize(1400, 900)];
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    // Audio en temps réel : macOS ne doit pas ralentir l'app en arrière-plan (App Nap)
    self.activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                                                                 reason:@"Traitement audio en temps réel"];

    // Accès au micro : on le demande avant de démarrer la voix, sinon macOS fournit du silence
    VoxViewController* c = self.controller;
    self.timer = [NSTimer scheduledTimerWithTimeInterval:0.25 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
        dispatch_async(dispatch_get_main_queue(), ^{ c.app = appCreate(); });
    }];
}

- (void)applicationWillTerminate:(NSNotification*)n {
    if (self.controller.app) { appDestroy(self.controller.app); self.controller.app = nullptr; }
}

@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        VoxAppDelegate* d = [[VoxAppDelegate alloc] init];
        app.delegate = d;
        [app run];
    }
    return 0;
}
