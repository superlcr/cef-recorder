# Requirements Document: CEF Off-Screen Deterministic Recorder (Finalized)

## 1. 项目概述 (Overview)
本项目旨在开发一款基于 C++ 和 CEF (Chromium Embedded Framework) 的高性能视频生成工具。尽管其交互形式为命令行接口 (CLI)，但在 macOS 平台上，它将严格遵循 **macOS App Bundle (.app)** 的多进程架构标准，以确保 GPU 加速、窗口服务连接及 CEF 稳定性的完整支持。

该工具的核心功能是接收网页输入（支持本地文件 `file://` 或 HTTP/HTTPS URL），利用离线渲染（OSR）和 Chrome DevTools Protocol (CDP) 的 **虚拟时间策略**，将非确定性的网页加载渲染过程转化为**帧驱动**的确定性流程，最终生成指定帧率的高质量 MP4 视频。

## 2. 核心技术策略 (Core Technical Strategy)

### 2.1 确定性渲染与同步机制 (Deterministic Rendering)
*   **虚拟时间控制 (Virtual Time)**：
    *   不仅依赖 `OnPaint`，必须集成 CDP 协议。使用 `Emulation.setVirtualTimePolicy` 接管浏览器时钟。
    *   渲染循环不依赖系统挂钟，而是主动步进 (`step`)。确保生成的视频在时间轴上绝对准确（例如：动画在 60fps 视频中严格按帧推进）。
*   **资源加载与超时策略**：
    *   **策略**：每帧渲染前，必须等待 **Network Idle** (网络静默，即无 Pending 请求)。
    *   **超时控制**：必须设定 `frame_load_timeout` (如 2000ms)。如果网页在超时时间内无法达到网络静默或 Ready 状态，视为**严重错误**，终止录制并报错。这符合“网页主要在本地，理应快速加载”的预期。

### 2.2 编码架构 (Encoding Architecture)
*   **接口设计**：设计抽象基类 `VideoEncoder`，解耦帧数据的获取与编码实现。
*   **MVP 实现**：
    *   优先实现 **Software Encoding (x264)**。利用 CPU 的稳定性确保录制成功率，避免早期引入 GPU 编码的复杂兼容性问题。
    *   **性能考量**：对于离线渲染，由于渲染速度可能远快于实时（例如 1秒生成 5秒内容），x264 的 `ultrafast` 或 `veryfast` 预设通常足以满足“跑满 CPU”的需求，且质量可控。
*   **扩展性**：保留未来接入 VideoToolbox (macOS) / NVENC (Windows) 的接口能力。

### 2.3 多进程架构 (Multi-Process Architecture)
*   **macOS 特性**：
    *   主进程 (`cef-recorder.app/Contents/MacOS/cef-recorder`)：负责逻辑控制、CDP 交互、视频编码。
    *   辅助进程 (`.../Contents/Frameworks/cef-recorder Helper.app`)：负责渲染 (Renderer)、GPU 处理等。这是 CEF 在 macOS 上稳定运行的唯一方式。

---

## 3. 功能需求规格 (Functional Specifications)

### 3.1 输入接口 (CLI)
尽管是 App Bundle，用户将通过终端直接调用核心二进制文件：

```bash
# 调用示例
./cef-recorder.app/Contents/MacOS/cef-recorder \
  --url="file:///Users/me/assets/index.html" \
  --output="output.mp4" \
  --width=1920 \
  --height=1080 \
  --fps=60 \
  --duration=10 \
  --cef-windowless-rendering-enabled=1 \
  --cef-force-device-scale-factor=1 \
  --cef-mute-audio=1
```

### 3.2 渲染生命周期 (基于 Task 的异步状态机)
由于 CEF 的 `CefRunMessageLoop` 是阻塞式的，我们不能使用传统的 `while` 循环，必须采用**基于 Task 的异步状态机 (Task-based Asynchronous State Machine)** 模式来驱动渲染流程，同时通过紧凑的 Task 调度最大化性能（即“Tick 推演完马上下一帧”）。

1.  **Initialize**: 启动 CEF 主进程，挂载 Helper 进程，运行 `CefRunMessageLoop`。
2.  **State: LOAD**: 加载 URL。
3.  **State: PREPARE**:
    *   页面加载完成 (OnLoadEnd)。
    *   发送 CDP 指令 `Emulation.setVirtualTimePolicy` (暂停时间，budget=0)。
    *   等待 CDP ACK 确认。
4.  **State: RECORDING_LOOP (递归调度)**:
    *   **Action**: 发送 CDP 指令 `emulation.setVirtualTimePolicy`。
        *   **时间精度控制**：严禁使用固定的 `1000/FPS` 增量，以防浮点误差累积导致音画不同步。
        *   **算法**：使用 **基于帧号的绝对时间计算**。
            *   `TargetVirtualTime = (FrameIndex + 1) * 1000.0 / FPS`
            *   `CurrentBudget = TargetVirtualTime - LastVirtualTime`
    *   **Wait**: 监听 `VirtualTimeBudgetExpired` 事件（表示浏览器内部时间已推进完毕）。
    *   **Check**: 检查是否有 Pending Network Requests。
        *   *如有*: 调度一个短延时 Task (e.g., 10ms)，重复 Check 步骤（含超时计数）。
        *   *如无*: 发送 `CefBrowserHost::Invalidate` 强制重绘。
    *   **Capture**: 在 `OnPaint` 回调中：
        *   执行 `memcpy` 将帧数据拷入编码队列。
        *   **关键**: 在 `OnPaint` 结束前，立即通过 `CefPostTask(TID_UI)` 触发下一次 **RECORDING_LOOP**。这保证了无缝衔接，没有无意义的 sleep。
