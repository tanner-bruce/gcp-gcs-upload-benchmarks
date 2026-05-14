cmake_minimum_required(VERSION 3.20)

project(gcs_grpc_reproduction LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GCS_BENCH_STRICT_WARNINGS "Enable strict compiler warnings" ON)

find_package(google_cloud_cpp_storage CONFIG REQUIRED)
find_package(google_cloud_cpp_storage_grpc CONFIG REQUIRED)
find_package(google_cloud_cpp_oauth2 CONFIG REQUIRED)
find_package(gRPC CONFIG REQUIRED)
find_package(Protobuf CONFIG REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)

add_executable(gcs-upload-bench
    src/main.cpp
)

target_link_libraries(gcs-upload-bench
    PRIVATE
        google-cloud-cpp::storage
        google-cloud-cpp::storage_grpc
        google-cloud-cpp::storage_protos
        google-cloud-cpp::oauth2
        gRPC::grpc++
        protobuf::libprotobuf
        CURL::libcurl
        OpenSSL::SSL
)

if (GCS_BENCH_STRICT_WARNINGS)
    if (MSVC)
        target_compile_options(gcs-upload-bench PRIVATE /W4)
    else ()
        target_compile_options(gcs-upload-bench PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
endif ()

install(TARGETS gcs-upload-bench RUNTIME DESTINATION bin)
