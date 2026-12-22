# 设置默认构建类型为 Release
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type (Debug/Release)" FORCE)
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

# 安全规范编译命令
add_compile_options("-fPIE")
add_compile_options("-fPIC")
add_compile_options("-fstack-protector-all")
add_compile_options("-Wall")
add_compile_options("-fno-strict-aliasing")
# 定义 __FILENAME__ 宏，编译期提取纯文件名，替代 __FILE__ 用于日志
add_definitions("-D__FILENAME__=(strrchr(__FILE__, '/') ? strrchr(__FILE__, '/') + 1 : __FILE__)")

# 根据CMAKE_BUILD_TYPE选择编译选项
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(STATUS "Debug build: -O0, strip disabled")
    add_compile_options("-O0")
else()
    message(STATUS "Release build: -O2, strip enabled")
    add_compile_options("-O2")
    add_compile_options("-D_FORTIFY_SOURCE=2")
    add_link_options("-s")  # strip symbols
endif()

add_link_options("-Wl,-z,now")
add_link_options("-Wl,-z,relro")
add_link_options("-Wl,-z,noexecstack")
set(CMAKE_SKIP_RPATH TRUE)
set(CMAKE_CXX_FLAGS "-std=c++11")

# 设置工具提交 ID
find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
  WORKING_DIRECTORY ${ROOT_DIR}
  OUTPUT_VARIABLE MSSANITIZER_COMMIT_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE)
# Keep the configured revision in sync with branch, detached HEAD and packed ref updates.
execute_process(COMMAND "${GIT_EXECUTABLE}" symbolic-ref --quiet HEAD
  WORKING_DIRECTORY "${ROOT_DIR}"
  OUTPUT_VARIABLE MSSANITIZER_REVISION_REF OUTPUT_STRIP_TRAILING_WHITESPACE)
foreach(revision_file HEAD ${MSSANITIZER_REVISION_REF} packed-refs)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --git-path "${revision_file}"
      WORKING_DIRECTORY "${ROOT_DIR}" RESULT_VARIABLE revision_path_status
      OUTPUT_VARIABLE revision_path OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(revision_path_status EQUAL 0)
        get_filename_component(revision_path "${revision_path}" ABSOLUTE BASE_DIR "${ROOT_DIR}")
        # A new loose ref can replace a packed ref. Track its existing parent until it appears.
        while(NOT EXISTS "${revision_path}")
            get_filename_component(revision_path "${revision_path}" DIRECTORY)
        endwhile()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${revision_path}")
    endif()
endforeach()
add_definitions(-D__MSSANITIZER_COMMIT_REVISION__=${MSSANITIZER_COMMIT_REVISION})

# 记录配置时的 UTC 构建时间，供版本信息输出使用
string(TIMESTAMP MSSANITIZER_BUILD_DATE "%Y-%m-%dT%H:%M:%SZ" UTC)
add_definitions(-D__MSSANITIZER_BUILD_DATE__="${MSSANITIZER_BUILD_DATE}")

# 从version.info获取版本信息
file(READ "${ROOT_DIR}/package/conf/version.info" FILE_CONTENT)
if(FILE_CONTENT MATCHES "\\[PACKAGE\\]([^\\[]+)")
    set(TMP_SECTION "${CMAKE_MATCH_1}")
    if(TMP_SECTION MATCHES "Version=([^\\n]+)")
        string(STRIP "${CMAKE_MATCH_1}" PACKAGE_VERSION)
        message(STATUS "Version: ${PACKAGE_VERSION}")
    endif()
endif()

add_definitions(-D__PACKAGE_VERSION__="${PACKAGE_VERSION}")
