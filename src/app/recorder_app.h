// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - CefApp Implementation

#ifndef CEF_RECORDER_APP_RECORDER_APP_H_
#define CEF_RECORDER_APP_RECORDER_APP_H_

#include <string>
#include <memory>

#include "include/cef_app.h"
#include "include/cef_browser.h"

namespace cef_recorder {

// Recording configuration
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

    // Calculate total frames
    int GetTotalFrames() const {
        return static_cast<int>(duration * fps);
    }
};

// RecorderApp implements CefApp and CefBrowserProcessHandler
class RecorderApp : public CefApp,
                    public CefBrowserProcessHandler {
public:
    RecorderApp();

    // Set recording configuration
    void SetConfig(const std::string& url,
                   const std::string& output_path,
                   const std::string& metadata_path,
                   int width, int height, int fps,
                   double duration, int max_idle_wait_ms,
                   int device_scale_factor);

    // Get the exit code
    int GetExitCode() const { return exit_code_; }

    // Set the exit code
    void SetExitCode(int code) { exit_code_ = code; }

    // Get configuration
    const RecordingConfig& GetConfig() const { return config_; }

    // CefApp methods
    CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override {
        return this;
    }

    void OnBeforeCommandLineProcessing(
        const CefString& process_type,
        CefRefPtr<CefCommandLine> command_line) override;

    // CefBrowserProcessHandler methods
    void OnContextInitialized() override;

    void OnBeforeChildProcessLaunch(
        CefRefPtr<CefCommandLine> command_line) override;

private:
    RecordingConfig config_;
    int exit_code_ = 0;

    IMPLEMENT_REFCOUNTING(RecorderApp);
    DISALLOW_COPY_AND_ASSIGN(RecorderApp);
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_APP_RECORDER_APP_H_
