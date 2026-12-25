cmake_minimum_required(VERSION 3.20)
project(histview LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)

FetchContent_Declare(sqlitecpp
  GIT_REPOSITORY https://github.com/SRombauts/SQLiteCpp.git
  GIT_TAG        3.3.3
  GIT_SHALLOW    TRUE)

set(SQLITECPP_RUN_CPPLINT OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(sqlitecpp)

FetchContent_Declare(json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG        v3.11.3
  GIT_SHALLOW    TRUE)

FetchContent_MakeAvailable(json)

add_executable(histview histview.cpp)
target_link_libraries(histview PRIVATE
  SQLiteCpp nlohmann_json::nlohmann_json)

if(MSVC)
  target_compile_options(histview PRIVATE /utf-8)
endif()