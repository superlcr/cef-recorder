// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - CDP Message Helpers

#ifndef CEF_RECORDER_UTILS_CDP_MESSAGES_H_
#define CEF_RECORDER_UTILS_CDP_MESSAGES_H_

#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace cef_recorder {
namespace cdp {

using json = nlohmann::json;

// Create a CDP message with auto-incrementing ID
inline std::string CreateMessage(int id, const std::string& method,
                                  const json& params = json::object()) {
    json message = {
        {"id", id},
        {"method", method}
    };
    if (!params.empty()) {
        message["params"] = params;
    }
    return message.dump();
}

// Network.enable
inline std::string NetworkEnable(int id) {
    return CreateMessage(id, "Network.enable");
}

// Emulation.setVirtualTimePolicy
// policy: "pause" - pause virtual time
//         "advance" - advance virtual time by budget
//         "pauseIfNetworkFetchesPending" - pause if network fetches are pending
// budget: time to advance in milliseconds (only for advance policy)
inline std::string SetVirtualTimePolicy(int id,
                                         const std::string& policy,
                                         double budget_ms = 0,
                                         int max_virtual_time_task_starvation_count = 100000) {
    json params = {
        {"policy", policy}
    };
    // Only add budget and starvation count for non-pause policies
    if (policy != "pause") {
        if (budget_ms > 0) {
            params["budget"] = budget_ms;
        }
        params["maxVirtualTimeTaskStarvationCount"] = max_virtual_time_task_starvation_count;
    }
    return CreateMessage(id, "Emulation.setVirtualTimePolicy", params);
}

// HeadlessExperimental.beginFrame
// frameTimeTicks: Timestamp of this BeginFrame in Renderer TimeTicks (milliseconds of uptime)
// interval: Duration between BeginFrames in milliseconds (default ~16.666 for 60fps)
inline std::string BeginFrame(int id, double frame_time_ticks_ms, double interval_ms = 16.666) {
    json params = {
        {"frameTimeTicks", frame_time_ticks_ms},
        {"interval", interval_ms}
    };
    return CreateMessage(id, "HeadlessExperimental.beginFrame", params);
}

// HeadlessExperimental.enable
inline std::string HeadlessExperimentalEnable(int id) {
    return CreateMessage(id, "HeadlessExperimental.enable");
}

// Animation.enable
inline std::string AnimationEnable(int id) {
    return CreateMessage(id, "Animation.enable");
}

// Animation.setPlaybackRate - set the playback rate of the document timeline
inline std::string AnimationSetPlaybackRate(int id, double playback_rate) {
    json params = {
        {"playbackRate", playback_rate}
    };
    return CreateMessage(id, "Animation.setPlaybackRate", params);
}

// Animation.seekAnimations - seek animations to a particular time
inline std::string AnimationSeekAnimations(int id, const std::vector<std::string>& animation_ids, double current_time_ms) {
    json params = {
        {"animations", animation_ids},
        {"currentTime", current_time_ms}
    };
    return CreateMessage(id, "Animation.seekAnimations", params);
}

// Animation.setPaused - pause or unpause a set of animations
inline std::string AnimationSetPaused(int id, const std::vector<std::string>& animation_ids, bool paused) {
    json params = {
        {"animations", animation_ids},
        {"paused", paused}
    };
    return CreateMessage(id, "Animation.setPaused", params);
}

// Parse CDP response
inline bool ParseResponse(const std::string& message, json& out_result, int& out_id) {
    try {
        json j = json::parse(message);
        if (j.contains("id")) {
            out_id = j["id"].get<int>();
            if (j.contains("result")) {
                out_result = j["result"];
                return true;
            } else if (j.contains("error")) {
                out_result = j["error"];
                return false;
            }
        }
        return false;
    } catch (...) {
        return false;
    }
}

// Parse CDP event
inline bool ParseEvent(const std::string& message, std::string& out_method, json& out_params) {
    try {
        json j = json::parse(message);
        if (j.contains("method")) {
            out_method = j["method"].get<std::string>();
            if (j.contains("params")) {
                out_params = j["params"];
            } else {
                out_params = json::object();
            }
            return true;
        }
        return false;
    } catch (...) {
        return false;
    }
}

// Check if response contains an error
inline bool HasError(const json& result) {
    return result.contains("code") && result.contains("message");
}

// Get error message from response
inline std::string GetErrorMessage(const json& result) {
    if (HasError(result)) {
        return result["message"].get<std::string>();
    }
    return "";
}

}  // namespace cdp
}  // namespace cef_recorder

#endif  // CEF_RECORDER_UTILS_CDP_MESSAGES_H_
