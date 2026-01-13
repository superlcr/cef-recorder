# Product Requirements Document (PRD): CEF Off-Screen Deterministic Recorder

## 1. Executive Summary
The goal of this project is to build a high-performance, deterministic video generation tool using C++ and CEF (Chromium Embedded Framework). While operating as a CLI tool for automation, it adheres to macOS native App Bundle architecture to ensure full GPU and stability support. It leverages "Virtual Time" to decouple rendering speed from playback speed, ensuring high-quality, jitter-free video output regardless of machine performance.

## 2. Product Specifications

### 2.1 Core Features
| Feature ID | Description | Acceptance Criteria |
| :--- | :--- | :--- |
| **F-01** | **Deterministic Rendering** | Video duration/speed is mathematically exact. Includes **Paint Timeout** fallback to duplicate frames if content is static. <br> *Implementation*: CDP Virtual Time Policy + Watchdog. |
| **F-02** | **Full Resource Loading** | Wait for network idle before starting. Includes **Max Wait Timeout** to prevent hangs. <br> *Implementation*: Network Quiescence + Hard Limit. |
| **F-03** | **Offline Encoding** | High-speed x264 encoding. Includes **Backpressure** to pause rendering if encoder lags, preventing OOM. <br> *Implementation*: Threaded FFmpeg + Queue Limit. |
| **F-04** | **Arbitrary Input** | Support `http(s)://` and `file://` protocols. |
| **F-05** | **Robust CLI** | Standard UNIX-style flags. **Audio is NOT supported** (Silent MP4 output). |

### 2.2 User Interface (CLI)

**Usage:**
```bash
./cef-recorder.app/Contents/MacOS/cef-recorder [options]
```

**Options:**
*   `--url <string>`: Target URL (required).
*   `--output <string>`: Output MP4 path (required).
*   `--width <int>`: Output width (default: 1920).
*   `--height <int>`: Output height (default: 1080).
*   `--fps <int>`: Target frame rate (default: 30).
*   `--duration <float>`: Recording duration in seconds (required).
*   `--max-idle-wait <int>`: Max time (ms) to wait for initial load (default: 5000).
*   `--cef-force-device-scale-factor <int>`: Force scale factor (default: 1).
*   `--cef-mute-audio`: Force mute audio (implicit default).

---

## 3. Technical Requirements

### 3.1 Architecture Constraints
1.  **Process Model**: Must use CEF multi-process architecture (Browser + Renderer).
    *   *Constraint*: Single binary entry point (`main.cc`) acting as both Main and Helper process via checking `CefExecuteProcess` return value.
2.  **Concurrency**:
    *   Rendering Loop must run on **UI Thread** (Main Thread).
    *   Encoding must run on a background **Encoder Thread**.
    *   No blocking `sleep` on UI thread.
3.  **Platform (macOS)**:
    *   Must handle `Info.plist` and `Frameworks` structure properly.
    *   Helper process must be bundled.

### 3.2 Key Technical Decisions
1.  **Rendering Sync**:
    *   Use **Task-Based Asynchronous State Machine** instead of `while` loops.
    *   Logic: `Advance Time` -> `Wait Budget` -> `Check Network` -> `Invalidate` -> `OnPaint` -> `Copy` -> `Next`.
2.  **Safety Mechanisms**:
    *   **Paint Timeout**: Resend previous frame if `OnPaint` isn't triggered within 50ms relative wall-time.
    *   **Graceful Shutdown**: Wait for encoder flush before killing browser process.
3.  **Accuracy (Time)**:
    *   Calculate budget using absolute frame index to avoid floating-point drift: `Target = (FrameIdx / FPS) * 1000`.

### 3.3 Dependencies
*   **CEF**: `third-party/cef` (Binary Distribution).
*   **nlohmann/json**: `third-party/nlohmann` (Header-only).
*   **FFmpeg**: System installed (`pkg-config` detected).
*   **CMake**: 3.21+

---

## 4. Development & Delivery Roadmap

### Phase 1: Skeleton & Build System (Current)
*   [x] Analysis & Requirements.
*   [x] CMake Setup for macOS App Bundle.
*   [ ] Minimal `main.cc` (Entry Point).

### Phase 2: Core Rendering Engine
*   [ ] `RecorderApp` & `RecorderClient` setup.
*   [ ] OSR (Windowless) painting to memory buffer.
*   [ ] FFmpeg integration (Save raw frames to MP4).

### Phase 3: Deterministic Control
*   [ ] `VirtualTimeController` implementation (CDP).
*   [ ] Network Idle detection logic.
*   [ ] Sync logic integration.

### Phase 4: Hardening
*   [ ] Error handling (CDP errors).
*   [ ] CLI Argument parsing.
*   [ ] Signal handling.

## 5. Risk Register
1.  **Retina Scaling**: Forced to 1x via `--force-device-scale-factor=1` to align viewport/buffer.
2.  **CDP Versioning**: Protocol commands might change; strict error checking required.
3.  **Zombie Processes**: Improper shutdown might leave Helper processes; Graceful Shutdown logic mitigation.
4.  **Sandbox**: Disabled (`--no-sandbox`) to allow local file access.

