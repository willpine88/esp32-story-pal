cmake_minimum_required(VERSION 3.16)

# Wi-Fi credentials and device token live in sdkconfig.secrets (git-ignored).
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.secrets")
else()
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
endif()

set(PROJECT_VER "0.1.1")
set(COMPONENTS main)
set(IDF_TARGET esp32s3)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(story_pal)
