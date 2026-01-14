# Product Requirements Document (PRD): CEF Off-Screen Deterministic Recorder

## 1. Executive Summary
The goal of this project is to build a high-performance, deterministic video generation tool using C++ and CEF (Chromium Embedded Framework). While operating as a CLI tool for automation, it adheres to macOS native App Bundle architecture to ensure stability and proper process management. The application is strictly headless: it never exposes a GUI window and relies on CEF's Off-Screen Rendering (OSR) path to paint into memory buffers. It leverages "Virtual Time" to decouple rendering speed from playback speed, ensuring high-quality, jitter-free video output regardless of machine performance.

## 2. Product Specifications

### 2.1 Core Features
| Feature ID | Description | Acceptance Criteria |
| :--- | :--- | :--- |
| **F-01** | **Deterministic Rendering** | Video duration/speed is mathematically exact. Every Virtual Time step produces at most one `OnPaint` event and exactly one encoded frame. Includes **Paint Timeout** fallback to duplicate frames if content is static. <br> *Implementation*: CDP Virtual Time Policy + Watchdog. |
| **F-02** | **Full Resource Loading** | Wait for **Startup Network Idle** before starting. Includes **Max Wait Timeout** to prevent hangs. <br> *Implementation*: Network Quiescence + Hard Limit. |
| **F-03** | **Offline Encoding** | High-speed x264 encoding. Includes **Backpressure** to pause rendering if encoder lags, preventing OOM. <br> *Implementation*: Threaded FFmpeg + Queue Limit. |
| **F-04** | **Arbitrary Input** | Support `http(s)://` and `file://` protocols. |
| **F-05** | **Robust CLI** | Standard UNIX-style flags. **Audio is NOT supported** (Silent MP4 output). |
| **F-06** | **Run Metadata** | Each recording emits a JSON metadata file describing inputs, timing stats, and warnings (e.g., idle timeout). The file must explicitly flag any non-ideal conditions that occurred. |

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
*   `--metadata <string>`: Optional path for the metadata JSON output. Defaults to `<output>.json` when omitted.

### 2.3 Implicit Behaviors & Artifacts

*   **Software Rendering Flags**: Always inject `--disable-gpu` and `--disable-gpu-compositing` to force pure software rasterization. This avoids macOS GPU instabilities in CEF OSR mode and simplifies the rendering pipeline.
*   **Sandbox Disabled**: Always inject `--no-sandbox` to allow local file access and simplify deployment. This is acceptable for a CLI tool processing trusted content.
*   **File Scheme Auto-Flags**: `file://` URLs automatically inject `--allow-file-access-from-files` and `--disable-web-security` into CEF helper processes so local assets work without extra CLI switches.
*   **Metadata Output**: Absent `--metadata`, the recorder emits `<output>.json`. Writes are atomic (temp + rename). Metadata write failure prints a warning to stderr but does **not** abort the recording—the video file is preserved.
*   **Metadata Schema**: JSON with top-level sections `input`, `timing`, `warnings`, and `stats`. `warnings` is an array of **unique** machine-readable codes such as `network_idle_timeout` or `encoder_stall_timeout`. Frame duplication due to static content is tracked as `duplicated_frame_count` in `stats`, not as repeated warnings.

---

### 2.4 Performance & Determinism Targets
*   **Frame Loop Discipline**: The UI thread drives `Advance Virtual Time -> Await OnPaint -> Queue Frame -> Trigger Next Step`, ensuring a GUI-less, one-frame-in/one-frame-out pipeline.
*   **Throughput Goal**: Sustain deterministic 1920x1080 @ 30 FPS recording on Apple Silicon (M2-class) with zero drift and <10 duplicated frames over 10 minutes. Stretch goal: 4K @ 30 FPS if the encoder keeps up.
*   **Queue Bounds**: Encoder queue hard limit of 32 frames (~256 MB @ 1080p) to cap memory. Virtual Time pauses before the limit is exceeded.
*   **Timing Accuracy**: Timestamps derive from `frame_index / fps`, never wall clock time, yielding <1 ms drift per 10k frames.
*   **Startup Latency**: Recording begins only after **Startup Network Idle** is satisfied or `--max-idle-wait` elapses; the latter logs a warning but still proceeds deterministically.
*   **Metadata Logging**: Every run writes metadata capturing CLI inputs, frame counts, queue high-water mark, and any warnings (network timeout, duplicated frames) to the path defined by `--metadata` or `<output>.json`.

## 3. Technical Requirements

### 3.1 Architecture Constraints
1.  **Process Model**: Must use CEF multi-process architecture (Browser + Renderer).
    *   *Constraint*: Single binary entry point (`main.cc`) acting as both Main and Helper process via checking `CefExecuteProcess` return value.
2.  **Concurrency**:
    *   Rendering Loop must run on **UI Thread** (Main Thread) even though no GUI window exists.
    *   Encoding must run on a background **Encoder Thread**.
    *   No blocking `sleep` on UI thread.
3.  **Platform (macOS)**:
    *   Must handle `Info.plist` and `Frameworks` structure properly.
    *   Helper process must be bundled.

### 3.2 Key Technical Decisions
1.  **Rendering Sync**:
    *   Use **Task-Based Asynchronous State Machine** instead of `while` loops.
    *   Logic: `Advance Virtual Time` → `Wait Budget Expired` → `Frame Network Sync` → `Invalidate` → `OnPaint (or 50ms timeout)` → `Copy/Duplicate` → `Next`.
2.  **Safety Mechanisms**:
    *   **Paint Timeout**: Duplicate previous frame if `OnPaint` isn't triggered within 50ms wall-time. Expected for static content.
    *   **Encoder Stall Timeout**: If encoder queue remains full for >10 seconds, abort gracefully and log `encoder_stall_timeout` warning.
    *   **Graceful Shutdown**: Wait for encoder flush before killing browser process.
3.  **Accuracy (Time)**:
    *   Calculate budget using absolute frame index to avoid floating-point drift: `Target = (FrameIdx / FPS) * 1000`.

### 3.3 Dependencies
*   **CEF**: `third-party/cef` (Binary Distribution).
*   **nlohmann/json**: `third-party/nlohmann` (Header-only).
*   **FFmpeg**: System installed (`pkg-config` detected).
*   **CMake**: 3.21+

### 3.4 Definitions & Assumptions
*   **Startup Network Idle**: Used for initial load. Achieved when (a) CEF reports zero in-flight requests for at least 500 ms and (b) no new `Network.requestWillBeSent` events arrive during that window. If the condition is not met before `--max-idle-wait`, the run logs a warning and proceeds.
*   **Frame Network Sync**: Used during the recording loop. Unlike the strict startup idle, this check returns **immediately** if zero requests are in-flight to maximize throughput. If requests are pending, it waits until they complete with a **100 ms wall-time timeout**, ensuring dynamic content (AJAX, lazy-loaded images) is captured without blocking indefinitely.
*   **Paint Timeout**: 50 ms wall-time watchdog measured via a delayed UI thread task. On timeout, duplicate the previous frame instead of blocking or sleeping.
*   **Headless Enforcement**: OSR buffer size always matches `--width/--height` and no Cocoa `NSWindow`/`NSView` is created; rendering exclusively targets memory buffers.
*   **File Access**: See §2.3 for the automatic `file://` handling. The absence of those flags is treated as a configuration bug.
*   **Metadata File**: Schema and defaults live in §2.3. Metadata write failure is non-fatal (see §2.3).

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
*   [ ] Startup Network Idle & Frame Sync logic.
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

