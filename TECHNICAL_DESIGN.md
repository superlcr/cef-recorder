# Technical Design Document: CEF Off-Screen Deterministic Recorder

## 1. Introduction

This document details the technical implementation of the `cef-recorder` project. It serves as a blueprint for the system architecture, component interaction, and key algorithms, specifically focusing on achieving deterministic, faster-than-realtime off-screen rendering using CEF and Virtual Time.

## 2. System Architecture

### 2.1 High-Level Overview

The application follows the standard CEF multi-process architecture but is adapted for a "headless" CLI workflow.

*   **Browser Process (Main)**:
    *   Controls the application lifecycle (Initialization -> Recording Loop -> Shutdown).
    *   Manages the headless browser window (OSR).
    *   Communicates with the renderer process via DevTools Protocol (CDP).
    *   Handles video encoding (CPU-bound) in a separate thread.
    *   Entry point: `main.cc` using `RecorderApp` class.
*   **Helper Processes (Renderer, GPU, Plugin, Alerts, Default)**:
    *   Execute JavaScript, Layout, and Paint (Renderer).
    *   In our software rendering mode (`--disable-gpu`), the GPU process runs in minimal capacity.
    *   Entry point: `main_helper.cc` using minimal `RecorderAppHelper` class.
    *   **Important**: Helper processes use a separate, minimal `CefApp` implementation (`RecorderAppHelper`) that does NOT link against the main process components (`RecorderClient`, `VirtualTimeController`, etc.).

### 2.2 Directory Structure

```text
cef-recorder/
├── CMakeLists.txt                  # Build configuration
├── REQUIREMENTS.md                 # Product Requirements
├── TECHNICAL_DESIGN.md             # This file
├── src/
│   ├── main.cc                     # Main process entry point
│   ├── main_helper.cc              # Helper process entry point (separate)
│   ├── app/
│   │   ├── recorder_app.{h,cc}     # CefApp for main process
│   │   ├── recorder_app_helper.{h,cc}  # CefApp for helper processes (minimal)
│   │   └── recorder_client.{h,cc}  # CefClient & CefRenderHandler (OSR)
│   ├── browser/
│   │   └── virtual_time_controller.{h,cc} # Manages CDP & Time Stepping
│   ├── encoder/
│   │   ├── video_encoder_interface.h
│   │   └── ffmpeg_encoder.{h,cc}   # Abstracted FFmpeg logic
│   └── utils/
│       └── cdp_messages.h          # JSON helpers for CDP
├── resources/
│   └── mac/                        # Info.plist files (6 total)
│       ├── Info.plist              # Main app
│       ├── helper-Info.plist       # Default helper
│       ├── helper-alerts-Info.plist
│       ├── helper-gpu-Info.plist
│       ├── helper-plugin-Info.plist
│       └── helper-renderer-Info.plist
├── test/
│   └── test_page.html              # Test HTML page
└── third-party/
    ├── cef/                        # CEF Binary Distribution
    └── nlohmann/                   # JSON library (header-only)
```

### 2.3 Headless Execution Model
*   The Browser process creates an off-screen window (`CefWindowInfo::SetAsWindowless`) sized to the requested viewport; no Cocoa `NSWindow` or GPU-backed CALayer is ever shown.
*   macOS App Bundle requirements (Info.plist, helper executables) are honored to satisfy CEF, but helpers run without UI surfaces (`LSUIElement=true`), except Alerts helper which may display dialogs.
*   All frame transport occurs through `CefRenderHandler::OnPaint`; the UI thread owns the pixel buffer until it has been copied into an encoder queue slot, ensuring deterministic ownership and no GUI dependencies.

### 2.4 Rendering Mode

