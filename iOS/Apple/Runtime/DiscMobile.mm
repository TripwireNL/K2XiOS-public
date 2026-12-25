#import <AVFAudio/AVFAudio.h>
#import <GameController/GameController.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>
#include "MacWindow.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mach/mach.h>
#include <os/proc.h>
#include <pthread.h>
#include <unistd.h>

extern "C" void setLocalPadState(uint16_t buttons, uint8_t rightX, uint8_t rightY,
                                 uint8_t leftX, uint8_t leftY, uint8_t leftTrigger, uint8_t rightTrigger);
extern "C" int runDiscGame(const char* elf, const char* disc);

@interface DiscSurface : UIView
@end
@implementation DiscSurface
+ (Class)layerClass { return CAMetalLayer.class; }
- (void)layoutSubviews {
    [super layoutSubviews];
    auto* layer = (CAMetalLayer*)self.layer;
    const CGSize size = self.bounds.size;
    const CGFloat screenScale = self.window.screen.scale;
    if (size.width <= 0 || size.height <= 0 || screenScale <= 0) return;
    // Let Core Animation upscale the 720p game picture to the device display.
    // Keep the full view aspect ratio so the renderer can still letterbox it.
    const CGFloat scale = std::min(screenScale, std::max(1280 / size.width, 720 / size.height));
    layer.contentsScale = screenScale;
    layer.drawableSize = CGSizeMake(std::round(size.width * scale), std::round(size.height * scale));
}
@end

@interface DiscStick : UIView
@property(nonatomic, copy) void (^changed)(CGPoint position);
@end

@implementation DiscStick {
    CALayer* _knob;
    CGPoint _position;
}
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    self.backgroundColor = [UIColor colorWithWhite:0 alpha:0.60];
    self.layer.borderColor = [UIColor colorWithWhite:1 alpha:0.6].CGColor;
    self.layer.borderWidth = 1;
    self.isAccessibilityElement = YES;
    self.accessibilityTraits = UIAccessibilityTraitAllowsDirectInteraction;
    _knob = [CALayer layer];
    _knob.bounds = CGRectMake(0, 0, 32, 32);
    _knob.cornerRadius = 16;
    _knob.backgroundColor = [UIColor colorWithWhite:1 alpha:0.65].CGColor;
    [self.layer addSublayer:_knob];
    return self;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    self.layer.cornerRadius = CGRectGetWidth(self.bounds) / 2;
    [self positionKnob];
}
- (void)positionKnob {
    const CGFloat travel = (CGRectGetWidth(self.bounds) - CGRectGetWidth(_knob.bounds)) / 2;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _knob.position = CGPointMake(CGRectGetMidX(self.bounds) + _position.x * travel,
                                 CGRectGetMidY(self.bounds) + _position.y * travel);
    [CATransaction commit];
}
- (void)reportTouch:(UITouch*)touch {
    _position = CGPointZero;
    if (touch) {
        const CGPoint point = [touch locationInView:self];
        const CGFloat x = point.x - CGRectGetMidX(self.bounds);
        const CGFloat y = point.y - CGRectGetMidY(self.bounds);
        const CGFloat radius = std::max(CGRectGetWidth(self.bounds) * 0.38, std::hypot(x, y));
        _position = CGPointMake(x / radius, y / radius);
    }
    [self positionKnob];
    if (self.changed) self.changed(_position);
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self reportTouch:touches.anyObject]; }
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self reportTouch:touches.anyObject]; }
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self reportTouch:nil]; }
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self reportTouch:nil]; }
@end

