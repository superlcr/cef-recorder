// Copyright (c) 2024 Bilibili. All rights reserved.
// CEF Off-Screen Deterministic Recorder - macOS specific implementation

// This file exists to satisfy the requirement for Objective-C++ compilation
// on macOS. The actual implementation is in recorder_app.cc.

// Include required for macOS builds
#import <Cocoa/Cocoa.h>

// No additional implementation needed for headless CLI tool.
// The main purpose of this file is to ensure proper linking with
// Cocoa framework on macOS without creating any UI elements.