*   **Software Rendering**: We explicitly use `--disable-gpu --disable-gpu-compositing` to force pure software rasterization. This avoids known GPU-related instabilities in CEF OSR mode on macOS and eliminates the GPU readback overhead that would otherwise be required to transfer pixels from GPU to system memory.
*   **Frame Triggering**: We use `external_begin_frame_enabled=true` with `CefBrowserHost::SendExternalBeginFrame()` to manually control frame timing. This provides deterministic frame scheduling for CSS animation synchronization.
*   **Paint Timeout**: A **100 ms wall-time watchdog** handles asynchronous `OnPaint` timing in Virtual Time mode. Due to CEF's asynchronous rendering model, `OnPaint` callbacks may not fire synchronously with `SendExternalBeginFrame()` calls when Virtual Time is active. The watchdog uses the latest frame from `last_frame_buffer_` (continuously updated by `OnPaint`) instead of blocking.

### 2.5 Dual Time System Architecture

The browser has two independent time systems that must be controlled separately:

**1. JavaScript Virtual Time (`Emulation.setVirtualTimePolicy`)**
*   Controls: `Date.now()`, `setTimeout`, `setInterval`, `requestAnimationFrame`, `performance.now()`
*   We pause it at startup, then advance by fixed budgets (1000/fps ms per frame)
*   Triggers `virtualTimeBudgetExpired` event when budget is consumed

**2. CSS Animation Time (`Animation` domain)**
*   CSS animations use `DocumentTimeline`, which is completely separate from JS virtual time
*   We freeze it with `Animation.setPlaybackRate(0)` after page load
*   Each frame, we manually seek all tracked animations to the current virtual time using `Animation.seekAnimations(ids, currentTimeMs)`
*   Animation IDs are tracked via `Animation.animationStarted` events

## 3. Core Component Design

### 3.1 The Main Loop State Machine

To reconcile CEF's event loop with our linear recording logic, we implement a **Task-Based Asynchronous State Machine** within `VirtualTimeController`.

**States:**

1.  **Idle**: Waiting for browser creation or load.
2.  **WaitingForLoad**: `OnLoadStart` -> `OnLoadEnd`.
3.  **InitializingVirtualTime**: After Startup Network Idle is satisfied (or `--max-idle-wait` times out), send initial `Emulation.setVirtualTimePolicy` to enable Virtual Time. All subsequent timing is controlled by Virtual Time.
4.  **Flow Control (Backpressure)**:
    *   Check `encoder_queue_->Size()` before issuing the next budget.
    *   If size ≥ 32 (hard limit), do not advance Virtual Time; instead post a short delayed task (≈2 ms) that re-checks the queue so memory stays bounded.
    *   **Encoder Stall Timeout**: If the queue remains full for more than 10 seconds (wall-time), consider the encoder failed, log `encoder_stall_timeout` to metadata warnings, and abort the recording gracefully.
5.  **Stepping**:
    *   Send `Emulation.setVirtualTimePolicy` (Budget = Target - Current).
    *   Wait for `Emulation.virtualTimeBudgetExpired` event.
6.  **Synchronization (Frame Network Sync)**:
    *   Check `PendingRequests` via CDP Network domain.
    *   If `PendingRequests == 0`: Proceed immediately (zero delay) to maximize throughput.
    *   If `PendingRequests > 0`: Wait for completion with a **100 ms wall-time timeout**. This ensures dynamic content (AJAX, lazy-loaded images) is captured without blocking indefinitely.
7.  **Repaint Request**:
    *   Set `waiting_for_paint_` flag via `RecorderClient::SetWaitingForPaint(true)`.
    *   Sync CSS animations: Call `Animation.seekAnimations(animation_ids, current_virtual_time_ms)` to set all tracked CSS animations to the current virtual time.
    *   Call `CefBrowserHost::SendExternalBeginFrame()` to trigger a frame (requires `external_begin_frame_enabled=true`).
    *   This triggers the compositor to produce a new frame with CSS animations at the correct time.
8.  **Capturing**:
    * Start a **100 ms watchdog** (wall-time, scheduled UI thread task, never a blocking sleep).
    * `OnPaint` callback continuously updates `last_frame_buffer_` regardless of `waiting_for_paint_` flag state.
    * If `OnPaint` fires while `waiting_for_paint_` is true: Push frame to encoder, clear flag, cancel watchdog, proceed to next iteration.
    * If watchdog fires first: Use the latest frame from `last_frame_buffer_` (which may have been updated asynchronously), increment `duplicated_frame_count` in stats, and proceed. This accounts for CEF's asynchronous `OnPaint` behavior in Virtual Time mode.
    * **First Frame Requirement**: The very first frame **must** succeed. If the first `OnPaint` times out and no frame buffer exists, abort with an error.

