#pragma once

// The core smart tools, one source each so they compile in parallel (one file of 10 000 lines took 70 s and more):
//   mcp-tools-emulator.cpp    emulator_manage, load_software
//   mcp-tools-control.cpp     control_execution
//   mcp-tools-inspect.cpp     inspect_state
//   mcp-tools-input.cpp       type_input, mouse_input, joystick_input
//   mcp-tools-timetravel.cpp  time_travel
//   mcp-tools-memory.cpp      memory_access, rzx_playback, companion_manage
// BuildFullRegistry (mcp-tools.cpp) composes them. Internal to the MCP core: the tests reach the tools through the
// registry, not through this header.

#include "mcp-tools.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mcp
{

void RegisterEmulatorManage(ToolRegistry& registry);
void RegisterLoadSoftware(ToolRegistry& registry);
void RegisterControlExecution(ToolRegistry& registry);
void RegisterInspectState(ToolRegistry& registry);
void RegisterTypeInput(ToolRegistry& registry);
void RegisterMouseInput(ToolRegistry& registry);
void RegisterJoystickInput(ToolRegistry& registry);
void RegisterTimeTravel(ToolRegistry& registry);
void RegisterMemoryAccess(ToolRegistry& registry);
void RegisterRzxPlayback(ToolRegistry& registry);
void RegisterCompanionManage(ToolRegistry& registry);

/// Shared between the tools

/// A local file of at most 4 MB into `content` (load_software, memory_access load); false when it cannot be read
bool TryReadLocalFile(const std::string& path, std::vector<uint8_t>& content);

/// The file name of a path, either separator
std::string ExtractFilename(const std::string& path);

/// The TTD text of GET /ttd/status and /ttd/file-info (time_travel's actions and inspect_state's 'ttd' aspect)
std::string FormatTtdFileInfo(const Json::Value& info);
std::string DescribeJournalSegments(const Json::Value& status);
std::string FormatTtdStatus(const Json::Value& status);

/// Like ForwardCall, but the text summary is built from the 2xx body (time_travel, rzx_playback)
void CallAndSummarize(const std::string& method, const std::string& path, const Json::Value* body, IApiCaller& caller,
                      std::function<std::string(const Json::Value&)> summarize, ToolCallback done);

} // namespace mcp