5.  **State: FINISH (Graceful Shutdown)**:
    *   **Stop Input**: 达到录制时长，停止向编码队列 Push 数据。
    *   **Flush Encoder**: 调用编码器 `Finish()`，主线程进入 **异步等待状态**，等待编码线程完成缓冲写入（确保 MP4 moov atom 完整）。
    *   **Close Browser**: 收到编码器完成的回调/信号后，调用 `browser->GetHost()->CloseBrowser(true)`。
    *   **Quit Application**: 在 `CefLifeSpanHandler::OnBeforeClose` 回调中，执行 `CefQuitMessageLoop()`，从而让 `main` 函数返回，进程安全退出。

### 3.3 输出模块
*   **CDP 通信**：
    *   严禁使用 socket。必须使用 **Native API (`CefBrowserHost::SendDevToolsMessage`)**。
    *   **强校验机制**：因为手动构造 JSON 存在版本兼容风险，必须实现 `CefDevToolsMessageObserver`。当收到包含 `error` 字段的响应时，**强制打印红色错误日志并终止录制**，绝不允许 CDP 指令静默失败。同时，程序启动时应打印 CEF/Chromium 版本号以便排查协议变更。
*   **视频编码**：
    *   **色彩转换**：RGBA -> YUV420P 的转换必须在 **编码线程** 中进行，严禁阻塞 UI 线程。
    *   **内存策略**：MVP 阶段在 `OnPaint` 中使用朴素的 `memcpy` 深拷贝至编码队列，确保线程安全。
    *   **缩放策略**：强制使用 `1x` 缩放 (`--force-device-scale-factor=1`)，确保 Viewport 尺寸 == 物理 Buffer 尺寸 == 视频编码分辨率，避免 Retina 带来的性能损耗和尺寸错配。

---

## 4. 技术架构 (Technical Architecture)

### 4.1 模块划分
*   **Main (Entry Point)**:
    *   **统一入口策略**：`main.cc` 同时作为主程序和 Helper 进程的入口。
    *   **早期分流**：启动时首先调用 `CefExecuteProcess`。如果返回码 `>=0`，说明是 Helper 进程（Renderer/GPU/Zygote），立即退出 (`exit(code)`)。只有返回 `-1` 时才继续作为 Browser 进程初始化。
*   **AppControl**: 负责 Browser 进程的生命周期管理，解析命令行参数。
*   **RenderClient**: 继承 `CefRenderHandler`，实现 OSR 回调。
*   **VirtualTimeManager**: 负责构造和发送 CDP JSON 指令，管理时间步进状态。
*   **EncoderPipeline**:
    *   `EncoderInterface`: 定义 `Init(w, h, fps)`, `AddFrame(buffer)`, `Finish()`。
    *   `SoftwareEncoderImpl`: 基于 ffmpeg + libx264 实现。
*   **IPC/DevToolsClient**: 处理与 CEF 内部 DevTools 的 websocket/message 交互。

### 4.2 依赖库
*   **CEF (Chromium Embedded Framework)**: 已存在于 `third-party/cef`。
*   **FFmpeg**: 用于视频编码 (libavcodec, libavformat, libswscale)。
*   **nlohmann/json**: 用于解析和构造 CDP 协议的 JSON 数据，已存在于 `third-party/nlohmann`。

---

## 5. 开发环境与构建配置 (Development Environment & Build)

### 5.1 构建系统
*   **CMake**: 必须处理复杂的 App Bundle 逻辑。
*   **Target 结构**:
    1.  `cef_recorder` (主 App Bundle)
    2.  `cef_recorder_helper` (辅助 App Bundle，需不需要独立 Target 视 CMake 宏而定)
*   **CMake 关键逻辑**:
    *   使用 CEF 提供的 `cef_app` 宏或类似 `add_logic_app_bundle` 的逻辑。
    *   必须正确处理 `Info.plist` 的生成和拷贝。
    *   必须执行 `COPY_FILES` 步骤将 CEF 框架拷贝到 Bundle 中。

### 5.2 依赖管理
*   **nlohmann_json**: 推荐使用 `FetchContent` 或 `find_package` 引入。
*   **FFmpeg**: 通过 `find_package(FFmpeg REQUIRED)` 或 `pkg-config` 引入系统库。

## 6. 风险评估与安全策略
1.  **Helper 进程签名**: 在本地开发时，macOS 可能对未签名的 Helper 进程有弹窗或权限限制，可能需要 ad-hoc 签名。
2.  **GPU OSR 兼容性 & Dummy Window**:
    *   某些特定的 WebGL 操作在 Windowless 模式下可能表现不一致。
    *   若遇到 `OnPaint` 完全不触发且无法通过 Invalidate 修复的情况，可能需要在 macOS 上创建一个不可见（1x1 像素）的 **Dummy NSWindow** 来“欺骗”合成器，使其认为窗口可见。这将作为备选方案。
3.  **Strict Timeout**: 严格的超时报错机制意味着对输入网页的质量要求极高，任何死链或极慢的第三方资源都会导致任务失败。
4.  **Sandbox 禁用**: 为确保工具能无障碍读取本地文件资源 (`file://`)，默认配置将追加 `--no-sandbox` 参数。这在离线工具场景下是可接受的，但应在文档中注明安全隐含。
