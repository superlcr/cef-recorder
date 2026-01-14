// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Video Encoder Interface

#ifndef CEF_RECORDER_ENCODER_VIDEO_ENCODER_INTERFACE_H_
#define CEF_RECORDER_ENCODER_VIDEO_ENCODER_INTERFACE_H_

#include <cstdint>
#include <string>

namespace cef_recorder {

// Abstract interface for video encoders
// This allows for future implementation of hardware-accelerated encoders
// (e.g., VideoToolbox on macOS) without changing the client code.
class VideoEncoderInterface {
public:
    virtual ~VideoEncoderInterface() = default;

    // Initialize the encoder
    // Returns true on success, false on failure
    virtual bool Initialize(const std::string& output_path,
                            int width, int height, int fps) = 0;

    // Encode a single frame
    // buffer: BGRA pixel data
    // width, height: frame dimensions
    // Returns true on success, false on failure
    virtual bool EncodeFrame(const uint8_t* buffer, int width, int height) = 0;

    // Finalize the encoding (flush buffers, close file)
    // Returns true on success, false on failure
    virtual bool Finalize() = 0;

    // Get the current queue size (for backpressure)
    virtual int GetQueueSize() const = 0;

    // Check if encoder is initialized
    virtual bool IsInitialized() const = 0;
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_ENCODER_VIDEO_ENCODER_INTERFACE_H_