namespace {
CAMetalLayer* presentationLayer;

enum PadButton : uint16_t {
    PadSelect = 0x0001, PadL3 = 0x0002, PadR3 = 0x0004, PadStart = 0x0008,
    PadUp = 0x0010, PadRight = 0x0020, PadDown = 0x0040, PadLeft = 0x0080,
    PadL2 = 0x0100, PadR2 = 0x0200, PadL1 = 0x0400, PadR1 = 0x0800,
    PadTriangle = 0x1000, PadCircle = 0x2000, PadCross = 0x4000, PadSquare = 0x8000,
};

uint8_t padAxis(CGFloat value) {
    value = std::clamp<CGFloat>(value, -1, 1);
    return static_cast<uint8_t>(std::lround(128 + value * (value < 0 ? 128 : 127)));
}

uint8_t padPressure(float value) {
    return static_cast<uint8_t>(std::lround(std::clamp(value, 0.f, 1.f) * 255));
}

struct DiscPaths {
    NSURL* __strong root;
    NSURL* __strong elf;
    NSURL* __strong profile;
    NSURL* __strong log;
};

void configureAudioSession() {
    AVAudioSession* session = AVAudioSession.sharedInstance;
    NSError* error = nil;
    if (![session setCategory:AVAudioSessionCategoryPlayback
                 withOptions:AVAudioSessionCategoryOptionMixWithOthers error:&error] ||
        ![session setActive:YES error:&error]) {
        fprintf(stderr, "audio: iOS playback session failed: %s (%ld)\n",
                error.domain.UTF8String, (long)error.code);
        return;
    }
    for (AVAudioSessionPortDescription* output in session.currentRoute.outputs) {
        fprintf(stderr, "audio: iOS output %s, volume %.2f\n",
                output.portType.UTF8String, session.outputVolume);
    }
}

void traceMemory() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) == KERN_SUCCESS && count >= TASK_VM_INFO_REV1_COUNT) {
        fprintf(stderr, "memory: footprint %llu MiB, available %zu MiB\n",
                static_cast<unsigned long long>(info.phys_footprint >> 20),
                os_proc_available_memory() >> 20);
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                   dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ traceMemory(); });
}

void* boot(void* argument) {
    @autoreleasepool {
        auto* paths = static_cast<DiscPaths*>(argument);
        if (!freopen(paths->log.fileSystemRepresentation, "w", stderr) ||
            chdir(paths->profile.fileSystemRepresentation) != 0) {
            NSLog(@"Cannot open the disc runtime log or working directory");
            delete paths;
            return nullptr;
        }
        setvbuf(stderr, nullptr, _IOLBF, 0);
        if (getenv("K2X_TRACE_MEMORY")) traceMemory();
        configureAudioSession();
        const int result = runDiscGame(paths->elf.fileSystemRepresentation,
                                       paths->root.fileSystemRepresentation);
        delete paths;
        NSLog(@"Disc runtime returned %d", result);
        return nullptr;
    }
}
}

// The shared Vulkan bridge requests the view's Metal layer on both platforms.
const void* createMacLayer() { return (__bridge const void*)presentationLayer; }
void pumpMacWindow() {}

@interface DiscViewController : UIViewController
- (void)setSceneActive:(BOOL)active;
@end

