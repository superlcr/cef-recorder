// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Helper Process CefApp

#ifndef CEF_RECORDER_APP_RECORDER_APP_HELPER_H_
#define CEF_RECORDER_APP_RECORDER_APP_HELPER_H_

#include "include/cef_app.h"

namespace cef_recorder {

// Minimal CefApp implementation for helper processes
// Helper processes don't need to create browsers or handle context initialization
class RecorderAppHelper : public CefApp {
public:
    RecorderAppHelper() = default;

    // CefApp methods - minimal implementation for helper processes
    void OnBeforeCommandLineProcessing(
        const CefString& process_type,
        CefRefPtr<CefCommandLine> command_line) override;

private:
    IMPLEMENT_REFCOUNTING(RecorderAppHelper);
    DISALLOW_COPY_AND_ASSIGN(RecorderAppHelper);
};

}  // namespace cef_recorder

#endif  // CEF_RECORDER_APP_RECORDER_APP_HELPER_H_
