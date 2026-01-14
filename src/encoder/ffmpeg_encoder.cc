// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - FFmpeg Encoder

#include "encoder/ffmpeg_encoder.h"

#include <iostream>
#include <cstring>
#include <stdexcept>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace cef_recorder {

FFmpegEncoder::FFmpegEncoder(const std::string& output_path,
                             int width, int height, int fps)
    : output_path_(output_path), width_(width), height_(height), fps_(fps) {
    if (!Initialize(output_path, width, height, fps)) {
        throw std::runtime_error("Failed to initialize FFmpeg encoder");
    }
}

FFmpegEncoder::~FFmpegEncoder() {
    Finalize();
}

bool FFmpegEncoder::Initialize(const std::string& output_path,
                                int width, int height, int fps) {
    if (initialized_) {
        return true;
    }

    output_path_ = output_path;
    width_ = width;
    height_ = height;
    fps_ = fps;

    int ret;

    // Allocate output format context
    ret = avformat_alloc_output_context2(&format_ctx_, nullptr, nullptr, output_path.c_str());
    if (ret < 0 || !format_ctx_) {
        std::cerr << "[FFmpegEncoder] Failed to allocate format context" << std::endl;
        return false;
    }

    // Find the H.264 encoder
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        std::cerr << "[FFmpegEncoder] H.264 encoder not found" << std::endl;
        return false;
    }

    // Allocate codec context
    codec_ctx_ = avcodec_alloc_context3(codec);
    if (!codec_ctx_) {
        std::cerr << "[FFmpegEncoder] Failed to allocate codec context" << std::endl;
        return false;
    }

    // Configure codec
    codec_ctx_->width = width;
    codec_ctx_->height = height;
    codec_ctx_->time_base = AVRational{1, fps};
    codec_ctx_->framerate = AVRational{fps, 1};
    codec_ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
    codec_ctx_->gop_size = fps;  // Keyframe every second
    codec_ctx_->max_b_frames = 2;

    // Set encoding quality (CRF mode for x264)
    av_opt_set(codec_ctx_->priv_data, "preset", "medium", 0);
    av_opt_set(codec_ctx_->priv_data, "crf", "23", 0);

    // For MP4 format, set global header flag
    if (format_ctx_->oformat->flags & AVFMT_GLOBALHEADER) {
        codec_ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    // Open codec
    ret = avcodec_open2(codec_ctx_, codec, nullptr);
    if (ret < 0) {
        char errbuf[256];
        av_strerror(ret, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] Failed to open codec: " << errbuf << std::endl;
        return false;
    }

    // Create video stream
    stream_ = avformat_new_stream(format_ctx_, nullptr);
    if (!stream_) {
        std::cerr << "[FFmpegEncoder] Failed to create stream" << std::endl;
        return false;
    }

    stream_->time_base = codec_ctx_->time_base;

    // Copy codec parameters to stream
    ret = avcodec_parameters_from_context(stream_->codecpar, codec_ctx_);
    if (ret < 0) {
        std::cerr << "[FFmpegEncoder] Failed to copy codec parameters" << std::endl;
        return false;
    }

    // Open output file
    if (!(format_ctx_->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&format_ctx_->pb, output_path.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            char errbuf[256];
            av_strerror(ret, errbuf, sizeof(errbuf));
            std::cerr << "[FFmpegEncoder] Failed to open output file: " << errbuf << std::endl;
            return false;
        }
    }

    // Write file header
    ret = avformat_write_header(format_ctx_, nullptr);
    if (ret < 0) {
        char errbuf[256];
        av_strerror(ret, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] Failed to write header: " << errbuf << std::endl;
        return false;
    }

    // Allocate frame
    frame_ = av_frame_alloc();
    if (!frame_) {
        std::cerr << "[FFmpegEncoder] Failed to allocate frame" << std::endl;
        return false;
    }
    frame_->format = codec_ctx_->pix_fmt;
    frame_->width = width;
    frame_->height = height;

    ret = av_frame_get_buffer(frame_, 0);
    if (ret < 0) {
        std::cerr << "[FFmpegEncoder] Failed to allocate frame buffer" << std::endl;
        return false;
    }

    // Allocate packet
    packet_ = av_packet_alloc();
    if (!packet_) {
        std::cerr << "[FFmpegEncoder] Failed to allocate packet" << std::endl;
        return false;
    }

    // Create scaler context (BGRA -> YUV420P)
    sws_ctx_ = sws_getContext(width, height, AV_PIX_FMT_BGRA,
                              width, height, AV_PIX_FMT_YUV420P,
                              SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_ctx_) {
        std::cerr << "[FFmpegEncoder] Failed to create scaler context" << std::endl;
        return false;
    }

    // Start encoder thread
    shutting_down_ = false;
    error_occurred_ = false;
    encoder_thread_ = std::thread(&FFmpegEncoder::EncoderThreadFunc, this);

    initialized_ = true;
    std::cerr << "[FFmpegEncoder] Initialized: " << width << "x" << height
              << " @ " << fps << " fps" << std::endl;

    return true;
}

