# CEF Off-Screen Deterministic Recorder

基于 CEF (Chromium Embedded Framework) 的离屏确定性视频录制工具。使用 Virtual Time 技术实现与机器性能无关的精确帧同步录制。

## 功能特性

- **确定性渲染**: 使用 CDP Virtual Time 控制，每帧时间精确可控
- **离屏录制**: 纯软件渲染，无需 GUI 窗口
- **高性能编码**: FFmpeg x264 多线程编码，支持背压控制
- **灵活输入**: 支持 `http(s)://` 和 `file://` 协议

## 项目结构

```
cef-recorder/
├── CMakeLists.txt              # 构建配置
├── REQUIREMENTS.md             # 产品需求文档
├── TECHNICAL_DESIGN.md         # 技术设计文档
├── src/
│   ├── main.cc                 # 主进程入口
│   ├── main_helper.cc          # Helper 进程入口
│   ├── app/
│   │   ├── recorder_app.{h,cc}         # 主进程 CefApp
│   │   ├── recorder_app_helper.{h,cc}  # Helper 进程 CefApp
│   │   └── recorder_client.{h,cc}      # CefClient & 渲染处理
│   ├── browser/
│   │   └── virtual_time_controller.{h,cc}  # Virtual Time 控制器
│   ├── encoder/
│   │   ├── video_encoder_interface.h   # 编码器接口
│   │   └── ffmpeg_encoder.{h,cc}       # FFmpeg 编码实现
│   └── utils/
│       └── cdp_messages.h      # CDP 消息辅助函数
├── resources/
│   └── mac/                    # macOS Info.plist 文件
├── test/
│   └── test_page.html          # 测试页面
└── third-party/
    ├── cef/                    # CEF 二进制发行版
    └── nlohmann/               # JSON 库 (header-only)
```

## 构建

### 依赖

- macOS (Apple Silicon / Intel)
- CMake 3.21+
- FFmpeg (通过 Homebrew 安装)
- CEF 二进制发行版 (放置于 `third-party/cef/`)

### 安装依赖

```bash
# 安装 FFmpeg
brew install ffmpeg

# 安装 CMake (如未安装)
brew install cmake
```

### 编译

```bash
# 创建构建目录
mkdir build && cd build

# 配置 (Release 模式)
cmake -DCMAKE_BUILD_TYPE=Release ..

# 编译
make -j$(sysctl -n hw.ncpu)
```

构建完成后，App Bundle 位于 `build/Release/cef-recorder.app`。

## 使用

### 命令行参数

```
./cef-recorder.app/Contents/MacOS/cef-recorder [options]

必选参数:
  --url=<string>        目标 URL
  --output=<string>     输出 MP4 路径
  --duration=<float>    录制时长 (秒)

可选参数:
  --width=<int>         输出宽度 (默认: 1920)
  --height=<int>        输出高度 (默认: 1080)
  --fps=<int>           帧率 (默认: 30)
  --max-idle-wait=<int> 最大等待加载时间 ms (默认: 5000)
  --metadata=<string>   元数据 JSON 输出路径 (默认: <output>.json)
```

### 录制测试页面

```bash
# 录制本地测试页面 (3秒)
./build/Release/cef-recorder.app/Contents/MacOS/cef-recorder \
  --url="file://$(pwd)/test/test_page.html" \
  --output="/tmp/test_recording.mp4" \
  --duration=3 \
  --fps=30 \
  --width=1920 \
  --height=1080
```

### 录制网页

```bash
# 录制网页 (10秒)
./build/Release/cef-recorder.app/Contents/MacOS/cef-recorder \
  --url="https://example.com" \
  --output="/tmp/web_recording.mp4" \
  --duration=10
```

### 查看录制结果

```bash
# 播放录制的视频
open /tmp/test_recording.mp4

# 查看元数据
cat /tmp/test_recording.mp4.json
```

## 输出

录制完成后生成:

1. **MP4 视频文件**: H.264 编码，无音轨
2. **JSON 元数据文件**: 包含输入参数、时间统计、警告信息等

元数据示例:
```json
{
  "input": {
    "url": "file:///path/to/test_page.html",
    "width": 1920,
    "height": 1080,
    "fps": 30,
    "duration": 3.0
  },
  "timing": {
    "total_frames": 90,
    "actual_duration_ms": 3000
  },
  "stats": {
    "duplicated_frame_count": 0,
    "queue_high_water_mark": 5
  },
  "warnings": []
}
```

## 注意事项

- 输出为静音视频 (不支持音频录制)
- 使用软件渲染模式，避免 GPU 相关问题
- `file://` URL 会自动启用本地文件访问权限