@implementation DiscViewController {
    BOOL _began;
    BOOL _running;
    BOOL _sceneActive;
    BOOL _usingGameController;
    uint16_t _buttons;
    CGPoint _move;
    CGPoint _look;
    NSArray<UIView*>* _touchControls;
    GCController* _gameController;
}
- (void)resetPad {
    _buttons = 0;
    _move = _look = CGPointZero;
    setLocalPadState(0, 128, 128, 128, 128, 0, 0);
}
- (void)showTouchControls {
    if (!_usingGameController) return;
    _usingGameController = NO;
    [self resetPad];
    for (UIView* control in _touchControls) control.hidden = NO;
}
- (void)publishGamepad:(GCExtendedGamepad*)pad {
    if (!_sceneActive || pad != _gameController.extendedGamepad) return;
    const auto button = [](GCControllerButtonInput* input, PadButton bit) {
        return input.pressed ? uint16_t(bit) : uint16_t(0);
    };
    const uint16_t buttons = button(pad.buttonOptions, PadSelect) | button(pad.buttonMenu, PadStart) |
        button(pad.leftThumbstickButton, PadL3) | button(pad.rightThumbstickButton, PadR3) |
        button(pad.dpad.up, PadUp) | button(pad.dpad.right, PadRight) |
        button(pad.dpad.down, PadDown) | button(pad.dpad.left, PadLeft) |
        button(pad.leftTrigger, PadL2) | button(pad.rightTrigger, PadR2) |
        button(pad.leftShoulder, PadL1) | button(pad.rightShoulder, PadR1) |
        button(pad.buttonY, PadTriangle) | button(pad.buttonB, PadCircle) |
        button(pad.buttonA, PadCross) | button(pad.buttonX, PadSquare);
    const float rightX = pad.rightThumbstick.xAxis.value, rightY = pad.rightThumbstick.yAxis.value;
    const float leftX = pad.leftThumbstick.xAxis.value, leftY = pad.leftThumbstick.yAxis.value;
    const float leftTrigger = pad.leftTrigger.value, rightTrigger = pad.rightTrigger.value;
    if (!_usingGameController) {
        const float activity = std::max({std::hypot(rightX, rightY), std::hypot(leftX, leftY), leftTrigger, rightTrigger});
        if (!buttons && activity < 0.12f) return;
        _usingGameController = YES;
        [self resetPad];
        for (UIView* control in _touchControls) control.hidden = YES;
    }
    setLocalPadState(buttons, padAxis(rightX), padAxis(-rightY), padAxis(leftX), padAxis(-leftY),
                     padPressure(leftTrigger), padPressure(rightTrigger));
}
- (void)refreshGameController {
    NSArray<GCController*>* connected = GCController.controllers;
    GCController* next = _gameController && [connected containsObject:_gameController] ? _gameController : nil;
    if (!next) {
        for (GCController* candidate in connected) {
            if (candidate.extendedGamepad) {
                next = candidate;
                break;
            }
        }
    }
    if (_gameController == next) return;
    _gameController.extendedGamepad.valueChangedHandler = nil;
    _gameController = next;
    [self showTouchControls];
    if (next) {
        next.handlerQueue = dispatch_get_main_queue();
        __weak DiscViewController* controller = self;
        next.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad* pad, GCControllerElement*) {
            [controller publishGamepad:pad];
        };
        fprintf(stderr, "PAD game controller connected: %s\n", (next.vendorName ?: @"Extended gamepad").UTF8String);
        [self publishGamepad:next.extendedGamepad];
    } else {
        fprintf(stderr, "PAD game controller disconnected\n");
    }
}
- (void)gameControllersChanged:(NSNotification*)notification {
    dispatch_async(dispatch_get_main_queue(), ^{ [self refreshGameController]; });
}
- (void)dealloc {
    _gameController.extendedGamepad.valueChangedHandler = nil;
    [NSNotificationCenter.defaultCenter removeObserver:self];
}
- (void)setSceneActive:(BOOL)active {
    _sceneActive = active;
    UIApplication.sharedApplication.idleTimerDisabled = active && _running;
    if (!_running) return;
    if (!active) [self resetPad];
    if (active && _gameController) [self publishGamepad:_gameController.extendedGamepad];
}
- (void)publishTouchPad {
    setLocalPadState(_buttons, padAxis(_look.x), padAxis(_look.y), padAxis(_move.x), padAxis(_move.y),
                     (_buttons & PadL2) ? 255 : 0, (_buttons & PadR2) ? 255 : 0);
}
- (void)startGameControllerObservation {
    for (NSNotificationName name in @[GCControllerDidConnectNotification, GCControllerDidDisconnectNotification]) {
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(gameControllersChanged:)
                                                   name:name object:nil];
    }
    [self refreshGameController];
}
- (BOOL)canBecomeFirstResponder { return YES; }
- (void)updateButton:(uint16_t)button down:(BOOL)down {
    if (!_sceneActive || _usingGameController) return;
    if (down) _buttons |= button;
    else _buttons &= ~button;
    [self publishTouchPad];
}
- (void)pressButton:(uint16_t)button {
    [self updateButton:button down:YES];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 160 * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{
        [self updateButton:button down:NO];
    });
}

- (void)addStickTo:(UIStackView*)row label:(NSString*)label isLook:(BOOL)isLook {
    DiscStick* stick = [[DiscStick alloc] initWithFrame:CGRectZero];
    stick.accessibilityLabel = label;
    __weak DiscViewController* controller = self;
    stick.changed = ^(CGPoint position) { [controller updateStick:position isLook:isLook]; };
    [row addArrangedSubview:stick];
    [NSLayoutConstraint activateConstraints:@[
        [stick.widthAnchor constraintEqualToConstant:84],
        [stick.heightAnchor constraintEqualToConstant:84]
    ]];
}

