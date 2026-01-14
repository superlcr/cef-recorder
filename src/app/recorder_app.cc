// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - CefApp Implementation

#include "app/recorder_app.h"

#include <iostream>

#include "include/cef_browser.h"
#include "include/cef_command_line.h"
#include "include/wrapper/cef_helpers.h"

#include "app/recorder_client.h"

namespace cef_recorder {

RecorderApp::RecorderApp() = default;

void RecorderApp::SetConfig(const std::string& url,
                            const std::string& output_path,
                            const std::string& metadata_path,
                            int width, int height, int fps,
                            double duration, int max_idle_wait_ms,
                            int device_scale_factor) {
    config_.url = url;
    config_.output_path = output_path;
    config_.metadata_path = metadata_path;
    config_.width = width;
    config_.height = height;
    config_.fps = fps;
    config_.duration = duration;
    config_.max_idle_wait_ms = max_idle_wait_ms;
    config_.device_scale_factor = device_scale_factor;
}

void RecorderApp::OnBeforeCommandLineProcessing(
    const CefString& process_type,
    CefRefPtr<CefCommandLine> command_line) {
    // Always disable GPU for deterministic software rendering
    command_line->AppendSwitch("disable-gpu");
    command_line->AppendSwitch("disable-gpu-compositing");
    command_line->AppendSwitch("disable-software-rasterizer");

    // Disable sandbox for local file access
    command_line->AppendSwitch("no-sandbox");

    // Force the device scale factor
    if (config_.device_scale_factor > 0) {
        command_line->AppendSwitchWithValue(
            "force-device-scale-factor",
            std::to_string(config_.device_scale_factor));
    }

    // For file:// URLs, add necessary flags
    if (config_.url.find("file://") == 0) {
        command_line->AppendSwitch("allow-file-access-from-files");
        command_line->AppendSwitch("disable-web-security");
    }

    // Disable features that might interfere with deterministic rendering
    command_line->AppendSwitch("disable-extensions");
    command_line->AppendSwitch("disable-background-networking");
    command_line->AppendSwitch("disable-sync");
    command_line->AppendSwitch("disable-translate");
    command_line->AppendSwitch("disable-default-apps");
}

void RecorderApp::OnBeforeChildProcessLaunch(
    CefRefPtr<CefCommandLine> command_line) {
    // Add flags for child processes (helpers)
    command_line->AppendSwitch("disable-gpu");
    command_line->AppendSwitch("disable-gpu-compositing");
    command_line->AppendSwitch("no-sandbox");

    // For file:// URLs, add necessary flags to helper processes
    if (config_.url.find("file://") == 0) {
        command_line->AppendSwitch("allow-file-access-from-files");
        command_line->AppendSwitch("disable-web-security");
    }
}

void RecorderApp::OnContextInitialized() {
    CEF_REQUIRE_UI_THREAD();

    std::cerr << "[cef-recorder] Context initialized, creating browser..." << std::endl;
    std::cerr << "[cef-recorder] URL: " << config_.url << std::endl;
    std::cerr << "[cef-recorder] Output: " << config_.output_path << std::endl;
    std::cerr << "[cef-recorder] Resolution: " << config_.width << "x" << config_.height << std::endl;
    std::cerr << "[cef-recorder] FPS: " << config_.fps << std::endl;
    std::cerr << "[cef-recorder] Duration: " << config_.duration << "s ("
              << config_.GetTotalFrames() << " frames)" << std::endl;

    // Create browser window info for off-screen rendering
    CefWindowInfo window_info;
    window_info.SetAsWindowless(0);  // No parent window, pure OSR

    // Enable external BeginFrame control for deterministic CSS animation timing
    window_info.external_begin_frame_enabled = true;

    // Browser settings
    CefBrowserSettings browser_settings;
    browser_settings.windowless_frame_rate = config_.fps;

    // Create the client handler
    CefRefPtr<RecorderClient> client = new RecorderClient(this, config_);

    // Create the browser
    CefBrowserHost::CreateBrowser(
        window_info,
        client,
        config_.url,
        browser_settings,
        nullptr,  // extra_info
        nullptr   // request_context
    );
}

}  // namespace cef_recorder
