cmake_minimum_required(VERSION 3.10.2)

project(vulkan_multiview_msaa C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT TARGET OpenXR::openxr_loader)
    find_package(OpenXR REQUIRED)
endif()

file(GLOB SRC_FILES Src/*.cpp)

if(ANDROID)
    # android_native_app_glue is a C source from the NDK
    set(APP_GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)
    add_library(native_app_glue STATIC ${APP_GLUE_DIR}/android_native_app_glue.c)
    target_include_directories(native_app_glue PUBLIC ${APP_GLUE_DIR})

    add_library(${PROJECT_NAME} MODULE ${SRC_FILES})
    target_link_libraries(${PROJECT_NAME} PRIVATE
        native_app_glue
        android
        log
        vulkan
        OpenXR::openxr_loader
    )
    target_include_directories(${PROJECT_NAME} PRIVATE Src)
    set_target_properties(${PROJECT_NAME} PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")
    # MSAA_MODE: 0=none, 1=explicit_optimized, 2=msrtss (default: 2)
    if(DEFINED MSAA_MODE)
        target_compile_definitions(${PROJECT_NAME} PRIVATE MSAA_MODE=${MSAA_MODE})
    endif()
    # USE_FOVEATION: 0=off, 1=on (VK_EXT_fragment_density_map)
    if(DEFINED USE_FOVEATION)
        target_compile_definitions(${PROJECT_NAME} PRIVATE USE_FOVEATION=${USE_FOVEATION})
    endif()
    # USE_SPACEWARP: 0=off, 1=on (XR_FB_space_warp)
    if(DEFINED USE_SPACEWARP)
        target_compile_definitions(${PROJECT_NAME} PRIVATE USE_SPACEWARP=${USE_SPACEWARP})
    endif()
else()
    add_executable(${PROJECT_NAME} ${SRC_FILES})
    find_package(Vulkan REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE Vulkan::Vulkan OpenXR::openxr_loader)
    target_include_directories(${PROJECT_NAME} PRIVATE Src)
endif()
