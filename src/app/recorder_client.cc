// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - CefClient Implementation

#include "app/recorder_client.h"

#include <iostream>
#include <cstring>

#include "include/wrapper/cef_helpers.h"
#include "include/cef_app.h"

#include "browser/virtual_time_controller.h"
#include "encoder/ffmpeg_encoder.h"

namespace cef_recorder {

RecorderClient::RecorderClient(RecorderApp* app, const RecordingConfig& config)
    : app_(app), config_(config) {
    // Allocate frame buffer for duplication
    size_t buffer_size = config_.width * config_.height * 4;  // BGRA
    last_frame_buffer_.resize(buffer_size);
}

RecorderClient::~RecorderClient() = default;

void RecorderClient::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) {
    rect = CefRect(0, 0, config_.width, config_.height);
}

void RecorderClient::OnPaint(CefRefPtr<CefBrowser> browser,
                              PaintElementType type,
                              const RectList& dirtyRects,
                              const void* buffer,
                              int width,
                              int height) {
    CEF_REQUIRE_UI_THREAD();

    if (type != PET_VIEW) {
        return;
    }

    // Store the frame for potential duplication
    if (width == config_.width && height == config_.height) {
        size_t buffer_size = width * height * 4;
        std::memcpy(last_frame_buffer_.data(), buffer, buffer_size);
        has_first_frame_ = true;
    }

    // Notify the virtual time controller that paint completed
    if (virtual_time_controller_) {
        if (waiting_for_paint_) {
            waiting_for_paint_ = false;
            virtual_time_controller_->OnPaintReceived(buffer, width, height);
        }
    }
}

void RecorderClient::OnFrameReady(const void* buffer, int width, int height) {
    CEF_REQUIRE_UI_THREAD();

    if (!encoder_) {
        return;
    }

    // Queue the frame for encoding
    encoder_->EncodeFrame(static_cast<const uint8_t*>(buffer), width, height);
}

void RecorderClient::OnPaintTimeout() {
    CEF_REQUIRE_UI_THREAD();

    waiting_for_paint_ = false;

    if (!has_first_frame_) {
        // First frame timeout is fatal
        std::cerr << "[cef-recorder] Error: First frame timeout - no OnPaint received" << std::endl;
        OnRecordingComplete(false, "first_frame_timeout");
        return;
    }

    // Duplicate the last frame
    if (virtual_time_controller_) {
        virtual_time_controller_->OnPaintReceived(
            last_frame_buffer_.data(), config_.width, config_.height);
    }
}

void RecorderClient::OnRecordingComplete(bool success, const std::string& error_message) {
    CEF_REQUIRE_UI_THREAD();

    std::cerr << "[cef-recorder] Recording complete, success=" << success << std::endl;

    if (!success && !error_message.empty()) {
        std::cerr << "[cef-recorder] Error: " << error_message << std::endl;
    }

    // Finalize the encoder
    if (encoder_) {
        encoder_->Finalize();
    }

    // Write metadata
    if (virtual_time_controller_) {
        virtual_time_controller_->WriteMetadata(success);
    }

    // Set exit code
    app_->SetExitCode(success ? 0 : 1);

    // Close the browser
    if (browser_) {
        browser_->GetHost()->CloseBrowser(true);
    }
}

void RecorderClient::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();

    browser_ = browser;

    std::cerr << "[cef-recorder] Browser created" << std::endl;

    // Initialize the encoder
    try {
        encoder_ = std::make_unique<FFmpegEncoder>(
            config_.output_path,
            config_.width,
            config_.height,
            config_.fps
        );
    } catch (const std::exception& e) {
        std::cerr << "[cef-recorder] Failed to initialize encoder: " << e.what() << std::endl;
        app_->SetExitCode(1);
        browser->GetHost()->CloseBrowser(true);
        return;
    }

    // Initialize the virtual time controller
    virtual_time_controller_ = std::make_unique<VirtualTimeController>(
        this, browser, config_);
}

bool RecorderClient::DoClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    // Allow the close
    return false;
}

void RecorderClient::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();

    std::cerr << "[cef-recorder] Browser closing" << std::endl;

    // Release references
    virtual_time_controller_.reset();
    encoder_.reset();
    browser_ = nullptr;

    // Quit the message loop
    CefQuitMessageLoop();
}

void RecorderClient::OnLoadStart(CefRefPtr<CefBrowser> browser,
                                  CefRefPtr<CefFrame> frame,
                                  TransitionType transition_type) {
    CEF_REQUIRE_UI_THREAD();

    if (frame->IsMain()) {
        std::cerr << "[cef-recorder] Main frame load started" << std::endl;
    }
}

void RecorderClient::OnLoadEnd(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                int httpStatusCode) {
    CEF_REQUIRE_UI_THREAD();

    if (frame->IsMain()) {
        std::cerr << "[cef-recorder] Main frame load ended, status=" << httpStatusCode << std::endl;

        // Notify the virtual time controller
        if (virtual_time_controller_) {
            virtual_time_controller_->OnLoadEnd();
        }
    }
}

void RecorderClient::OnLoadError(CefRefPtr<CefBrowser> browser,
                                  CefRefPtr<CefFrame> frame,
                                  ErrorCode errorCode,
                                  const CefString& errorText,
                                  const CefString& failedUrl) {
    CEF_REQUIRE_UI_THREAD();

    // Ignore aborted loads
    if (errorCode == ERR_ABORTED) {
        return;
    }

    std::cerr << "[cef-recorder] Load error: " << errorText.ToString()
              << " (code=" << errorCode << ", url=" << failedUrl.ToString() << ")" << std::endl;
}

}  // namespace cef_recorder
