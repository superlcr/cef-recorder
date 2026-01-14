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
*   **Renderer Process (Helper)**:
    *   Executes JavaScript, Layout, and Paint.
    *   Controlled by the Browser Process via standard IPC and CDP.
*   **GPU Process (Helper)**:
    *   In our software rendering mode (`--disable-gpu`), this process is either not spawned or runs in a minimal capacity. All rasterization happens in software within the Renderer process.

### 2.2 Directory Structure (Proposed)

```text
cef-recorder/
├── CMakeLists.txt                  # Build configuration
├── REQUIREMENTS.md                 # Product Requirements
├── TECHNICAL_DESIGN.md             # This file
├── src/
│   ├── main.cc                     # Entry point (Process Forking)
│   ├── app/
│   │   ├── recorder_app.{h,cc}     # CefApp implementation
│   │   └── recorder_client.{h,cc}  # CefClient & CefRenderHandler implementation(OSR)
│   ├── browser/
│   │   └── virtual_time_controller.{h,cc} # Manages CDP & Time Stepping
│   ├── encoder/
│   │   ├── video_encoder_interface.h
│   │   └── ffmpeg_encoder.{h,cc}   # Abstracted FFmpeg logic
│   └── utils/
│       └── cdp_messages.h          # JSON helpers for CDP
├── resources/
│   └── mac/                        # Info.plist files
└── third-party/
    ├── cef/                        # CEF Binary Distribution
    ├── nlohmann/                   # JSON library
    └── ffmpeg/                     # FFmpeg headers (if not system installed)
```

### 2.3 Headless Execution Model
*   The Browser process creates an off-screen window (`CefWindowInfo::SetAsWindowless`) sized to the requested viewport; no Cocoa `NSWindow` or GPU-backed CALayer is ever shown.
*   macOS App Bundle requirements (Info.plist, helper executable) are still honored to satisfy CEF, but helpers run without UI surfaces (`LSUIElement=true`).
*   All frame transport occurs through `CefRenderHandler::OnPaint`; the UI thread owns the pixel buffer until it has been copied into an encoder queue slot, ensuring deterministic ownership and no GUI dependencies.

### 2.4 Rendering Mode

*   **Software Rendering**: We explicitly use `--disable-gpu --disable-gpu-compositing` to force pure software rasterization. This avoids known GPU-related instabilities in CEF OSR mode on macOS and eliminates the GPU readback overhead that would otherwise be required to transfer pixels from GPU to system memory.
*   **Frame Triggering**: We use `CefBrowserHost::Invalidate()` to request repaints. This is more stable than `SendExternalBeginFrame()` which has known issues ([CEF Issue #2800](https://github.com/chromiumembedded/cef/issues/2800)). A 50ms watchdog handles static content that doesn't trigger `OnPaint`.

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
    *   Call `CefBrowserHost::Invalidate(PET_VIEW)` to request a repaint.
    *   This triggers the compositor to produce a new frame if content has changed.
8.  **Capturing**:
    * Start a **50 ms watchdog** (wall-time, scheduled UI thread task, never a blocking sleep).
    * If `OnPaint` fires before watchdog: Push new frame to Encoder, cancel watchdog, proceed to next iteration.
    * If watchdog fires first (static content, no visual change): Duplicate the previous frame, increment `duplicated_frame_count` in stats, and proceed. This is expected for static pages.
    * **First Frame Requirement**: The very first frame **must** succeed. If the first `OnPaint` times out, abort with an error—there's no previous frame to duplicate, and a black frame would indicate a broken page.

### 3.2 Chrome DevTools Protocol (CDP) Integration

We use the Native C++ API `CefBrowserHost::SendDevToolsMessage` instead of WebSockets.

**Implementation Details:**

*   **Observer**: `VirtualTimeController` implements `CefDevToolsMessageObserver`.
*   **MethodId**: We must maintain a strictly incrementing `message_id` to map Responses (ACKs) to Requests.
*   **CDP Methods Used**:
    *   `Emulation.setVirtualTimePolicy` - Control virtual time advancement
    *   `Network.enable` - Enable network request tracking
*   **Events Subscribed**:
    *   `Emulation.virtualTimeBudgetExpired` - Virtual time budget exhausted
    *   `Network.requestWillBeSent` - Track in-flight requests
    *   `Network.loadingFinished` / `Network.loadingFailed` - Track request completion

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
*   **Paint Watchdog**: Step 8's watchdog clones the previous frame and increments `duplicated_frame_count`. The watchdog task must live on the UI thread to maintain ordering guarantees.
*   **Timestamp Source of Truth**: Regardless of temporary stalls, timestamps come from `(frame_index / fps)` so rendered frames, metadata, and encoder packets share the same deterministic timeline.

### 3.6 Metadata Emission Pipeline
*   **Destination**: If the user passes `--metadata`, write to that path; otherwise derive `<output>.json`. Writes are atomic via temp file + rename to avoid partial results.
*   **Schema**: JSON with top-level sections `input`, `timing`, `warnings`, and `stats`. `input` mirrors CLI args; `timing` captures FPS, frame count, duration, drift, and queue high-water mark; `warnings` is an array of **unique** codes (e.g., `network_idle_timeout`, `encoder_stall_timeout`, `first_frame_timeout`); `stats` includes encoder throughput, `duplicated_frame_count` (number of frames duplicated due to static content), and other counters. Note: `paint_timeout` occurrences are tracked as `duplicated_frame_count` in stats, not as repeated warnings.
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
   auto frame = std::make_shared<FrameData>(buffer_size); // Or from a memory pool
   memcpy(frame->data(), buffer, buffer_size);

   encoder_queue_->Enqueue(frame);

   // Trigger next step
   CefPostTask(TID_UI, base::Bind(&VirtualTimeController::NextStep, controller_));
}
```

## 5. Security & Platform Specifics (macOS)

*   **App Bundle**: The build system must construct a valid `.app` structure.
*   **Helper Process**:
    *   Must be a separate executable (or symlink logic) inside `Contents/Frameworks`.
    *   Must have `Info.plist` with `LSUIElement=true`.
*   **Sandbox**: Explicitly disabled via `CefSettings.no_sandbox = true` to allow access to local assets and file writing without complex entitlement setup.

## 6. Error Handling

*   **CDP Errors**: If `OnDevToolsMethodResult` contains an "error" dictionary, the application initiates an immediate abort sequence and dumps the error JSON to stderr.
*   **Global Stall Timeout**: A global watchdog task checks if `FrameIndex` has not advanced for **30 seconds** (wall-time). If triggered, logs `global_stall_timeout` warning, performs emergency metadata dump, and exits with error code.

## 7. Future Considerations

*   **Hardware Acceleration**: Replace `SoftwareEncoderImpl` with `VideoToolboxEncoderImpl`. The interface allows this swap without changing the UI thread logic.
*   **Audio Support**: Requires capturing `OnAudioStreamPacket`, maintaining a separate audio buffer queue, and muxing it in FFmpeg based on timestamps derived from Virtual Time.
