# The stubs the kernel, the pushbuffer executor and the USB pad call (video_stub.c).
add_library(xbox_video STATIC video_stub.c)
target_include_directories(xbox_video PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
