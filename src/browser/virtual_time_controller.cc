// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Virtual Time Controller
//
// ============================================================================
// TIME CONTROL ARCHITECTURE
// ============================================================================
//
// This controller manages two separate time systems to achieve deterministic
// video recording:
//
// 1. JavaScript Virtual Time (Emulation.setVirtualTimePolicy)
//    - Controls: Date.now(), setTimeout, setInterval, requestAnimationFrame
//    - We pause it initially, then advance by fixed budgets (1000/fps ms per frame)
//    - Triggers virtualTimeBudgetExpired event when budget is consumed
//
// 2. CSS Animation Time (Animation domain)
//    - CSS animations use a separate DocumentTimeline, independent of JS time
//    - We freeze it with setPlaybackRate(0), then manually seek each frame
//    - seekAnimations(ids, currentTime) sets animation progress
//
// Frame Loop:
//   AdvanceVirtualTime(budget) → virtualTimeBudgetExpired event →
//   seekAnimations(current_virtual_time_ms_) → SendExternalBeginFrame() →
//   OnPaint callback → CompleteFrame() → next frame
//
// ============================================================================

#include "browser/virtual_time_controller.h"

#include <iostream>
#include <fstream>
#include <cstring>

#include "include/wrapper/cef_helpers.h"
#include "include/cef_task.h"
#include "include/base/cef_callback.h"
#include "include/wrapper/cef_closure_task.h"

#include "app/recorder_client.h"
#include "utils/cdp_messages.h"

namespace cef_recorder {

namespace {

// Timing constants (in milliseconds)
constexpr int kNetworkIdleQuietPeriodMs = 500;  // Network must be quiet for 500ms
constexpr int kNetworkSyncTimeoutMs = 100;       // Max wait for network sync per frame
constexpr int kPaintTimeoutMs = 100;             // Max wait for OnPaint (wall-time)

}  // namespace

VirtualTimeController::VirtualTimeController(
    RecorderClient* client,
    CefRefPtr<CefBrowser> browser,
    const RecordingConfig& config)
    : client_(client),
      browser_(browser),
      config_(config) {

    // Initialize metadata
    metadata_.url = config.url;
    metadata_.output_path = config.output_path;
    metadata_.width = config.width;
    metadata_.height = config.height;
    metadata_.fps = config.fps;
    metadata_.requested_duration = config.duration;
    metadata_.total_frames = config.GetTotalFrames();
    metadata_.start_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    // Register as DevTools message observer
    devtools_registration_ = browser_->GetHost()->AddDevToolsMessageObserver(this);

    // Step 1: Pause JavaScript virtual time immediately
    // This freezes Date.now(), setTimeout, requestAnimationFrame, etc.
    // Must be done before page starts executing JS to ensure deterministic behavior
    virtual_time_policy_id_ = SendCDPMessage(
        cdp::SetVirtualTimePolicy(next_message_id_++, "pause"));

    // Start in Idle state, waiting for load
    TransitionTo(ControllerState::WaitingForLoad);

    std::cerr << "[VirtualTimeController] Initialized, virtual time paused, waiting for page load" << std::endl;
}

VirtualTimeController::~VirtualTimeController() {
    CancelNetworkIdleTimer();
    CancelPaintTimeout();
}

void VirtualTimeController::OnLoadEnd() {
    CEF_REQUIRE_UI_THREAD();

    if (state_ != ControllerState::WaitingForLoad) {
        return;
    }

    std::cerr << "[VirtualTimeController] Load ended, enabling domains" << std::endl;

    // Enable Network domain for request tracking
    network_enable_id_ = SendCDPMessage(cdp::NetworkEnable(next_message_id_++));

    // Step 2: Enable Animation domain and freeze CSS animations
    // CSS animations use DocumentTimeline, which is separate from JS virtual time.
    // We must control them independently via the Animation CDP domain.
    SendCDPMessage(cdp::AnimationEnable(next_message_id_++));

    // Setting playbackRate to 0 freezes all CSS animations globally.
    // We will manually seek them to the correct time each frame using seekAnimations().
    SendCDPMessage(cdp::AnimationSetPlaybackRate(next_message_id_++, 0.0));

    TransitionTo(ControllerState::WaitingForNetworkIdle);
    wait_start_ = std::chrono::steady_clock::now();
    StartNetworkIdleTimer();
}

void VirtualTimeController::OnPaintReceived(const void* buffer, int width, int height) {
    CEF_REQUIRE_UI_THREAD();

    if (state_ != ControllerState::WaitingForPaint) {
        return;
    }

    CancelPaintTimeout();
    CompleteFrame(buffer, width, height);
}

int VirtualTimeController::SendCDPMessage(const std::string& message) {
    CEF_REQUIRE_UI_THREAD();

    browser_->GetHost()->SendDevToolsMessage(message.data(), message.size());
    return next_message_id_ - 1;
}

void VirtualTimeController::TransitionTo(ControllerState new_state) {
    state_ = new_state;
    ProcessState();
}

void VirtualTimeController::ProcessState() {
    CEF_REQUIRE_UI_THREAD();

    switch (state_) {
        case ControllerState::Idle:
        case ControllerState::WaitingForLoad:
            // Nothing to do, waiting for external events
            break;

        case ControllerState::WaitingForNetworkIdle:
            // Timer-driven, nothing to do here
            break;

        case ControllerState::InitializingVirtualTime:
            // Virtual time was already paused in constructor, now start recording
            std::cerr << "[VirtualTimeController] Starting recording (virtual time already paused)" << std::endl;
            last_frame_time_ = std::chrono::steady_clock::now();
            TransitionTo(ControllerState::Stepping);
            break;

        case ControllerState::Stepping:
            AdvanceVirtualTime();
            break;

        case ControllerState::WaitingForBudgetExpired:
        case ControllerState::WaitingForNetworkSync:
        case ControllerState::WaitingForAnimationSeek:
            // Waiting for CDP events/responses
            break;

        case ControllerState::WaitingForPaint:
            // Waiting for OnPaint or timeout
            break;

        case ControllerState::Finished:
            std::cerr << "[VirtualTimeController] Recording finished successfully" << std::endl;
            client_->OnRecordingComplete(true);
            break;

        case ControllerState::Error:
            // Error already handled
            break;
    }
}

void VirtualTimeController::StartNetworkIdleTimer() {
    if (network_idle_timer_pending_) {
        return;
    }

    network_idle_timer_pending_ = true;
    network_idle_start_ = std::chrono::steady_clock::now();

    // Post a delayed task to check network idle
    CefPostDelayedTask(TID_UI,
        base::BindOnce(&VirtualTimeController::OnNetworkIdleTimeout,
                       base::Unretained(this)),
        kNetworkIdleQuietPeriodMs);
}

void VirtualTimeController::CancelNetworkIdleTimer() {
    network_idle_timer_pending_ = false;
}

void VirtualTimeController::OnNetworkIdleTimeout() {
    CEF_REQUIRE_UI_THREAD();

    if (!network_idle_timer_pending_) {
        return;
    }
    network_idle_timer_pending_ = false;

    if (state_ != ControllerState::WaitingForNetworkIdle) {
        return;
    }

    CheckNetworkIdle();
}

void VirtualTimeController::CheckNetworkIdle() {
    CEF_REQUIRE_UI_THREAD();

    auto now = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - wait_start_).count();