bool FFmpegEncoder::EncodeFrame(const uint8_t* buffer, int width, int height) {
    if (!initialized_ || shutting_down_ || error_occurred_) {
        return false;
    }

    // Check queue size for backpressure
    {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        if (frame_queue_.size() >= kMaxQueueSize) {
            // Queue is full - this shouldn't happen with proper backpressure
            // but we handle it gracefully
            std::cerr << "[FFmpegEncoder] Warning: Queue full, waiting..." << std::endl;
            queue_cv_.wait(lock, [this]() {
                return frame_queue_.size() < kMaxQueueSize || shutting_down_;
            });
        }
    }

    if (shutting_down_) {
        return false;
    }

    // Create frame data
    size_t buffer_size = width * height * 4;  // BGRA
    auto frame_data = std::make_unique<FrameData>(
        buffer_size, width, height, frame_count_++);
    std::memcpy(frame_data->buffer.data(), buffer, buffer_size);

    // Queue the frame
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        frame_queue_.push(std::move(frame_data));
    }
    queue_cv_.notify_one();

    return true;
}

void FFmpegEncoder::EncoderThreadFunc() {
    while (true) {
        std::unique_ptr<FrameData> frame_data;

        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this]() {
                return !frame_queue_.empty() || shutting_down_;
            });

            if (shutting_down_ && frame_queue_.empty()) {
                break;
            }

            if (!frame_queue_.empty()) {
                frame_data = std::move(frame_queue_.front());
                frame_queue_.pop();
            }
        }

        // Notify that queue has space
        queue_cv_.notify_one();

        if (frame_data) {
            if (!EncodeFrameInternal(*frame_data)) {
                error_occurred_ = true;
                break;
            }
        }
    }
}

bool FFmpegEncoder::EncodeFrameInternal(const FrameData& frame_data) {
    int ret;

    // Make frame writable
    ret = av_frame_make_writable(frame_);
    if (ret < 0) {
        std::cerr << "[FFmpegEncoder] Failed to make frame writable" << std::endl;
        return false;
    }

    // Convert BGRA to YUV420P
    const uint8_t* src_data[1] = { frame_data.buffer.data() };
    int src_linesize[1] = { frame_data.width * 4 };

    sws_scale(sws_ctx_, src_data, src_linesize, 0, frame_data.height,
              frame_->data, frame_->linesize);

    // Set frame PTS
    frame_->pts = frame_data.pts;

    // Send frame to encoder
    ret = avcodec_send_frame(codec_ctx_, frame_);
    if (ret < 0) {
        char errbuf[256];
        av_strerror(ret, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] Error sending frame: " << errbuf << std::endl;
        return false;
    }

    // Receive encoded packets
    while (ret >= 0) {
        ret = avcodec_receive_packet(codec_ctx_, packet_);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        } else if (ret < 0) {
            char errbuf[256];
            av_strerror(ret, errbuf, sizeof(errbuf));
            std::cerr << "[FFmpegEncoder] Error receiving packet: " << errbuf << std::endl;
            return false;
        }

        // Rescale packet timestamp
        av_packet_rescale_ts(packet_, codec_ctx_->time_base, stream_->time_base);
        packet_->stream_index = stream_->index;

        // Write packet
        ret = av_interleaved_write_frame(format_ctx_, packet_);
        if (ret < 0) {
            char errbuf[256];
            av_strerror(ret, errbuf, sizeof(errbuf));
            std::cerr << "[FFmpegEncoder] Error writing frame: " << errbuf << std::endl;
            return false;
        }

        av_packet_unref(packet_);
    }

    return true;
}

bool FFmpegEncoder::FlushEncoder() {
    int ret;

    // Send flush signal (NULL frame)
    ret = avcodec_send_frame(codec_ctx_, nullptr);
    if (ret < 0 && ret != AVERROR_EOF) {
        return false;
    }

    // Receive remaining packets
    while (true) {
        ret = avcodec_receive_packet(codec_ctx_, packet_);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        } else if (ret < 0) {
            return false;
        }

        av_packet_rescale_ts(packet_, codec_ctx_->time_base, stream_->time_base);
        packet_->stream_index = stream_->index;

        av_interleaved_write_frame(format_ctx_, packet_);
        av_packet_unref(packet_);
    }

    return true;
}

bool FFmpegEncoder::Finalize() {
    if (!initialized_) {
        return true;
    }

    std::cerr << "[FFmpegEncoder] Finalizing..." << std::endl;

    // Signal shutdown
    shutting_down_ = true;
    queue_cv_.notify_all();

    // Wait for encoder thread to finish
    if (encoder_thread_.joinable()) {
        encoder_thread_.join();
    }

    // Flush encoder
    if (codec_ctx_) {
        FlushEncoder();
    }

    // Write trailer
    if (format_ctx_ && format_ctx_->pb) {
        av_write_trailer(format_ctx_);
    }

    // Cleanup
    if (sws_ctx_) {
        sws_freeContext(sws_ctx_);
        sws_ctx_ = nullptr;
    }

    if (frame_) {
        av_frame_free(&frame_);
    }

    if (packet_) {
        av_packet_free(&packet_);
    }

    if (codec_ctx_) {
        avcodec_free_context(&codec_ctx_);
    }

    if (format_ctx_) {
        if (!(format_ctx_->oformat->flags & AVFMT_NOFILE) && format_ctx_->pb) {
            avio_closep(&format_ctx_->pb);
        }
        avformat_free_context(format_ctx_);
        format_ctx_ = nullptr;
    }

    initialized_ = false;
    std::cerr << "[FFmpegEncoder] Finalized, encoded " << frame_count_.load()
              << " frames" << std::endl;

    return !error_occurred_;
}

int FFmpegEncoder::GetQueueSize() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(queue_mutex_));
    return static_cast<int>(frame_queue_.size());
}

}  // namespace cef_recorder
