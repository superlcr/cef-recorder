// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - CefClient Implementation

#ifndef CEF_RECORDER_APP_RECORDER_CLIENT_H_
#define CEF_RECORDER_APP_RECORDER_CLIENT_H_

#include <memory>
#include <vector>

#include "include/cef_client.h"
#include "include/cef_render_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_load_handler.h"

#include "app/recorder_app.h"

namespace cef_recorder {

class VirtualTimeController;
class FFmpegEncoder;

// RecorderClient implements all necessary CEF handler interfaces
class RecorderClient : public CefClient,
                       public CefRenderHandler,
                       public CefLifeSpanHandler,
                       public CefLoadHandler {
public:
    RecorderClient(RecorderApp* app, const RecordingConfig& config);
    ~RecorderClient() override;

    // Called by VirtualTimeController when a frame is ready
    void OnFrameReady(const void* buffer, int width, int height);

    // Called when paint timeout occurs (need to duplicate frame)
    void OnPaintTimeout();

    // Set waiting for paint flag
    void SetWaitingForPaint(bool waiting) { waiting_for_paint_ = waiting; }

    // Signal that recording is complete
    void OnRecordingComplete(bool success, const std::string& error_message = "");

    // Get the VirtualTimeController
    VirtualTimeController* GetVirtualTimeController() { return virtual_time_controller_.get(); }

    // CefClient methods
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }

    // CefRenderHandler methods
    void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
    void OnPaint(CefRefPtr<CefBrowser> browser,
                 PaintElementType type,
                 const RectList& dirtyRects,
                 const void* buffer,
                 int width,
                 int height) override;

    // CefLifeSpanHandler methods
    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
    bool DoClose(CefRefPtr<CefBrowser> browser) override;
    void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;

    // CefLoadHandler methods
    void OnLoadStart(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     TransitionType transition_type) override;
    void OnLoadEnd(CefRefPtr<CefBrowser> browser,
                   CefRefPtr<CefFrame> frame,
                   int httpStatusCode) override;
    void OnLoadError(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     ErrorCode errorCode,
                     const CefString& errorText,
                     const CefString& failedUrl) override;

private:
    RecorderApp* app_;
    RecordingConfig config_;
    CefRefPtr<CefBrowser> browser_;

    std::unique_ptr<VirtualTimeController> virtual_time_controller_;
    std::unique_ptr<FFmpegEncoder> encoder_;

    // Frame buffer for duplication
    std::vector<uint8_t> last_frame_buffer_;
    bool has_first_frame_ = false;

    // Waiting for OnPaint flag
    bool waiting_for_paint_ = false;

    IMPLEMENT_REFCOUNTING(RecorderClient);
    DISALLOW_COPY_AND_ASSIGN(RecorderClient);
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_APP_RECORDER_CLIENT_H_