    if (pending_requests_.empty()) {
        // Network is idle
        std::cerr << "[VirtualTimeController] Network idle achieved after "
                  << elapsed << "ms" << std::endl;
        TransitionTo(ControllerState::InitializingVirtualTime);
    } else if (elapsed >= config_.max_idle_wait_ms) {
        // Timeout - proceed anyway with warning
        std::cerr << "[VirtualTimeController] Network idle timeout after "
                  << elapsed << "ms, " << pending_requests_.size()
                  << " requests pending" << std::endl;
        metadata_.warnings.insert("network_idle_timeout");
        TransitionTo(ControllerState::InitializingVirtualTime);
    } else {
        // Still waiting, restart timer
        StartNetworkIdleTimer();
    }
}

void VirtualTimeController::AdvanceVirtualTime() {
    CEF_REQUIRE_UI_THREAD();

    if (current_frame_index_ >= config_.GetTotalFrames()) {
        TransitionTo(ControllerState::Finished);
        return;
    }

    // Calculate target time for next frame
    double target_time_ms = (current_frame_index_ + 1) * (1000.0 / config_.fps);
    double budget_ms = target_time_ms - current_virtual_time_ms_;

    if (budget_ms <= 0) {
        budget_ms = 1000.0 / config_.fps;
    }

    // Send virtual time advance command
    virtual_time_policy_id_ = SendCDPMessage(
        cdp::SetVirtualTimePolicy(next_message_id_++, "advance", budget_ms));

    TransitionTo(ControllerState::WaitingForBudgetExpired);
}

void VirtualTimeController::RequestPaint() {
    CEF_REQUIRE_UI_THREAD();

    // Set the waiting flag before requesting repaint
    client_->SetWaitingForPaint(true);

    // Step 3: Sync CSS animations to the current virtual time
    // Since playbackRate is 0, animations are frozen. We manually seek each
    // tracked animation to match the current virtual time (in milliseconds).
    // This ensures CSS animations progress in sync with JS virtual time.
    if (!animation_ids_.empty()) {
        std::vector<std::string> ids(animation_ids_.begin(), animation_ids_.end());
        animation_seek_id_ = next_message_id_;
        SendCDPMessage(cdp::AnimationSeekAnimations(
            next_message_id_++, ids, current_virtual_time_ms_));
        // Wait for seekAnimations to complete before triggering render
        TransitionTo(ControllerState::WaitingForAnimationSeek);
        return;
    }

    // No animations to sync, trigger paint immediately
    TriggerPaint();
}

