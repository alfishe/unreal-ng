#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface UNGBridge : NSObject

@property (nonatomic, readonly) BOOL isInitialized;
@property (nonatomic, readonly, nullable) NSString *localIPAddress;
@property (nonatomic, readonly) uint16_t webApiPort;
@property (nonatomic, readonly) uint16_t cliPort;
@property (nonatomic, readonly) NSString *coreVersion;
/// The connected game controllers' names (app_controllers), in connection order
@property (nonatomic, readonly) NSArray<NSString *> *controllers;

+ (instancetype)sharedBridge;

- (BOOL)startSystemWithResourceRoot:(NSString *)resourceRoot
                          writableRoot:(NSString *)writableRoot
                             webApiPort:(uint16_t)webApiPort
                                cliPort:(uint16_t)cliPort;
- (void)shutdownSystem;

- (BOOL)createEmulatorWithModel:(NSString *)model symbolicId:(NSString *)symbolicId;
- (BOOL)startEmulator;
- (void)destroyEmulator;

- (BOOL)getFrameWidth:(uint16_t *)width height:(uint16_t *)height latchTimestampUs:(uint64_t *)latchTs;
/// Copies the frame due now; width / height receive its own size. NO with the size set when the buffer is too small
- (BOOL)copyFrameToBuffer:(void *)buffer size:(size_t)size width:(uint16_t *)width height:(uint16_t *)height;

- (BOOL)attachAudioPullWithSampleRate:(uint32_t)sampleRate;
- (size_t)pullAudioF32:(float *)buffer frames:(size_t)frames;
- (void)setAudioActive:(BOOL)active;
/// The scene is active: the game controllers' haptics play only then
- (void)setControllersActive:(BOOL)active;

- (BOOL)pressKey:(NSString *)keyName;
- (BOOL)releaseKey:(NSString *)keyName;
- (void)releaseAllKeys;

@end

NS_ASSUME_NONNULL_END
