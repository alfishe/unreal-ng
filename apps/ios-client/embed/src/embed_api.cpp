#include "unrealng_embed.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "common/filehelper.h"
#include "common/logger.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "embed_audio.h"
#include "embed_controllers.h"
#include "emulator/buildinfo.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/video/screen.h"

#ifdef ENABLE_AUTOMATION
#include "automation.h"
#endif

struct app_emulator
{
    std::mutex mutex;   // the host's calls (UI thread, display link); the audio pull does not take it
    std::shared_ptr<Emulator> emulator;
    EmbedAudio audio;
    FrameSnapshot frame;   // reused: its pixel buffer keeps its capacity
};

namespace
{
bool g_initialized = false;
bool g_automation = false;

Screen* ScreenOf(const app_emulator* emu)
{
    if (!emu || !emu->emulator || !emu->emulator->GetContext())
        return nullptr;
    return emu->emulator->GetContext()->pScreen;
}

app_result PostKey(app_emulator* emu, const char* keyName, bool pressed)
{
    if (!emu || !keyName || keyName[0] == '\0')
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    if (!emu->emulator)
        return APP_ERR_STATE;
    const ZXKeysEnum key = DebugKeyboardManager::ResolveKeyName(keyName);
    if (key == ZXKEY_NONE)
        return APP_ERR_ARG;
    MessageCenter::DefaultMessageCenter().Post(
        pressed ? MC_KEY_PRESSED : MC_KEY_RELEASED,
        new KeyboardEvent(static_cast<uint8_t>(key), pressed ? KEY_PRESSED : KEY_RELEASED, emu->emulator->GetId()));
    return APP_OK;
}
}  // namespace

app_result app_init(const app_init_params* params)
{
    if (!params)
        return APP_ERR_ARG;
    if (g_initialized)
        return APP_OK;
    if (params->resource_root && params->resource_root[0] != '\0')
        FileHelper::SetResourcesPathOverride(params->resource_root);
    if (params->writable_root && params->writable_root[0] != '\0')
        FileHelper::SetWritablePathOverride(params->writable_root);
    // The planes read their ports from the environment (docs/emulator/environment-variables.md)
    if (params->webapi_port != 0)
        setenv("UNREAL_WEBAPI_PORT", std::to_string(params->webapi_port).c_str(), 1);
    if (params->cli_port != 0)
        setenv("UNREAL_CLI_PORT", std::to_string(params->cli_port).c_str(), 1);
#ifdef ENABLE_AUTOMATION
    if (params->automation)
    {
        if (!Automation::GetInstance().start())
            LOGWARNING("app_init - an automation module did not start (a port taken?)");
        g_automation = true;   // stopped at shutdown even when a module failed
    }
#endif
    // The host's game controllers (GameController on iOS) drive the instance app_create binds
    EmbedControllers::Instance().Start(FileHelper::GetResourcesPath(),
                                       params->writable_root ? params->writable_root : "");
    g_initialized = true;
    return APP_OK;
}

void app_shutdown(void)
{
    if (!g_initialized)
        return;
#ifdef ENABLE_AUTOMATION
    if (g_automation)
        Automation::GetInstance().stop();
#endif
    g_automation = false;
    EmbedControllers::Instance().Stop();
    EmulatorManager::GetInstance()->ShutdownAllEmulators();
    g_initialized = false;
}

app_result app_create(const char* model, const char* symbolic_id, app_emulator** out)
{
    if (!out)
        return APP_ERR_ARG;
    *out = nullptr;
    if (!g_initialized)
        return APP_ERR_STATE;
    const std::string modelName = model && model[0] != '\0' ? model : "PENTAGON";
    const std::string symbolic = symbolic_id && symbolic_id[0] != '\0' ? symbolic_id : "ios";
    std::string error;
    std::shared_ptr<Emulator> emulator =
        EmulatorManager::GetInstance()->CreateEmulatorWithModel(symbolic, modelName, LoggerLevel::LogWarning, &error);
    if (!emulator)
    {
        LOGERROR("app_create - model %s: %s", modelName.c_str(), error.c_str());
        return APP_ERR_INTERNAL;
    }
    EmbedControllers::Instance().Bind(emulator);
    auto* wrapper = new app_emulator();
    wrapper->emulator = std::move(emulator);
    *out = wrapper;
    return APP_OK;
}

app_result app_start(app_emulator* emu)
{
    if (!emu)
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    if (!emu->emulator)
        return APP_ERR_STATE;
    emu->emulator->SetHostAudioMuted(false);   // an instance starts muted; this app is its front-end
    emu->emulator->StartAsync();
    return APP_OK;
}