void VirtualTimeController::TriggerPaint() {
    CEF_REQUIRE_UI_THREAD();

    // Step 4: Trigger a paint/composite cycle
    // With external_begin_frame_enabled=true, we control when frames are rendered.
    // SendExternalBeginFrame() tells the compositor to produce a new frame.
    browser_->GetHost()->SendExternalBeginFrame();

    TransitionTo(ControllerState::WaitingForPaint);
    StartPaintTimeout();
}

void VirtualTimeController::StartPaintTimeout() {
    if (paint_timeout_pending_) {
        return;
    }

    paint_timeout_pending_ = true;

    CefPostDelayedTask(TID_UI,
        base::BindOnce(&VirtualTimeController::OnPaintTimeoutFired,
                       base::Unretained(this)),
        kPaintTimeoutMs);
}

void VirtualTimeController::CancelPaintTimeout() {
    paint_timeout_pending_ = false;
}

void VirtualTimeController::OnPaintTimeoutFired() {
    CEF_REQUIRE_UI_THREAD();

    if (!paint_timeout_pending_) {
        return;
    }
    paint_timeout_pending_ = false;

    if (state_ != ControllerState::WaitingForPaint) {
        return;
    }

    // Paint timeout - duplicate last frame
    metadata_.duplicated_frame_count++;
    client_->OnPaintTimeout();
}

void VirtualTimeController::CompleteFrame(const void* buffer, int width, int height) {
    CEF_REQUIRE_UI_THREAD();

    // Send frame to encoder via client
    client_->OnFrameReady(buffer, width, height);

    // Update tracking
    current_frame_index_++;
    metadata_.encoded_frames = current_frame_index_;
    last_frame_time_ = std::chrono::steady_clock::now();

    // Progress logging every 100 frames
    if (current_frame_index_ % 100 == 0 || current_frame_index_ == 1) {
        std::cerr << "[VirtualTimeController] Frame " << current_frame_index_
                  << "/" << config_.GetTotalFrames() << std::endl;
    }

    // Continue to next frame
    TransitionTo(ControllerState::Stepping);
}

void VirtualTimeController::HandleError(const std::string& error) {
    CEF_REQUIRE_UI_THREAD();

    std::cerr << "[VirtualTimeController] Error: " << error << std::endl;
    TransitionTo(ControllerState::Error);
    client_->OnRecordingComplete(false, error);
}

void VirtualTimeController::WriteMetadata(bool success) {
    CEF_REQUIRE_UI_THREAD();

    metadata_.end_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    metadata_.actual_duration = static_cast<double>(current_frame_index_) / config_.fps;

    // Build JSON
    nlohmann::json j;

    // Input section
    j["input"] = {
        {"url", metadata_.url},
        {"output_path", metadata_.output_path},
        {"width", metadata_.width},
        {"height", metadata_.height},
        {"fps", metadata_.fps},
        {"requested_duration", metadata_.requested_duration}
    };

    // Timing section
    j["timing"] = {
        {"total_frames", metadata_.total_frames},
        {"encoded_frames", metadata_.encoded_frames},
        {"actual_duration", metadata_.actual_duration},
        {"start_time_ms", metadata_.start_time_ms},
        {"end_time_ms", metadata_.end_time_ms},
        {"wall_time_ms", metadata_.end_time_ms - metadata_.start_time_ms},
        {"encoder_queue_high_water_mark", metadata_.encoder_queue_high_water_mark}
    };

    // Stats section
    j["stats"] = {
        {"duplicated_frame_count", metadata_.duplicated_frame_count},
        {"success", success}
    };

    // Warnings section
    j["warnings"] = nlohmann::json::array();
    for (const auto& warning : metadata_.warnings) {
        j["warnings"].push_back(warning);
    }

    // Write to temp file, then rename (atomic)
    std::string temp_path = config_.metadata_path + ".tmp";
    try {
        std::ofstream file(temp_path);
        if (!file.is_open()) {
            throw std::runtime_error("Failed to open temp file");
        }
        file << j.dump(2);
        file.close();

        // Rename to final path
        if (std::rename(temp_path.c_str(), config_.metadata_path.c_str()) != 0) {
            throw std::runtime_error("Failed to rename temp file");
        }

        std::cerr << "[VirtualTimeController] Metadata written to "
                  << config_.metadata_path << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[VirtualTimeController] Warning: Failed to write metadata: "
                  << e.what() << std::endl;
        // Non-fatal, don't abort
    }
}

