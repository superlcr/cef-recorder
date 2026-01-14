// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Virtual Time Controller

#ifndef CEF_RECORDER_BROWSER_VIRTUAL_TIME_CONTROLLER_H_
#define CEF_RECORDER_BROWSER_VIRTUAL_TIME_CONTROLLER_H_

#include <string>
#include <vector>
#include <set>
#include <chrono>
#include <functional>

#include "include/cef_browser.h"
#include "include/cef_devtools_message_observer.h"

#include "app/recorder_app.h"

namespace cef_recorder {

class RecorderClient;

// Metadata structure for recording statistics
struct RecordingMetadata {
    // Input section
    std::string url;
    std::string output_path;
    int width = 0;
    int height = 0;
    int fps = 0;
    double requested_duration = 0.0;

    // Timing section
    int total_frames = 0;
    int encoded_frames = 0;
    double actual_duration = 0.0;
    int64_t start_time_ms = 0;
    int64_t end_time_ms = 0;
    int encoder_queue_high_water_mark = 0;

    // Stats section
    int duplicated_frame_count = 0;

    // Warnings section (unique codes)
    std::set<std::string> warnings;
};

// State machine states
enum class ControllerState {
    Idle,
    WaitingForLoad,
    WaitingForNetworkIdle,
    InitializingVirtualTime,
    Stepping,
    WaitingForBudgetExpired,
    WaitingForNetworkSync,
    WaitingForAnimationSeek,  // Wait for seekAnimations to complete before rendering
    WaitingForPaint,
    Finished,
    Error
};

// Virtual Time Controller manages CDP communication and frame stepping
class VirtualTimeController : public CefDevToolsMessageObserver {
public:
    VirtualTimeController(RecorderClient* client,
                          CefRefPtr<CefBrowser> browser,
                          const RecordingConfig& config);
    ~VirtualTimeController() override;

    // Called when page load ends
    void OnLoadEnd();

    // Called when OnPaint is received
    void OnPaintReceived(const void* buffer, int width, int height);

    // Write metadata to file
    void WriteMetadata(bool success);

    // CefDevToolsMessageObserver methods
    void OnDevToolsMethodResult(CefRefPtr<CefBrowser> browser,
                                int message_id,
                                bool success,
                                const void* result,
                                size_t result_size) override;

    void OnDevToolsEvent(CefRefPtr<CefBrowser> browser,
                         const CefString& method,
                         const void* params,
                         size_t params_size) override;

    void OnDevToolsAgentAttached(CefRefPtr<CefBrowser> browser) override;
    void OnDevToolsAgentDetached(CefRefPtr<CefBrowser> browser) override;

private:
    // Send CDP message
    int SendCDPMessage(const std::string& message);

    // State transitions
    void TransitionTo(ControllerState new_state);
    void ProcessState();

    // Network idle detection
    void StartNetworkIdleTimer();
    void CancelNetworkIdleTimer();
    void OnNetworkIdleTimeout();
    void CheckNetworkIdle();

    // Frame stepping
    void AdvanceVirtualTime();
    void RequestPaint();
    void TriggerPaint();  // Actually trigger the paint after animation sync
    void StartPaintTimeout();
    void CancelPaintTimeout();
    void OnPaintTimeoutFired();

    // Complete the current frame
    void CompleteFrame(const void* buffer, int width, int height);

    // Handle errors
    void HandleError(const std::string& error);

    RecorderClient* client_;
    CefRefPtr<CefBrowser> browser_;
    RecordingConfig config_;
    CefRefPtr<CefRegistration> devtools_registration_;

    // State machine
    ControllerState state_ = ControllerState::Idle;

    // CDP message ID counter
    int next_message_id_ = 1;

    // Frame tracking
    int current_frame_index_ = 0;
    double current_virtual_time_ms_ = 0.0;

    // Network tracking
    std::set<std::string> pending_requests_;
    int network_enable_id_ = 0;
    int virtual_time_policy_id_ = 0;

    // Animation tracking for CSS animation sync
    std::set<std::string> animation_ids_;
    int animation_seek_id_ = 0;  // Track seekAnimations message ID

    // Frame time tracking for beginFrame
    // This is the base time when virtual time was first enabled (renderer uptime in ms)
    double frame_time_base_ms_ = 0.0;
    bool frame_time_base_set_ = false;

    // Timers (using CefPostDelayedTask internally)
    bool network_idle_timer_pending_ = false;
    bool paint_timeout_pending_ = false;
    std::chrono::steady_clock::time_point network_idle_start_;
    std::chrono::steady_clock::time_point wait_start_;

    // Global stall detection
    std::chrono::steady_clock::time_point last_frame_time_;

    // Metadata
    RecordingMetadata metadata_;

    IMPLEMENT_REFCOUNTING(VirtualTimeController);
    DISALLOW_COPY_AND_ASSIGN(VirtualTimeController);
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_BROWSER_VIRTUAL_TIME_CONTROLLER_H_
