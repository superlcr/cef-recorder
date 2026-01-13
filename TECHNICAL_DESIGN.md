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
    *   Handles actual rasterization and GPU command execution.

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

## 3. Core Component Design

### 3.1 The Main Loop State Machine

To reconcile CEF's event loop with our linear recording logic, we implement a **Task-Based Asynchronous State Machine** within `VirtualTimeController`.

**States:**
1.  **Idle**: Waiting for browser creation or load.
2.  **WaitingForLoad**: `OnLoadStart` -> `OnLoadEnd`.
3.  **InitializingVirtualTime**: Sending initial `Emulation.setVirtualTimePolicy`.
4.  **Flow Control (Backpressure)**:
    *   Check `EncoderQueue` size.
    *   If size > 30 (threshold), post delayed task (pause Virtual Time) until consumer catches up.
5.  **Stepping**:
    *   Send `setVirtualTimePolicy` (Budget = Target - Current).
    *   Wait for `VirtualTimeBudgetExpired`.
6.  **Synchronization**:
    *   Check `PendingRequests` (Initial load only).
    *   If busy & time < MaxWait, retry.
    *   If idle or timeout, call `Invalidate()` (Force Repaint).
7.  **Capturing**:
    *   Wait for `OnPaint` (Real-time timeout: 50ms).
    *   If `OnPaint` fires: Push new frame to Encoder.
    *   If Timeout (Static content): Push **Previous Frame** (Clone).
    *   Loop back to **Flow Control**.

### 3.2 Chrome DevTools Protocol (CDP) Integration

We use the Native C++ API `CefBrowserHost::SendDevToolsMessage` instead of WebSockets.

**Implementation Details:**
*   **Observer**: `VirtualTimeController` implements `CefDevToolsMessageObserver`.
*   **MethodId**: We must maintain a strictly incrementing `message_id` to map Responses (ACKs) to Requests.
*   **Events**: We subscribe to specific events:
    *   `Emulation.virtualTimeBudgetExpired`
    *   `Network.requestWillBeSent` (Optional, for stricter sync)
    *   `Network.loadingFinished` (Optional)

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
*   **Timeout**: A global watchdog task checks if `FrameIndex` has not advanced for `N` seconds. If triggered, performs emergency dump and exit.

## 7. Future Considerations

*   **Hardware Acceleration**: Replace `SoftwareEncoderImpl` with `VideoToolboxEncoderImpl`. The interface allows this swap without changing the UI thread logic.
*   **Audio Support**: Requires capturing `OnAudioStreamPacket`, maintaining a separate audio buffer queue, and muxing it in FFmpeg based on timestamps derived from Virtual Time.