void VirtualTimeController::OnDevToolsMethodResult(
    CefRefPtr<CefBrowser> browser,
    int message_id,
    bool success,
    const void* result,
    size_t result_size) {
    CEF_REQUIRE_UI_THREAD();

    std::string result_str(static_cast<const char*>(result), result_size);

    if (!success) {
        std::cerr << "[VirtualTimeController] CDP method failed: " << result_str << std::endl;
        HandleError("CDP method failed");
        return;
    }

    // Handle setVirtualTimePolicy response to get virtualTimeTicksBase
    if (message_id == virtual_time_policy_id_) {
        try {
            auto j = nlohmann::json::parse(result_str);
            if (j.contains("virtualTimeTicksBase")) {
                double base = j["virtualTimeTicksBase"].get<double>();
                // Only set the base time once (from the first pause command)
                if (!frame_time_base_set_) {
                    frame_time_base_ms_ = base;
                    frame_time_base_set_ = true;
                    std::cerr << "[VirtualTimeController] Frame time base set: "
                              << frame_time_base_ms_ << "ms" << std::endl;
                }
            }
        } catch (...) {}
    }

    // Handle seekAnimations response - now trigger the paint
    if (message_id == animation_seek_id_ &&
        state_ == ControllerState::WaitingForAnimationSeek) {
        TriggerPaint();
    }
}

void VirtualTimeController::OnDevToolsEvent(
    CefRefPtr<CefBrowser> browser,
    const CefString& method,
    const void* params,
    size_t params_size) {
    CEF_REQUIRE_UI_THREAD();

    std::string method_str = method.ToString();
    std::string params_str(static_cast<const char*>(params), params_size);

    // Handle virtual time budget expired
    if (method_str == "Emulation.virtualTimeBudgetExpired") {
        if (state_ == ControllerState::WaitingForBudgetExpired) {
            // Update virtual time
            current_virtual_time_ms_ = (current_frame_index_ + 1) * (1000.0 / config_.fps);

            // Check for pending network requests (Frame Network Sync)
            if (pending_requests_.empty()) {
                // No pending requests, request paint immediately
                RequestPaint();
            } else {
                // Wait briefly for network sync
                TransitionTo(ControllerState::WaitingForNetworkSync);
                wait_start_ = std::chrono::steady_clock::now();

                // Post a delayed task for network sync timeout
                CefPostDelayedTask(TID_UI,
                    base::BindOnce([](VirtualTimeController* self) {
                        if (self->state_ == ControllerState::WaitingForNetworkSync) {
                            self->RequestPaint();
                        }
                    }, base::Unretained(this)),
                    kNetworkSyncTimeoutMs);
            }
        }
        return;
    }

    // Handle network events
    if (method_str == "Network.requestWillBeSent") {
        try {
            auto j = nlohmann::json::parse(params_str);
            std::string request_id = j["requestId"].get<std::string>();
            pending_requests_.insert(request_id);

            // Reset network idle timer if waiting
            if (state_ == ControllerState::WaitingForNetworkIdle) {
                CancelNetworkIdleTimer();
                StartNetworkIdleTimer();
            }
        } catch (...) {}
        return;
    }

    if (method_str == "Network.loadingFinished" ||
        method_str == "Network.loadingFailed") {
        try {
            auto j = nlohmann::json::parse(params_str);
            std::string request_id = j["requestId"].get<std::string>();
            pending_requests_.erase(request_id);

            // If waiting for network sync and now idle, proceed
            if (state_ == ControllerState::WaitingForNetworkSync &&
                pending_requests_.empty()) {
                RequestPaint();
            }
        } catch (...) {}
        return;
    }

    // Handle Animation events - track animation IDs for seekAnimations
    if (method_str == "Animation.animationStarted") {
        try {
            auto j = nlohmann::json::parse(params_str);
            if (j.contains("animation") && j["animation"].contains("id")) {
                std::string anim_id = j["animation"]["id"].get<std::string>();
                animation_ids_.insert(anim_id);
                std::cerr << "[VirtualTimeController] Animation started: " << anim_id
                          << " (total: " << animation_ids_.size() << ")" << std::endl;
            }
        } catch (...) {}
        return;
    }

    if (method_str == "Animation.animationCanceled") {
        try {
            auto j = nlohmann::json::parse(params_str);
            if (j.contains("id")) {
                std::string anim_id = j["id"].get<std::string>();
                animation_ids_.erase(anim_id);
            }
        } catch (...) {}
        return;
    }
}

void VirtualTimeController::OnDevToolsAgentAttached(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    std::cerr << "[VirtualTimeController] DevTools agent attached" << std::endl;
}

void VirtualTimeController::OnDevToolsAgentDetached(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    std::cerr << "[VirtualTimeController] DevTools agent detached" << std::endl;
}

}  // namespace cef_recorder
