// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - Helper Process Entry Point

#include "include/cef_app.h"

#if defined(OS_MAC)
#include "include/wrapper/cef_library_loader.h"
#endif

#include "app/recorder_app_helper.h"

#if defined(OS_MAC)
int main(int argc, char* argv[]) {
    // Load the CEF framework library
    CefScopedLibraryLoader library_loader;
    if (!library_loader.LoadInHelper()) {
        return 1;
    }

    CefMainArgs main_args(argc, argv);

    // Create the helper app
    CefRefPtr<cef_recorder::RecorderAppHelper> app = new cef_recorder::RecorderAppHelper();

    // Execute the helper process
    return CefExecuteProcess(main_args, app, nullptr);
}
#endif