- (void)updateStick:(CGPoint)position isLook:(BOOL)isLook {
    if (!_sceneActive || _usingGameController) return;
    if (isLook) _look = position;
    else _move = position;
    [self publishTouchPad];
}

- (UIButton*)control:(NSString*)label bit:(uint16_t)bit held:(BOOL)held {
    UIButtonConfiguration* config = UIButtonConfiguration.grayButtonConfiguration;
    config.title = label;
    config.baseForegroundColor = UIColor.whiteColor;
    config.baseBackgroundColor = [UIColor colorWithWhite:0 alpha:0.66];
    __weak DiscViewController* controller = self;
    UIAction* press = [UIAction actionWithHandler:^(__kindof UIAction*) { [controller pressButton:bit]; }];
    if (!held) return [UIButton buttonWithConfiguration:config primaryAction:press];
    UIButton* button = [UIButton buttonWithConfiguration:config primaryAction:nil];
    [button addAction:[UIAction actionWithHandler:^(__kindof UIAction*) {
        [controller updateButton:bit down:YES];
    }] forControlEvents:UIControlEventTouchDown];
    [button addAction:[UIAction actionWithHandler:^(__kindof UIAction*) {
        [controller updateButton:bit down:NO];
    }] forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
    return button;
}

- (void)addControls {
    UIStackView* left = [UIStackView new];
    UIStackView* right = [UIStackView new];
    left.spacing = right.spacing = 8;
    left.translatesAutoresizingMaskIntoConstraints = right.translatesAutoresizingMaskIntoConstraints = NO;
    NSArray<NSString*>* labels = @[@"Left", @"Up", @"Down", @"Right", @"Back", @"Select", @"Start"];
    const PadButton bits[] = {PadLeft, PadUp, PadDown, PadRight, PadCircle, PadCross, PadStart};
    for (NSUInteger i = 0; i < labels.count; ++i) {
        [(i < 4 ? left : right) addArrangedSubview:[self control:labels[i] bit:bits[i] held:NO]];
    }
    UIStackView* movement = [UIStackView new];
    UIStackView* aim = [UIStackView new];
    movement.alignment = aim.alignment = UIStackViewAlignmentCenter;
    movement.spacing = aim.spacing = 8;
    movement.translatesAutoresizingMaskIntoConstraints = aim.translatesAutoresizingMaskIntoConstraints = NO;
    [self addStickTo:movement label:@"Move" isLook:NO];
    [movement addArrangedSubview:[self control:@"L1" bit:PadL1 held:YES]];
    [movement addArrangedSubview:[self control:@"L2" bit:PadL2 held:YES]];
    [movement addArrangedSubview:[self control:@"L3" bit:PadL3 held:NO]];
    [aim addArrangedSubview:[self control:@"△" bit:PadTriangle held:NO]];
    [aim addArrangedSubview:[self control:@"□" bit:PadSquare held:NO]];
    [aim addArrangedSubview:[self control:@"R3" bit:PadR3 held:NO]];
    [aim addArrangedSubview:[self control:@"R2" bit:PadR2 held:YES]];
    [aim addArrangedSubview:[self control:@"R1" bit:PadR1 held:YES]];
    [self addStickTo:aim label:@"Look" isLook:YES];
    _touchControls = @[left, right, movement, aim];
    for (UIView* control in _touchControls) [self.view addSubview:control];
    UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [left.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:12],
        [left.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
        [right.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-12],
        [right.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
        [movement.leadingAnchor constraintEqualToAnchor:left.leadingAnchor],
        [movement.bottomAnchor constraintEqualToAnchor:left.topAnchor constant:-12],
        [aim.trailingAnchor constraintEqualToAnchor:right.trailingAnchor],
        [aim.bottomAnchor constraintEqualToAnchor:right.topAnchor constant:-12]
    ]];
}

- (void)loadView {
    self.view = [DiscSurface new];
    self.view.backgroundColor = UIColor.blackColor;
    auto* reveal = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(showTouchControls)];
    reveal.cancelsTouchesInView = NO;
    [self.view addGestureRecognizer:reveal];
}
- (void)showError:(NSString*)message {
    UILabel* label = [UILabel new];
    label.text = message;
    label.textAlignment = NSTextAlignmentCenter;
    label.numberOfLines = 0;
    label.textColor = UIColor.whiteColor;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:label];
    [NSLayoutConstraint activateConstraints:@[
        [label.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
        [label.leadingAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.leadingAnchor constant:24],
        [label.trailingAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.trailingAnchor constant:-24],
    ]];
}
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (_began) return;
    _began = YES;
    presentationLayer = (CAMetalLayer*)self.view.layer;
    NSFileManager* files = NSFileManager.defaultManager;
    NSURL* documents = [files URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* disc = [documents URLByAppendingPathComponent:@"Disc" isDirectory:YES];
    NSURL* usrdir = [disc URLByAppendingPathComponent:@"PS3_GAME/USRDIR" isDirectory:YES];
    NSURL* elf = [usrdir URLByAppendingPathComponent:@"EBOOT.elf"];
    NSURL* archive = [usrdir URLByAppendingPathComponent:@"data_ps3.psarc"];
    if (![files isReadableFileAtPath:elf.path] || ![files isReadableFileAtPath:archive.path]) {
        [self showError:@"The EU 1.01 disc files are missing from Documents/Disc."];
        return;
    }
    NSURL* profile = [documents URLByAppendingPathComponent:@"DiscProfile" isDirectory:YES];
    if (![files createDirectoryAtURL:profile withIntermediateDirectories:YES attributes:nil error:nil]) {
        [self showError:@"Cannot create the disc profile."];
        return;
    }
    if (!getenv("KZ_PROGRAMS")) {
        NSURL* programs = [documents URLByAppendingPathComponent:@"disc-programs.bin"];
        if ([files isReadableFileAtPath:programs.path]) setenv("KZ_PROGRAMS", programs.fileSystemRepresentation, 0);
    }
    // The EU disc grading shader currently blacks out otherwise lit gameplay.
    if (!getenv("KZ_FX_OFF")) setenv("KZ_FX_OFF", "32", 0);
    setenv("K2X_RENDER_HEIGHT", "540", 0);
    [self addControls];
    [self becomeFirstResponder];
    [self resetPad];
    auto* paths = new DiscPaths{disc, elf, profile, [documents URLByAppendingPathComponent:@"startup.log"]};
    pthread_attr_t attributes;
    const int configured = pthread_attr_init(&attributes);
    int status = configured;
    pthread_t thread;
    if (!status) status = pthread_attr_setstacksize(&attributes, 64u << 20);
    if (!status) status = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (!status) status = pthread_create(&thread, &attributes, boot, paths);
    if (!configured) pthread_attr_destroy(&attributes);
    if (status) {
        delete paths;
        [self showError:@"Cannot start the disc runtime thread."];
        return;
    }
    _running = YES;
    [self setSceneActive:self.view.window.windowScene.activationState == UISceneActivationStateForegroundActive];
    [self startGameControllerObservation];
}
@end

@interface DiscScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@end
@implementation DiscScene
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session
      options:(UISceneConnectionOptions*)options {
    if (![scene isKindOfClass:UIWindowScene.class]) return;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    self.window.rootViewController = [DiscViewController new];
    [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene*)scene {
    [(DiscViewController*)self.window.rootViewController setSceneActive:YES];
}
- (void)sceneWillResignActive:(UIScene*)scene {
    [(DiscViewController*)self.window.rootViewController setSceneActive:NO];
}
@end

@interface DiscDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation DiscDelegate
- (UISceneConfiguration*)application:(UIApplication*)app
    configurationForConnectingSceneSession:(UISceneSession*)session
                                   options:(UISceneConnectionOptions*)options {
    auto* configuration = [[UISceneConfiguration alloc] initWithName:@"Disc" sessionRole:session.role];
    configuration.delegateClass = DiscScene.class;
    return configuration;
}
@end

int main(int argc,char** argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(DiscDelegate.class));
    }
}
