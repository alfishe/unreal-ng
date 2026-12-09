/// @file unrealng_embed.h
/// @brief The C interface a native host app (the iOS client) drives the emulator core through: one process-wide init,
/// emulator instances, the presented frame, pulled audio and ZX keys. The automation planes (WebAPI, MCP, CLI) run
/// inside the host process like in unreal-qt.

#ifndef UNREALNG_EMBED_H
#define UNREALNG_EMBED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_EXPORT __attribute__((visibility("default")))

typedef struct app_emulator app_emulator;

typedef enum
{
    APP_OK = 0,
    APP_ERR_ARG = 1,       ///< a null or unknown argument
    APP_ERR_STATE = 2,     ///< not initialized, no instance, or the instance refused
    APP_ERR_INTERNAL = 3,  ///< the core failed (the log says why)
} app_result;

typedef struct
{
    const char* resource_root;  ///< read-only data: rom/, configs/ ... (the app bundle's data folder)
    const char* writable_root;  ///< settings, uploads, screenshots, recordings
    uint16_t webapi_port;       ///< 0 = UNREAL_WEBAPI_PORT or 8090
    uint16_t cli_port;          ///< 0 = UNREAL_CLI_PORT or 8765
    int automation;             ///< nonzero starts the automation planes (WebAPI, MCP, CLI ...)
} app_init_params;

/// Once per process, before any instance
APP_EXPORT app_result app_init(const app_init_params* params);
APP_EXPORT void app_shutdown(void);

/// model: a model short name ("PENTAGON", "48K", "TSL" ...; NULL = PENTAGON); symbolic_id: the name automation shows
APP_EXPORT app_result app_create(const char* model, const char* symbolic_id, app_emulator** out);
/// Runs the instance on its own thread (it paces itself to the audio pulled through app_audio_pull_f32) and unmutes it
APP_EXPORT app_result app_start(app_emulator* emu);
APP_EXPORT void app_destroy(app_emulator* emu);
/// The instance's id as the automation planes know it
APP_EXPORT app_result app_emulator_id(app_emulator* emu, char* out, size_t out_size);

/// The presented frame (any thread): its size and the steady-clock time (us) of the newest latch, to skip copies
/// when nothing new was latched
APP_EXPORT app_result app_frame_info(app_emulator* emu, uint16_t* width, uint16_t* height, uint64_t* latch_us);
/// The frame due now (A/V synced), RGBA8 rows packed at width * 4 bytes; width / height receive its size (it is the
/// frame's own, latched with its pixels). APP_ERR_STATE with the size set when dst is too small (a video mode just
/// changed: grow the buffer and copy again)
APP_EXPORT app_result app_copy_frame(app_emulator* emu, void* dst_rgba8, size_t dst_size, uint16_t* width,
                                     uint16_t* height);

/// Pulled audio: the host's render callback asks for frames at device_rate; the core resamples to it and paces the
/// machine by how full the queue is
APP_EXPORT app_result app_audio_attach_pull(app_emulator* emu, uint32_t device_rate);
/// Interleaved stereo float; returns the frames that were queued (the rest is silence)
APP_EXPORT size_t app_audio_pull_f32(app_emulator* emu, float* interleaved, size_t frames);
/// 0 detaches the producer (the app in the background: the machine then runs on its own clock), 1 attaches it again
APP_EXPORT void app_audio_set_active(app_emulator* emu, int active);

/// ZX keys by name ("a", "enter", "caps", "symbol", "space" ...: the names of the WebAPI keyboard routes)
APP_EXPORT app_result app_keyboard_press(app_emulator* emu, const char* key_name);
APP_EXPORT app_result app_keyboard_release(app_emulator* emu, const char* key_name);
APP_EXPORT app_result app_keyboard_release_all(app_emulator* emu);

/// Host game controllers (GameController on iOS): they start with app_init and drive the instance app_create made
/// last (its joystick connector by the built-in profiles). Returns how many pads are connected; their names, one per
/// line, into names when it is not NULL
APP_EXPORT int app_controllers(char* names, size_t size);
/// The app is in the foreground (1) or not (0): the game haptics play only in the foreground
APP_EXPORT void app_controllers_set_active(int active);

/// "<version> (<branch>@<commit>)"
APP_EXPORT const char* app_version(void);

#ifdef __cplusplus
}
#endif

#endif  // UNREALNG_EMBED_H