### 3.2 Chrome DevTools Protocol (CDP) Integration

We use the Native C++ API `CefBrowserHost::SendDevToolsMessage` instead of WebSockets.

**Implementation Details:**

*   **Observer**: `VirtualTimeController` implements `CefDevToolsMessageObserver`.
*   **MethodId**: We must maintain a strictly incrementing `message_id` to map Responses (ACKs) to Requests.
*   **CDP Methods Used**:
    *   `Emulation.setVirtualTimePolicy` - Control JavaScript virtual time advancement
    *   `Network.enable` - Enable network request tracking
    *   `Animation.enable` - Enable CSS animation tracking
    *   `Animation.setPlaybackRate` - Freeze CSS animations globally (set to 0)
    *   `Animation.seekAnimations` - Seek CSS animations to specific time
*   **Events Subscribed**:
    *   `Emulation.virtualTimeBudgetExpired` - Virtual time budget exhausted
    *   `Network.requestWillBeSent` - Track in-flight requests
    *   `Network.loadingFinished` / `Network.loadingFailed` - Track request completion
    *   `Animation.animationStarted` - Track new CSS animations
    *   `Animation.animationCanceled` - Track removed CSS animations

**CDP Policy Parameter Handling:**

The `Emulation.setVirtualTimePolicy` command has different parameter requirements depending on the policy type:

```cpp
// For "pause" policy - DO NOT include maxVirtualTimeTaskStarvationCount
{
    "id": 1,
    "method": "Emulation.setVirtualTimePolicy",
    "params": {
        "policy": "pause"
    }
}

// For "advance" policy - include budget and maxVirtualTimeTaskStarvationCount
{
    "id": 2,
    "method": "Emulation.setVirtualTimePolicy",
    "params": {
        "policy": "advance",
        "budget": 33.333,
        "maxVirtualTimeTaskStarvationCount": 100000
    }
}
```

**Important**: Including `maxVirtualTimeTaskStarvationCount` with "pause" policy causes a CDP error: "Can only specify starvation count for non-Pause policy".

### 3.3 Video Encoding Pipeline

To avoid blocking the CEF UI thread (which handles `OnPaint`), encoding is strictly threaded.

**Thread Model:**
*   **UI Thread (Producer)**:
    *   `OnPaint` receives a buffer (BGRA).
    *   `memcpy` to a `FrameBuffer` object.
    *   `EncoderQueue.push(FrameBuffer)`.
*   **Encoder Thread (Consumer)**:
    *   `EncoderQueue.pop()`.
    *   `libswscale`: BGRA -> YUV420P.
    *   `avcodec_send_frame`: Send to x264.
    *   `avcodec_receive_packet`: Get compressed packet.
    *   `av_interleaved_write_frame`: Write to MP4.

**Flow Control (Backpressure):**
To prevent OOM when the Browser produces frames faster than FFmpeg can encode:
*   `virtual_time_controller` checks `encoder_queue_->Size()` before issuing the next time step.
*   If `Size() > MAX_Queue_SIZE`, the loop pauses (posts a delayed task to itself) rather than advancing CDP time.

**Graceful Shutdown:**
When `FINISH` state is reached:
1.  UI Thread sends `EOS` (End of Stream) token to Queue.
2.  UI Thread waits on a `std::future` or `CefEvent`.
3.  Encoder Thread sees `EOS`, flushes FFmpeg buffers, closes file, signals completion.
4.  UI Thread resumes to close Browser.

