cmake_minimum_required(VERSION 3.22)
project(androidlogic C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_EXTENSIONS OFF)            # as in the tests on the PC
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(NATIVE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../native)
set(TP ${NATIVE}/third_party)
set(PY ${NATIVE}/python/dist/aarch64/prefix)
if(NOT EXISTS ${PY}/lib/libpython3.15.so)
    message(FATAL_ERROR "CPython for Android is missing: run python3 native/python/fetch.py once")
endif()

add_library(usb STATIC
    ${TP}/libusb/core.c ${TP}/libusb/descriptor.c ${TP}/libusb/hotplug.c ${TP}/libusb/io.c ${TP}/libusb/strerror.c ${TP}/libusb/sync.c
    ${TP}/libusb/os/events_posix.c ${TP}/libusb/os/threads_posix.c ${TP}/libusb/os/linux_usbfs.c ${TP}/libusb/os/linux_netlink.c)
target_include_directories(usb PUBLIC ${TP}/libusb PRIVATE ${TP}/libusb/os ${TP}/libusb/android)
target_compile_options(usb PRIVATE -O2 -w)

add_library(miniz STATIC ${TP}/miniz/miniz.c)
target_include_directories(miniz PUBLIC ${TP}/miniz)
target_compile_options(miniz PRIVATE -O2 -w)

add_library(python SHARED IMPORTED)
set_target_properties(python PROPERTIES IMPORTED_LOCATION ${PY}/lib/libpython3.15.so INTERFACE_INCLUDE_DIRECTORIES ${PY}/include/python3.15)

# Optimised in debug builds too: at -O0 it would not keep up with the analyzer.
file(GLOB CORE CONFIGURE_DEPENDS ${NATIVE}/core/*.cpp)
add_library(androidlogic SHARED ${CORE} jni.cpp)
target_include_directories(androidlogic PRIVATE ${NATIVE}/core)
target_compile_options(androidlogic PRIVATE -O3 -Wall -Wextra)
target_link_libraries(androidlogic PRIVATE usb miniz python log)
target_link_options(androidlogic PRIVATE -Wl,-z,max-page-size=16384)
