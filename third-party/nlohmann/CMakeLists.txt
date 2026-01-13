# Created by LI Chaoran on 2025/04/25.
# Copyright © 2024 Bilibili. All rights reserved.

project(nlohmann)

add_library(nlohmann INTERFACE)

target_include_directories(nlohmann INTERFACE
  ${PROJECT_SOURCE_DIR}/include
)