### 3.4 Startup Network Idle Detection
*   **Instrumentation**: Enable the `Network` domain via CDP as soon as the browser is created.
*   **Startup Idle Criteria**: Consider the page fully loaded when there are zero active requests for at least 500 ms **and** no new `Network.requestWillBeSent` events arrive in that window.
*   **Frame Network Sync**: During recording steps, the check is lighter: if `PendingRequests == 0`, proceed immediately (zero delay). If `PendingRequests > 0`, wait for completion with a **100 ms wall-time timeout**. This ensures dynamic content is captured without blocking indefinitely.
*   **Timeout Handling**: `--max-idle-wait` (default 5000 ms) caps the *startup* wait. When exceeded, the Virtual Time controller logs a warning, proceeds with deterministic stepping, and records the fact in metadata for reproducibility.
*   **Special Cases**: If the target URL is `file://`, skip network gating but still wait for the first `OnPaint` to guarantee DOM/layout has completed. In this mode the Browser process injects `--allow-file-access-from-files` and `--disable-web-security` into the helper command lines before launching.

### 3.5 Deterministic Frame-Step Notes

*   **Single Producer Rule**: The UI thread alone drives Virtual Time (state-machine Steps 4–8). No other thread may enqueue frames or advance budgets, guaranteeing one budget → one frame semantics.
*   **Backpressure Hook**: Step 4 enforces the 32-frame ceiling. Implementations should keep the queue object ignorant of Virtual Time; the controller owns the pause/resume logic so encoder swaps don't impact policy.
*   **Paint Watchdog**: Step 8's watchdog uses the latest frame from `last_frame_buffer_` and increments `duplicated_frame_count`. The watchdog task must live on the UI thread to maintain ordering guarantees. Due to Virtual Time's asynchronous nature, `OnPaint` may update the buffer even when `waiting_for_paint_` is false.
*   **Timestamp Source of Truth**: Regardless of temporary stalls, timestamps come from `(frame_index / fps)` so rendered frames, metadata, and encoder packets share the same deterministic timeline.

### 3.6 Metadata Emission Pipeline
*   **Destination**: If the user passes `--metadata`, write to that path; otherwise derive `<output>.json`. Writes are atomic via temp file + rename to avoid partial results.
*   **Schema**: JSON with top-level sections `input`, `timing`, `warnings`, and `stats`. `input` mirrors CLI args; `timing` captures FPS, frame count, duration, drift, and queue high-water mark; `warnings` is an array of **unique** codes (e.g., `network_idle_timeout`, `encoder_stall_timeout`, `first_frame_timeout`); `stats` includes encoder throughput, `duplicated_frame_count` (number of frames where paint timeout occurred), and other counters.
*   **Producers**: The Virtual Time controller owns warning insertion (network idle fallback, paint watchdog). The encoder thread reports queue watermarks and FPS at the end. A final flush occurs after the encoder signals EOS completion.
*   **Failure Handling**: Metadata write failure prints a warning to stderr but does **not** abort the recording. The video file is preserved. Only video file write failure triggers an abort.

## 4. Key Algorithms

### 4.1 Absolute Time Calculation

To prevent floating-point drift over thousands of frames:

```cpp
// Correct way
double target_time_ms = (frame_index + 1) * (1000.0 / fps);
double current_budget = target_time_ms - cdp_current_virtual_time_base;
```

### 4.2 Pixel Buffer Copy

```cpp
// In CefRenderHandler::OnPaint
void OnPaint(...) {
   size_t buffer_size = width * height * 4;

   // Always update the last frame buffer (for timeout fallback)
   if (last_frame_buffer_.size() != buffer_size) {
       last_frame_buffer_.resize(buffer_size);
   }
   memcpy(last_frame_buffer_.data(), buffer, buffer_size);
   has_first_frame_ = true;

   // Only notify controller if we're waiting for a frame
   if (waiting_for_paint_) {
       waiting_for_paint_ = false;
       // Trigger next step
       CefPostTask(TID_UI, base::BindOnce(&VirtualTimeController::OnPaintReceived,
                                          controller_));
   }
}
```

### 4.3 CDP Policy Selection

```cpp
// In cdp_messages.h - SetVirtualTimePolicy helper
nlohmann::json params;
params["policy"] = policy;  // "pause" or "advance"

// Only add these parameters for non-pause policies
if (policy != "pause") {
    if (budget_ms > 0) {
        params["budget"] = budget_ms;
    }
    params["maxVirtualTimeTaskStarvationCount"] = max_virtual_time_task_starvation_count;
}
```

