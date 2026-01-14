// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Entry Point

#include <iostream>
#include <string>
#include <cstdlib>

#include "include/cef_app.h"
#include "include/cef_command_line.h"
#include "include/wrapper/cef_helpers.h"

#include "app/recorder_app.h"

#if defined(OS_MAC)
#include "include/cef_application_mac.h"
#include "include/wrapper/cef_library_loader.h"
#endif

namespace {

// Command line argument keys
const char kUrlArg[] = "url";
const char kOutputArg[] = "output";
const char kWidthArg[] = "width";
const char kHeightArg[] = "height";
const char kFpsArg[] = "fps";
const char kDurationArg[] = "duration";
const char kMaxIdleWaitArg[] = "max-idle-wait";
const char kForceDeviceScaleFactorArg[] = "cef-force-device-scale-factor";
const char kMetadataArg[] = "metadata";

struct RecordingConfig {
    std::string url;
    std::string output_path;
    std::string metadata_path;
    int width = 1920;
    int height = 1080;
    int fps = 30;
    double duration = 0.0;
    int max_idle_wait_ms = 5000;
    int device_scale_factor = 1;
};

void PrintUsage(const std::string& program_name) {
    std::cerr << "Usage: " << program_name << " [options]\n\n"
              << "Options:\n"
              << "  --url <string>              Target URL (required)\n"
              << "  --output <string>           Output MP4 path (required)\n"
              << "  --width <int>               Output width (default: 1920)\n"
              << "  --height <int>              Output height (default: 1080)\n"
              << "  --fps <int>                 Target frame rate (default: 30)\n"
              << "  --duration <float>          Recording duration in seconds (required)\n"
              << "  --max-idle-wait <int>       Max time (ms) to wait for initial load (default: 5000)\n"
              << "  --cef-force-device-scale-factor <int>  Force scale factor (default: 1)\n"
              << "  --metadata <string>         Metadata JSON output path (default: <output>.json)\n"
              << std::endl;
}

bool ParseCommandLine(CefRefPtr<CefCommandLine> command_line, RecordingConfig& config) {
    // Required arguments
    if (!command_line->HasSwitch(kUrlArg)) {
        std::cerr << "Error: --url is required\n";
        return false;
    }
    config.url = command_line->GetSwitchValue(kUrlArg).ToString();

    if (!command_line->HasSwitch(kOutputArg)) {
        std::cerr << "Error: --output is required\n";
        return false;
    }
    config.output_path = command_line->GetSwitchValue(kOutputArg).ToString();

    if (!command_line->HasSwitch(kDurationArg)) {
        std::cerr << "Error: --duration is required\n";
        return false;
    }
    config.duration = std::stod(command_line->GetSwitchValue(kDurationArg).ToString());
    if (config.duration <= 0) {
        std::cerr << "Error: --duration must be positive\n";
        return false;
    }

    // Optional arguments
    if (command_line->HasSwitch(kWidthArg)) {
        config.width = std::stoi(command_line->GetSwitchValue(kWidthArg).ToString());
    }
    if (command_line->HasSwitch(kHeightArg)) {
        config.height = std::stoi(command_line->GetSwitchValue(kHeightArg).ToString());
    }
    if (command_line->HasSwitch(kFpsArg)) {
        config.fps = std::stoi(command_line->GetSwitchValue(kFpsArg).ToString());
    }
    if (command_line->HasSwitch(kMaxIdleWaitArg)) {
        config.max_idle_wait_ms = std::stoi(command_line->GetSwitchValue(kMaxIdleWaitArg).ToString());
    }
    if (command_line->HasSwitch(kForceDeviceScaleFactorArg)) {
        config.device_scale_factor = std::stoi(command_line->GetSwitchValue(kForceDeviceScaleFactorArg).ToString());
    }
    if (command_line->HasSwitch(kMetadataArg)) {
        config.metadata_path = command_line->GetSwitchValue(kMetadataArg).ToString();
    } else {
        // Default metadata path: <output>.json
        config.metadata_path = config.output_path + ".json";
    }

    return true;
}

}  // namespace

#if defined(OS_MAC)
// Entry point function for the main process on macOS
int main(int argc, char* argv[]) {
    // Load the CEF framework library
    CefScopedLibraryLoader library_loader;
    if (!library_loader.LoadInMain()) {
        std::cerr << "Failed to load CEF framework" << std::endl;
        return 1;
    }

    // Create command line
    CefRefPtr<CefCommandLine> command_line = CefCommandLine::CreateCommandLine();
    command_line->InitFromArgv(argc, argv);

    // Check if this is a helper process
    // Helper processes are spawned by CEF and don't need our custom logic
    CefMainArgs main_args(argc, argv);

    // Create the CefApp instance
    CefRefPtr<cef_recorder::RecorderApp> app = new cef_recorder::RecorderApp();

    // Execute the helper process if this is one
    int exit_code = CefExecuteProcess(main_args, app, nullptr);
    if (exit_code >= 0) {
        // This is a helper process, exit
        return exit_code;
    }

    // This is the main browser process
    // Parse command line arguments
    RecordingConfig config;
    if (!ParseCommandLine(command_line, config)) {
        PrintUsage(argv[0]);
        return 1;
    }

    // Store config in the app
    app->SetConfig(config.url, config.output_path, config.metadata_path,
                   config.width, config.height, config.fps,
                   config.duration, config.max_idle_wait_ms,
                   config.device_scale_factor);

    // CEF settings
    CefSettings settings;
    settings.no_sandbox = true;
    settings.windowless_rendering_enabled = true;
    settings.external_message_pump = false;
    settings.multi_threaded_message_loop = false;

    // Disable GPU (force software rendering for deterministic OSR)
    command_line->AppendSwitch("disable-gpu");
    command_line->AppendSwitch("disable-gpu-compositing");

    // Force device scale factor
    command_line->AppendSwitchWithValue("force-device-scale-factor",
                                        std::to_string(config.device_scale_factor));

    // Auto-add flags for file:// URLs
    if (config.url.find("file://") == 0) {
        command_line->AppendSwitch("allow-file-access-from-files");
        command_line->AppendSwitch("disable-web-security");
    }

    // Log settings
    settings.log_severity = LOGSEVERITY_WARNING;
    CefString(&settings.log_file).FromASCII("");

    // Initialize CEF
    if (!CefInitialize(main_args, settings, app, nullptr)) {
        std::cerr << "CEF initialization failed" << std::endl;
        return 1;
    }

    // Run the CEF message loop (blocking)
    CefRunMessageLoop();

    // Shutdown CEF
    CefShutdown();

    return app->GetExitCode();
}
#endif
