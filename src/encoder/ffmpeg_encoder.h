// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - FFmpeg Encoder

#ifndef CEF_RECORDER_ENCODER_FFMPEG_ENCODER_H_
#define CEF_RECORDER_ENCODER_FFMPEG_ENCODER_H_

#include <string>
#include <memory>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <atomic>
#include <vector>

#include "encoder/video_encoder_interface.h"

// Forward declarations for FFmpeg types
struct AVFormatContext;
struct AVCodecContext;
struct AVStream;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace cef_recorder {

// Frame data for the encoding queue
struct FrameData {
    std::vector<uint8_t> buffer;
    int width;
    int height;
    int64_t pts;

    FrameData(size_t size, int w, int h, int64_t p)
        : buffer(size), width(w), height(h), pts(p) {}
};

// FFmpeg-based video encoder with threaded encoding
class FFmpegEncoder : public VideoEncoderInterface {
public:
    // Constructor that initializes immediately
    FFmpegEncoder(const std::string& output_path, int width, int height, int fps);

    // Destructor
    ~FFmpegEncoder() override;

    // VideoEncoderInterface implementation
    bool Initialize(const std::string& output_path,
                    int width, int height, int fps) override;
    bool EncodeFrame(const uint8_t* buffer, int width, int height) override;
    bool Finalize() override;
    int GetQueueSize() const override;
    bool IsInitialized() const override { return initialized_; }

private:
    // Encoder thread function
    void EncoderThreadFunc();

    // Encode a single frame (called from encoder thread)
    bool EncodeFrameInternal(const FrameData& frame);

    // Flush the encoder
    bool FlushEncoder();

    // FFmpeg contexts
    AVFormatContext* format_ctx_ = nullptr;
    AVCodecContext* codec_ctx_ = nullptr;
    AVStream* stream_ = nullptr;
    SwsContext* sws_ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;

    // Encoder settings
    std::string output_path_;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 0;

    // Frame counter (for PTS calculation)
    std::atomic<int64_t> frame_count_{0};

    // Encoding thread
    std::thread encoder_thread_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::queue<std::unique_ptr<FrameData>> frame_queue_;

    // Queue limits for backpressure
    static constexpr int kMaxQueueSize = 32;

    // State flags
    std::atomic<bool> initialized_{false};
    std::atomic<bool> shutting_down_{false};
    std::atomic<bool> error_occurred_{false};
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_ENCODER_FFMPEG_ENCODER_H_
