// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Helper Process CefApp

#include "app/recorder_app_helper.h"

#include "include/cef_command_line.h"

namespace cef_recorder {

void RecorderAppHelper::OnBeforeCommandLineProcessing(
    const CefString& process_type,
    CefRefPtr<CefCommandLine> command_line) {
    // Always disable GPU for deterministic software rendering
    command_line->AppendSwitch("disable-gpu");
    command_line->AppendSwitch("disable-gpu-compositing");

    // Disable sandbox for local file access
    command_line->AppendSwitch("no-sandbox");
}

}  // namespace cef_recorder