## 5. Security & Platform Specifics (macOS)

*   **App Bundle**: The build system constructs a valid `.app` structure with:
    *   Main executable: `cef-recorder.app/Contents/MacOS/cef-recorder`
    *   Framework: `cef-recorder.app/Contents/Frameworks/Chromium Embedded Framework.framework`
    *   5 Helper apps in Frameworks directory
*   **Helper Processes**:
    *   Separate executable with minimal `RecorderAppHelper` class
    *   Each helper type has its own `Info.plist`:
        *   Default: `cef-recorder Helper.app` (LSUIElement=true)
        *   Alerts: `cef-recorder Helper (Alerts).app` (LSUIElement=false, may show dialogs)
        *   GPU: `cef-recorder Helper (GPU).app` (LSUIElement=true)
        *   Plugin: `cef-recorder Helper (Plugin).app` (LSUIElement=true)
        *   Renderer: `cef-recorder Helper (Renderer).app` (LSUIElement=true)
*   **Sandbox**: Explicitly disabled via `CefSettings.no_sandbox = true` to allow access to local assets and file writing without complex entitlement setup.

### 5.1 Automatic Command-Line Flags

The following flags are automatically injected:

**Always Applied (via `OnBeforeCommandLineProcessing`):**
*   `--disable-gpu` - Force software rendering
*   `--disable-gpu-compositing` - Disable GPU compositor
*   `--no-sandbox` - Allow local file access
*   `--disable-extensions` - Disable Chrome extensions
*   `--disable-background-networking` - Disable background network activity
*   `--disable-sync` - Disable Chrome sync
*   `--disable-translate` - Disable translation services
*   `--disable-default-apps` - Disable default apps

**For `file://` URLs:**
*   `--allow-file-access-from-files` - Allow local file AJAX
*   `--disable-web-security` - Disable CORS for local files

## 6. Error Handling

*   **CDP Errors**: If `OnDevToolsMethodResult` contains an "error" dictionary, the application initiates an immediate abort sequence and dumps the error JSON to stderr.
*   **First Frame Timeout**: If the first `OnPaint` times out and no frame buffer exists, abort with `first_frame_timeout` error.
*   **Encoder Stall**: If encoder queue remains full for >10 seconds, log `encoder_stall_timeout` and abort gracefully.

## 7. Build System

### 7.1 Separate Source Sets

The CMake build system defines separate source sets for main and helper processes:

```cmake
# Main process sources (full implementation)
set(CEF_RECORDER_MAIN_SRCS
    src/main.cc
    src/app/recorder_app.h
    src/app/recorder_app.cc
    src/app/recorder_client.h
    src/app/recorder_client.cc
    src/browser/virtual_time_controller.h
    src/browser/virtual_time_controller.cc
    src/encoder/video_encoder_interface.h
    src/encoder/ffmpeg_encoder.h
    src/encoder/ffmpeg_encoder.cc
    src/utils/cdp_messages.h
)

# Helper process sources (minimal, no FFmpeg dependency)
set(CEF_RECORDER_HELPER_SRCS
    src/main_helper.cc
    src/app/recorder_app_helper.h
    src/app/recorder_app_helper.cc
)
```

### 7.2 Dependencies

*   **CEF**: `third-party/cef` (Binary Distribution)
*   **nlohmann/json**: `third-party/nlohmann` (Header-only). **Note**: Ensure file ends with newline to avoid compiler warnings.
*   **FFmpeg**: System installed (`pkg-config` detected for libavcodec, libavformat, libavutil, libswscale). Only linked to main process, not helpers.

## 8. Future Considerations

*   **Hardware Acceleration**: Replace `FFmpegEncoder` with `VideoToolboxEncoder`. The interface allows this swap without changing the UI thread logic.
*   **Audio Support**: Requires capturing `OnAudioStreamPacket`, maintaining a separate audio buffer queue, and muxing it in FFmpeg based on timestamps derived from Virtual Time.
*   **Signal Handling**: Add proper SIGINT/SIGTERM handlers for graceful shutdown on Ctrl+C.