void app_destroy(app_emulator* emu)
{
    if (!emu)
        return;
    std::shared_ptr<Emulator> emulator;
    {
        std::lock_guard<std::mutex> lock(emu->mutex);
        emu->audio.Detach();
        emulator = std::move(emu->emulator);
    }
    if (emulator)
    {
        EmbedControllers::Instance().Unbind(emulator.get());
        EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetId());
    }
    delete emu;
}

app_result app_emulator_id(app_emulator* emu, char* out, size_t out_size)
{
    if (!emu || !out || out_size == 0)
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    if (!emu->emulator)
        return APP_ERR_STATE;
    std::snprintf(out, out_size, "%s", emu->emulator->GetId().c_str());
    return APP_OK;
}

app_result app_frame_info(app_emulator* emu, uint16_t* width, uint16_t* height, uint64_t* latch_us)
{
    if (!emu)
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    Screen* screen = ScreenOf(emu);
    if (!screen)
        return APP_ERR_STATE;
    const FramebufferDescriptor& fb = screen->GetFramebufferDescriptor();
    if (width)
        *width = static_cast<uint16_t>(fb.width);
    if (height)
        *height = static_cast<uint16_t>(fb.height);
    if (latch_us)
        *latch_us = screen->GetLastLatchTimestampUs();
    return APP_OK;
}

app_result app_copy_frame(app_emulator* emu, void* dst_rgba8, size_t dst_size, uint16_t* width, uint16_t* height)
{
    if (!emu || !dst_rgba8)
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    Screen* screen = ScreenOf(emu);
    if (!screen || !screen->SnapshotPresented(emu->frame))
        return APP_ERR_STATE;
    const PictureGeometry& g = emu->frame.geometry;
    if (width)
        *width = g.width;
    if (height)
        *height = g.height;
    const size_t row = static_cast<size_t>(g.width) * 4;
    const size_t stride = g.stride ? g.stride : row;
    if (g.width == 0 || g.height == 0 || stride < row || emu->frame.pixels.size() < stride * g.height)
        return APP_ERR_INTERNAL;
    if (dst_size < row * g.height)
        return APP_ERR_STATE;
    auto* dst = static_cast<uint8_t*>(dst_rgba8);
    for (size_t y = 0; y < g.height; ++y)
        std::memcpy(dst + y * row, emu->frame.pixels.data() + y * stride, row);
    return APP_OK;
}

app_result app_audio_attach_pull(app_emulator* emu, uint32_t device_rate)
{
    if (!emu || device_rate == 0)
        return APP_ERR_ARG;
    std::lock_guard<std::mutex> lock(emu->mutex);
    if (!emu->emulator)
        return APP_ERR_STATE;
    return emu->audio.Attach(emu->emulator.get(), device_rate) ? APP_OK : APP_ERR_INTERNAL;
}

size_t app_audio_pull_f32(app_emulator* emu, float* interleaved, size_t frames)
{
    // The host's audio thread: lock-free (the ring is single producer, single consumer)
    return emu ? emu->audio.PullF32(interleaved, frames) : 0;
}

void app_audio_set_active(app_emulator* emu, int active)
{
    if (!emu)
        return;
    std::lock_guard<std::mutex> lock(emu->mutex);
    emu->audio.SetActive(active != 0);
}

app_result app_keyboard_press(app_emulator* emu, const char* key_name)
{
    return PostKey(emu, key_name, true);
}

app_result app_keyboard_release(app_emulator* emu, const char* key_name)
{
    return PostKey(emu, key_name, false);
}

app_result app_keyboard_release_all(app_emulator* emu)
{
    if (!emu)
        return APP_ERR_ARG;
    for (const std::string& name : DebugKeyboardManager::GetAllKeyNames())
        if (DebugKeyboardManager::ResolveKeyName(name) != ZXKEY_NONE)
            PostKey(emu, name.c_str(), false);
    return APP_OK;
}

int app_controllers(char* names, size_t size)
{
    const std::vector<std::string> pads = EmbedControllers::Instance().DeviceNames();
    if (names && size > 0)
    {
        std::string joined;
        for (const std::string& name : pads)
            joined += (joined.empty() ? "" : "\n") + name;
        std::snprintf(names, size, "%s", joined.c_str());
    }
    return static_cast<int>(pads.size());
}

void app_controllers_set_active(int active)
{
    EmbedControllers::Instance().SetActive(active != 0);
}

const char* app_version(void)
{
    static const std::string version =
        std::string(buildinfo::kVersion) + " (" + buildinfo::kGitBranch + "@" + buildinfo::kGitCommit + ")";
    return version.c_str();
}
