# The one include a program needs, in its top CMakeLists.txt after project():
#
#   include("sdk/cmake/ImpossibleSDK.cmake")
#   impossible_add_program(MyProgram WINDOW TIER 1 SOURCES src/main.c)
#
# The build fails when the program imports anything outside its tier.
include_guard(GLOBAL)
get_filename_component(IMPOSSIBLE_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT IMPOSSIBLE_TOOLCHAIN_PINNED)
    message(FATAL_ERROR "Impossible SDK: configure with -DCMAKE_TOOLCHAIN_FILE=${IMPOSSIBLE_SDK_DIR}/cmake/toolchain.cmake; system or MSVC compilers cannot build shipping targets")
endif()
enable_language(ASM)
enable_language(RC)
enable_language(CXX)
# Shipping C++ targets use ImpossibleCxx (-nostdinc++), never llvm-mingw's bundled libc++.modules.json.
set(CMAKE_CXX_STDLIB_MODULES_JSON "")
set(CMAKE_CXX_COMPILER_IMPORT_STD "")
# CMake's default Windows libraries pull in DLLs no tier allows.
set(CMAKE_C_STANDARD_LIBRARIES "")
set(CMAKE_CXX_STANDARD_LIBRARIES "")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Zero COFF TimeDateStamp in every compiled object (SDK, app, and source-built third-party libraries)
# so objects.json is reproducible across builds in different seconds.
add_compile_options($<$<OR:$<COMPILE_LANGUAGE:C>,$<COMPILE_LANGUAGE:CXX>,$<COMPILE_LANGUAGE:ASM>>:-mno-incremental-linker-compatible>)

set(_im_objects_dir "${CMAKE_BINARY_DIR}/.objects")
set(_im_objects_db "${CMAKE_BINARY_DIR}/objects.json")
set(_im_rt_launch_arg "")
if(IMPOSSIBLE_LLVM_RUNTIMES)
    set(_im_rt_launch_arg " --runtimes-dir \"${IMPOSSIBLE_LLVM_RUNTIMES}\"")
elseif(EXISTS "${IMPOSSIBLE_SDK_DIR}/build/llvm-runtimes/libcxx/include")
    set(_im_rt_launch_arg " --runtimes-dir \"${IMPOSSIBLE_SDK_DIR}/build/llvm-runtimes\"")
endif()
set(_im_launch_compile "\"${Python3_EXECUTABLE}\" -B \"${IMPOSSIBLE_SDK_DIR}/tools/link_check.py\" compile --receipt-version 3 --objects-dir \"${_im_objects_dir}\" --db \"${_im_objects_db}\" --build-dir \"${CMAKE_BINARY_DIR}\" --source-dir \"${CMAKE_SOURCE_DIR}\" --sdk-dir \"${IMPOSSIBLE_SDK_DIR}\"${_im_rt_launch_arg} --")
set(_im_launch_link "\"${Python3_EXECUTABLE}\" -B \"${IMPOSSIBLE_SDK_DIR}/tools/link_check.py\" link --objects-dir \"${_im_objects_dir}\" --db \"${_im_objects_db}\" --build-dir \"${CMAKE_BINARY_DIR}\" --source-dir \"${CMAKE_SOURCE_DIR}\" --sdk-dir \"${IMPOSSIBLE_SDK_DIR}\"${_im_rt_launch_arg} --nm \"${IMPOSSIBLE_PINNED_NM}\" --")

function(_impossible_enforce_shipping_gates)
    get_property(_want_compile GLOBAL PROPERTY IMPOSSIBLE_EXPECTED_LAUNCH_COMPILE)
    get_property(_want_link GLOBAL PROPERTY IMPOSSIBLE_EXPECTED_LAUNCH_LINK)
    get_property(_glob_compile GLOBAL PROPERTY RULE_LAUNCH_COMPILE)
    get_property(_glob_link GLOBAL PROPERTY RULE_LAUNCH_LINK)
    if(NOT _glob_compile STREQUAL _want_compile)
        message(FATAL_ERROR "Impossible SDK: global RULE_LAUNCH_COMPILE may not be overridden")
    endif()
    if(NOT _glob_link STREQUAL _want_link)
        message(FATAL_ERROR "Impossible SDK: global RULE_LAUNCH_LINK may not be overridden")
    endif()
    get_property(_shipping GLOBAL PROPERTY IMPOSSIBLE_SHIPPING_TARGETS)
    foreach(_tgt IN LISTS _shipping)
        get_target_property(_tgt_ll "${_tgt}" RULE_LAUNCH_LINK)
        if(_tgt_ll AND NOT _tgt_ll STREQUAL _want_link)
            message(FATAL_ERROR "${_tgt}: shipping targets may not override RULE_LAUNCH_LINK")
        endif()
        if(DEFINED _tgt_ll AND "${_tgt_ll}" STREQUAL "")
            message(FATAL_ERROR "${_tgt}: shipping targets may not clear RULE_LAUNCH_LINK")
        endif()
        get_target_property(_tgt_lc "${_tgt}" RULE_LAUNCH_COMPILE)
        if(_tgt_lc AND NOT _tgt_lc STREQUAL _want_compile)
            message(FATAL_ERROR "${_tgt}: shipping targets may not override RULE_LAUNCH_COMPILE")
        endif()
        if(DEFINED _tgt_lc AND "${_tgt_lc}" STREQUAL "")
            message(FATAL_ERROR "${_tgt}: shipping targets may not clear RULE_LAUNCH_COMPILE")
        endif()
        get_target_property(_tgt_dir "${_tgt}" SOURCE_DIR)
        get_property(_dir_ll DIRECTORY "${_tgt_dir}" PROPERTY RULE_LAUNCH_LINK SET)
        if(_dir_ll)
            get_property(_dir_ll_val DIRECTORY "${_tgt_dir}" PROPERTY RULE_LAUNCH_LINK)
            if(NOT _dir_ll_val STREQUAL _want_link)
                message(FATAL_ERROR "${_tgt}: directory ${_tgt_dir} may not override RULE_LAUNCH_LINK for shipping targets")
            endif()
        endif()
    endforeach()
endfunction()

get_property(_im_in_try GLOBAL PROPERTY IN_TRY_COMPILE)
if(NOT _im_in_try)
    set_property(GLOBAL PROPERTY IMPOSSIBLE_EXPECTED_LAUNCH_COMPILE "${_im_launch_compile}")
    set_property(GLOBAL PROPERTY IMPOSSIBLE_EXPECTED_LAUNCH_LINK "${_im_launch_link}")
    set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE "${_im_launch_compile}")
    set_property(GLOBAL PROPERTY RULE_LAUNCH_LINK "${_im_launch_link}")
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _impossible_enforce_shipping_gates)
endif()

function(_impossible_compile target)
    set_target_properties(${target} PROPERTIES C_STANDARD 23 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C>:-ffreestanding -fno-stack-protector -ffunction-sections -fdata-sections -Wall -Wextra -Werror>
        "$<$<COMPILE_LANGUAGE:C>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.>" "$<$<COMPILE_LANGUAGE:C>:-ffile-prefix-map=${IMPOSSIBLE_SDK_DIR}=sdk>")
endfunction()

set(_im_gen_dir "${CMAKE_BINARY_DIR}/generated")
set(_im_private_h "${_im_gen_dir}/im_private.h")
set(_im_win_lib "${_im_gen_dir}/libim_win.a")

if(NOT TARGET ImpossibleWinImports)
    add_custom_command(
        OUTPUT "${_im_private_h}" "${_im_win_lib}"
        COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/gen_imports.py"
            --tiers "${IMPOSSIBLE_SDK_DIR}/abi/tiers.json"
            --header "${_im_private_h}"
            --lib "${_im_win_lib}"
            --dlltool "${IMPOSSIBLE_PINNED_DLLTOOL}"
            --ar "${IMPOSSIBLE_PINNED_AR}"
        COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py" record-generated
            --objects-dir "${_im_objects_dir}"
            --db "${_im_objects_db}"
            --build-dir "${CMAKE_BINARY_DIR}"
            --source-dir "${CMAKE_SOURCE_DIR}"
            --sdk-dir "${IMPOSSIBLE_SDK_DIR}"
            --source "sdk/abi/tiers.json"
            --output "${_im_win_lib}"
        DEPENDS
            "${IMPOSSIBLE_SDK_DIR}/abi/tiers.json"
            "${IMPOSSIBLE_SDK_DIR}/tools/gen_imports.py"
            "${IMPOSSIBLE_SDK_DIR}/tools/tiers.py"
            "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py"
        COMMENT "Generating private Windows import library and header"
        VERBATIM
    )
    add_custom_target(ImpossibleWinImportsGen DEPENDS "${_im_private_h}" "${_im_win_lib}")
    add_library(ImpossibleWinImports STATIC IMPORTED GLOBAL)
    set_target_properties(ImpossibleWinImports PROPERTIES IMPORTED_LOCATION "${_im_win_lib}")
    add_dependencies(ImpossibleWinImports ImpossibleWinImportsGen)
endif()

if(NOT TARGET ImpossibleSDK)
    set(_im_sdk_win_sources
        "${IMPOSSIBLE_SDK_DIR}/src/start.c"
        "${IMPOSSIBLE_SDK_DIR}/src/console.c"
        "${IMPOSSIBLE_SDK_DIR}/src/text.c"
        "${IMPOSSIBLE_SDK_DIR}/src/file.c"
        "${IMPOSSIBLE_SDK_DIR}/src/fonts.c"
        "${IMPOSSIBLE_SDK_DIR}/src/window.c"
        "${IMPOSSIBLE_SDK_DIR}/src/appearance.c"
        "${IMPOSSIBLE_SDK_DIR}/src/settings.c"
        "${IMPOSSIBLE_SDK_DIR}/src/pointer.c"
        "${IMPOSSIBLE_SDK_DIR}/src/popup.c"
        "${IMPOSSIBLE_SDK_DIR}/src/clipboard.c"
        "${IMPOSSIBLE_SDK_DIR}/src/host.c"
        "${IMPOSSIBLE_SDK_DIR}/src/uia.c"
        "${IMPOSSIBLE_SDK_DIR}/src/uia_fragment.c"
        "${IMPOSSIBLE_SDK_DIR}/src/uia_patterns.c"
        "${IMPOSSIBLE_SDK_DIR}/src/uia_events.c"
        "${IMPOSSIBLE_SDK_DIR}/src/thread.c"
        "${IMPOSSIBLE_SDK_DIR}/src/worker.c"
        "${IMPOSSIBLE_SDK_DIR}/src/worker_win.c")
    add_library(ImpossibleSDK STATIC
        ${_im_sdk_win_sources}
        "${IMPOSSIBLE_SDK_DIR}/src/mem.c"
        "${IMPOSSIBLE_SDK_DIR}/src/chkstk.S")
    target_include_directories(ImpossibleSDK PUBLIC "${IMPOSSIBLE_SDK_DIR}/include")
    target_include_directories(ImpossibleSDK PRIVATE "${IMPOSSIBLE_SDK_DIR}/ui")
    _impossible_compile(ImpossibleSDK)
    set_source_files_properties(${_im_sdk_win_sources} PROPERTIES
        COMPILE_OPTIONS "-include;${_im_private_h}"
        OBJECT_DEPENDS "${_im_private_h}")
    add_dependencies(ImpossibleSDK ImpossibleWinImportsGen)
    target_link_libraries(ImpossibleSDK PUBLIC ImpossibleWinImports)
    # These functions are the library routines the compiler would otherwise call.
    set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/src/mem.c" PROPERTIES COMPILE_OPTIONS -fno-builtin)
    set_target_properties(ImpossibleSDK PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "base"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleParts)
    add_library(ImpossibleParts STATIC EXCLUDE_FROM_ALL
        "${IMPOSSIBLE_SDK_DIR}/parts/bmp/bmp.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/bmp/write.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/checksum/checksum.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/deflate/deflate.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/gif/gif.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/ico/read.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/ico/write.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/image/image.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/inflate/inflate.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/png/png.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/png/write.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/unicode/unicode.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/unicode/unicode_data.c")
    target_include_directories(ImpossibleParts PUBLIC
        "${IMPOSSIBLE_SDK_DIR}/parts/bmp"
        "${IMPOSSIBLE_SDK_DIR}/parts/checksum"
        "${IMPOSSIBLE_SDK_DIR}/parts/deflate"
        "${IMPOSSIBLE_SDK_DIR}/parts/gif"
        "${IMPOSSIBLE_SDK_DIR}/parts/ico"
        "${IMPOSSIBLE_SDK_DIR}/parts/image"
        "${IMPOSSIBLE_SDK_DIR}/parts/inflate"
        "${IMPOSSIBLE_SDK_DIR}/parts/png"
        "${IMPOSSIBLE_SDK_DIR}/parts/unicode")
    _impossible_compile(ImpossibleParts)
    # As Impossible OS compiles it: floating point does not build.
    target_compile_options(ImpossibleParts PRIVATE -mno-mmx -mno-sse -mno-sse2 -mno-80387)
    set_target_properties(ImpossibleParts PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "bmp;checksum;deflate;gif;ico;image;inflate;png;unicode"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleCxxLibc)
    add_library(ImpossibleCxxLibc STATIC EXCLUDE_FROM_ALL
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/libc/alloc.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/libc/string.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/libc/math.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/libc/runtime.c")
    target_include_directories(ImpossibleCxxLibc PUBLIC "${IMPOSSIBLE_SDK_DIR}/include" "${IMPOSSIBLE_SDK_DIR}/parts/cxx/libc")
    _impossible_compile(ImpossibleCxxLibc)
    target_compile_options(ImpossibleCxxLibc PRIVATE -fno-builtin)
    set_target_properties(ImpossibleCxxLibc PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "cxx"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleCxxThreading)
    add_library(ImpossibleCxxThreading STATIC EXCLUDE_FROM_ALL
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/threading.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/tls.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/unwind.c"
        "${IMPOSSIBLE_SDK_DIR}/parts/cxx/atexit.c")
    target_include_directories(ImpossibleCxxThreading PUBLIC "${IMPOSSIBLE_SDK_DIR}/include" "${IMPOSSIBLE_SDK_DIR}/parts/cxx")
    _impossible_compile(ImpossibleCxxThreading)
    target_compile_options(ImpossibleCxxThreading PRIVATE -fno-builtin)
    # The adapter reaches the system only through base's <impossible/thread.h> (D07 T01 §17).
    target_link_libraries(ImpossibleCxxThreading PUBLIC ImpossibleSDK)
    set_target_properties(ImpossibleCxxThreading PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "cxx"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleCxx)
    set(_im_rt "${IMPOSSIBLE_LLVM_RUNTIMES}")
    if(NOT _im_rt AND EXISTS "${IMPOSSIBLE_SDK_DIR}/build/llvm-runtimes/libcxx/include")
        set(_im_rt "${IMPOSSIBLE_SDK_DIR}/build/llvm-runtimes")
    endif()
    if(_im_rt AND EXISTS "${_im_rt}/libcxx/include")
        set(_im_rt_spec "${IMPOSSIBLE_SDK_DIR}/parts/cxx/runtime_sources.json")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_im_rt_spec}")
        file(READ "${_im_rt_spec}" _im_rt_json)
        set(_im_cxx_sources "")
        foreach(_comp IN ITEMS libcxx libcxxabi libunwind)
            string(JSON _comp_len LENGTH "${_im_rt_json}" components "${_comp}")
            math(EXPR _last "${_comp_len} - 1")
            foreach(_idx RANGE 0 ${_last})
                string(JSON _rel GET "${_im_rt_json}" components "${_comp}" ${_idx})
                list(APPEND _im_cxx_sources "${_im_rt}/${_rel}")
            endforeach()
        endforeach()
        string(JSON _sdk_len LENGTH "${_im_rt_json}" sdk_sources)
        if(_sdk_len GREATER 0)
            math(EXPR _sdk_last "${_sdk_len} - 1")
            foreach(_idx RANGE 0 ${_sdk_last})
                string(JSON _rel GET "${_im_rt_json}" sdk_sources ${_idx})
                list(APPEND _im_cxx_sources "${IMPOSSIBLE_SDK_DIR}/${_rel}")
            endforeach()
        endif()

        set(_im_cxx_flags "")
        string(JSON _cxx_flags_len LENGTH "${_im_rt_json}" common_cxx_flags)
        if(_cxx_flags_len GREATER 0)
            math(EXPR _cxx_flags_last "${_cxx_flags_len} - 1")
            foreach(_idx RANGE 0 ${_cxx_flags_last})
                string(JSON _fl GET "${_im_rt_json}" common_cxx_flags ${_idx})
                list(APPEND _im_cxx_flags "${_fl}")
            endforeach()
        endif()
        set(_im_c_flags "")
        string(JSON _c_flags_len LENGTH "${_im_rt_json}" common_c_flags)
        if(_c_flags_len GREATER 0)
            math(EXPR _c_flags_last "${_c_flags_len} - 1")
            foreach(_idx RANGE 0 ${_c_flags_last})
                string(JSON _fl GET "${_im_rt_json}" common_c_flags ${_idx})
                list(APPEND _im_c_flags "${_fl}")
            endforeach()
        endif()

        set(_im_pub_cxx_flags "")
        string(JSON _pub_cxx_len LENGTH "${_im_rt_json}" public_cxx_flags)
        if(_pub_cxx_len GREATER 0)
            math(EXPR _pub_cxx_last "${_pub_cxx_len} - 1")
            foreach(_idx RANGE 0 ${_pub_cxx_last})
                string(JSON _fl GET "${_im_rt_json}" public_cxx_flags ${_idx})
                list(APPEND _im_pub_cxx_flags "${_fl}")
            endforeach()
        endif()

        add_library(ImpossibleCxx STATIC EXCLUDE_FROM_ALL ${_im_cxx_sources})
        target_include_directories(ImpossibleCxx PUBLIC
            "${IMPOSSIBLE_SDK_DIR}/parts/cxx/include"
            "${IMPOSSIBLE_SDK_DIR}/parts/cxx"
            "${_im_rt}/libcxx/include")
        target_include_directories(ImpossibleCxx PRIVATE
            "${_im_rt}/libcxxabi/include"
            "${_im_rt}/libunwind/include"
            "${_im_rt}/libcxx/src"
            "${_im_rt}/libcxxabi/src"
            "${_im_rt}/libunwind/src")
        target_compile_options(ImpossibleCxx PUBLIC
            "$<$<COMPILE_LANGUAGE:CXX>:${_im_pub_cxx_flags}>")
        target_compile_options(ImpossibleCxx PRIVATE
            "$<$<COMPILE_LANGUAGE:CXX>:${_im_cxx_flags}>"
            "$<$<OR:$<COMPILE_LANGUAGE:C>,$<COMPILE_LANGUAGE:ASM>>:${_im_c_flags}>")
        string(JSON _win_src_len LENGTH "${_im_rt_json}" windows_sources)
        if(_win_src_len GREATER 0)
            math(EXPR _win_src_last "${_win_src_len} - 1")
            foreach(_idx RANGE 0 ${_win_src_last})
                string(JSON _rel GET "${_im_rt_json}" windows_sources ${_idx})
                set_source_files_properties("${_im_rt}/${_rel}" PROPERTIES
                    COMPILE_OPTIONS "-include;${_im_private_h}"
                    OBJECT_DEPENDS "${_im_private_h}")
            endforeach()
        endif()
        add_dependencies(ImpossibleCxx ImpossibleWinImportsGen)
        target_link_libraries(ImpossibleCxx PUBLIC ImpossibleCxxThreading ImpossibleCxxLibc ImpossibleSDK)
        set_target_properties(ImpossibleCxx PROPERTIES
            INTERFACE_IMPOSSIBLE_PARTS "cxx"
            TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
    endif()
endif()

if(NOT TARGET ImpossibleUI)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${IMPOSSIBLE_SDK_DIR}/ui/sources.json"
        "${IMPOSSIBLE_SDK_DIR}/parts.json"
        "${IMPOSSIBLE_SDK_DIR}/tools/ui_sources.py")
    file(GLOB_RECURSE _ui_watch CONFIGURE_DEPENDS "${IMPOSSIBLE_SDK_DIR}/ui/*.c")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -B "${IMPOSSIBLE_SDK_DIR}/tools/ui_sources.py"
            --ui-dir "${IMPOSSIBLE_SDK_DIR}/ui"
            --parts "${IMPOSSIBLE_SDK_DIR}/parts.json"
            --group portable --cmake
        RESULT_VARIABLE _ui_rc
        OUTPUT_VARIABLE _ui
        ERROR_VARIABLE _ui_err
    )
    if(NOT _ui_rc EQUAL 0)
        message(FATAL_ERROR "ImpossibleUI: ui/sources.json validation failed: ${_ui_err}")
    endif()
    add_library(ImpossibleUI STATIC EXCLUDE_FROM_ALL ${_ui})
    target_include_directories(ImpossibleUI PUBLIC "${IMPOSSIBLE_SDK_DIR}/include" "${IMPOSSIBLE_SDK_DIR}/ui")
    target_link_libraries(ImpossibleUI PUBLIC ImpossibleParts)
    _impossible_compile(ImpossibleUI)
    # As Impossible OS compiles it: floating point does not build.
    target_compile_options(ImpossibleUI PRIVATE -mno-mmx -mno-sse -mno-sse2 -mno-80387)
    set_target_properties(ImpossibleUI PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "ui"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
    # src/fonts.c in ImpossibleSDK calls im_fontset_* from ImpossibleUI; propagate link dependency
    # privately so consumers linking ImpossibleSDK alone resolve <impossible/fonts.h> cleanly.
    target_link_libraries(ImpossibleSDK PRIVATE ImpossibleUI)
endif()

if(NOT TARGET ImpossibleUISimd)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -B "${IMPOSSIBLE_SDK_DIR}/tools/ui_sources.py"
            --ui-dir "${IMPOSSIBLE_SDK_DIR}/ui"
            --parts "${IMPOSSIBLE_SDK_DIR}/parts.json"
            --group optional --cmake
        RESULT_VARIABLE _ui_opt_rc
        OUTPUT_VARIABLE _ui_opt
        ERROR_VARIABLE _ui_opt_err
    )
    if(NOT _ui_opt_rc EQUAL 0)
        message(FATAL_ERROR "ImpossibleUISimd: ui/sources.json optional validation failed: ${_ui_opt_err}")
    endif()
    add_library(ImpossibleUISimd STATIC EXCLUDE_FROM_ALL ${_ui_opt})
    target_include_directories(ImpossibleUISimd PUBLIC "${IMPOSSIBLE_SDK_DIR}/include" "${IMPOSSIBLE_SDK_DIR}/ui")
    target_link_libraries(ImpossibleUISimd PUBLIC ImpossibleUI)
    _impossible_compile(ImpossibleUISimd)
    target_compile_options(ImpossibleUISimd PRIVATE -msse2)
    set_target_properties(ImpossibleUISimd PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "ui"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleGpu)
    add_library(ImpossibleGpu STATIC EXCLUDE_FROM_ALL
        "${IMPOSSIBLE_SDK_DIR}/parts/gpu/gpu.c"
        "${IMPOSSIBLE_SDK_DIR}/src/gpu/gpu_win.c")
    target_include_directories(ImpossibleGpu PUBLIC "${IMPOSSIBLE_SDK_DIR}/include")
    _impossible_compile(ImpossibleGpu)
    set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/parts/gpu/gpu.c" PROPERTIES
        COMPILE_OPTIONS "-mno-mmx;-mno-sse;-mno-sse2;-mno-80387")
    set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/src/gpu/gpu_win.c" PROPERTIES
        COMPILE_OPTIONS "-include;${_im_private_h}"
        OBJECT_DEPENDS "${_im_private_h}")
    add_dependencies(ImpossibleGpu ImpossibleWinImportsGen)
    target_link_libraries(ImpossibleGpu PUBLIC ImpossibleSDK)
    set_target_properties(ImpossibleGpu PROPERTIES
        INTERFACE_IMPOSSIBLE_PARTS "gpu"
        TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
endif()

if(NOT TARGET ImpossibleGpuTest)
    file(REAL_PATH "${CMAKE_SOURCE_DIR}" _im_gpu_src_real)
    file(REAL_PATH "${IMPOSSIBLE_SDK_DIR}" _im_gpu_sdk_real)
    if(CMAKE_HOST_WIN32)
        string(TOLOWER "${_im_gpu_src_real}" _im_gpu_src_real)
        string(TOLOWER "${_im_gpu_sdk_real}" _im_gpu_sdk_real)
    endif()
    if(_im_gpu_src_real STREQUAL _im_gpu_sdk_real)
        add_library(ImpossibleGpuTest STATIC EXCLUDE_FROM_ALL
            "${IMPOSSIBLE_SDK_DIR}/parts/gpu/gpu.c"
            "${IMPOSSIBLE_SDK_DIR}/src/gpu/gpu_win.c"
            "${IMPOSSIBLE_SDK_DIR}/src/test_marker.c")
        target_include_directories(ImpossibleGpuTest PUBLIC "${IMPOSSIBLE_SDK_DIR}/include")
        target_compile_definitions(ImpossibleGpuTest PRIVATE IM_GPU_TEST_HOOKS=1)
        _impossible_compile(ImpossibleGpuTest)
        set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/parts/gpu/gpu.c" PROPERTIES
            COMPILE_OPTIONS "-mno-mmx;-mno-sse;-mno-sse2;-mno-80387")
        set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/src/gpu/gpu_win.c" PROPERTIES
            COMPILE_OPTIONS "-include;${_im_private_h}"
            OBJECT_DEPENDS "${_im_private_h}")
        add_dependencies(ImpossibleGpuTest ImpossibleWinImportsGen)
        target_link_libraries(ImpossibleGpuTest PUBLIC ImpossibleSDK)
        set_target_properties(ImpossibleGpuTest PROPERTIES
            INTERFACE_IMPOSSIBLE_PARTS "gpu"
            TRANSITIVE_LINK_PROPERTIES "IMPOSSIBLE_PARTS")
    endif()
endif()

if(NOT TARGET ImpossibleFileTest)
    add_library(ImpossibleFileTest STATIC EXCLUDE_FROM_ALL
        "${IMPOSSIBLE_SDK_DIR}/src/file.c"
        "${IMPOSSIBLE_SDK_DIR}/src/text.c")
    target_include_directories(ImpossibleFileTest PUBLIC "${IMPOSSIBLE_SDK_DIR}/include")
    target_compile_definitions(ImpossibleFileTest PRIVATE IM_FILE_TEST_HOOKS=1)
    _impossible_compile(ImpossibleFileTest)
    set_source_files_properties(
        "${IMPOSSIBLE_SDK_DIR}/src/file.c"
        "${IMPOSSIBLE_SDK_DIR}/src/text.c"
        PROPERTIES
        COMPILE_OPTIONS "-include;${_im_private_h}"
        OBJECT_DEPENDS "${_im_private_h}")
    add_dependencies(ImpossibleFileTest ImpossibleWinImportsGen)
    target_link_libraries(ImpossibleFileTest PUBLIC ImpossibleSDK)
    target_link_options(ImpossibleFileTest INTERFACE "-Wl,-u,im_file_test_marker")
endif()

function(_impossible_collect_dir_executables dir out_var)
    get_directory_property(_targets DIRECTORY "${dir}" BUILDSYSTEM_TARGETS)
    set(_found "")
    foreach(_t IN LISTS _targets)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            list(APPEND _found "${_t}")
        endif()
    endforeach()
    get_directory_property(_subdirs DIRECTORY "${dir}" SUBDIRECTORIES)
    foreach(_sub IN LISTS _subdirs)
        _impossible_collect_dir_executables("${_sub}" _sub_found)
        list(APPEND _found ${_sub_found})
    endforeach()
    set(${out_var} "${_found}" PARENT_SCOPE)
endfunction()

function(_impossible_emit_all_target_parts)
    _impossible_collect_dir_executables("${CMAKE_SOURCE_DIR}" _exes)
    list(REMOVE_DUPLICATES _exes)
    set(_verified "")
    set(_lines "# im-parts-v1\n")
    foreach(_t IN LISTS _exes)
        get_target_property(_is_v ${_t} IMPOSSIBLE_LINK_VERIFIED)
        if(_is_v)
            list(APPEND _verified "${_t}")
        endif()
    endforeach()
    string(JOIN ";" _verified_str ${_verified})
    string(APPEND _lines "# verified:${_verified_str}\n")
    foreach(_t IN LISTS _exes)
        string(APPEND _lines "${_t}=$<REMOVE_DUPLICATES:$<TARGET_PROPERTY:${_t},IMPOSSIBLE_PARTS>>\n")
    endforeach()
    string(APPEND _lines "# end\n")
    if(CMAKE_CONFIGURATION_TYPES)
        set(_parts_out "${CMAKE_BINARY_DIR}/.im-parts/targets-$<CONFIG>.txt")
    else()
        set(_parts_out "${CMAKE_BINARY_DIR}/.im-parts/targets.txt")
    endif()
    file(GENERATE OUTPUT "${_parts_out}" CONTENT "${_lines}")
endfunction()

get_property(_im_parts_deferred GLOBAL PROPERTY IMPOSSIBLE_PARTS_EMIT_SCHEDULED)
if(NOT _im_parts_deferred)
    set_property(GLOBAL PROPERTY IMPOSSIBLE_PARTS_EMIT_SCHEDULED TRUE)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _impossible_emit_all_target_parts)
endif()

function(_impossible_check_pinned_compiler target lang actual expected)
    if(NOT CMAKE_${lang}_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "${target}: shipping targets require the pinned llvm-mingw Clang ${lang} compiler, got ${CMAKE_${lang}_COMPILER_ID}")
    endif()
    _impossible_normalize_compiler_path("${actual}" _cmp_actual)
    _impossible_normalize_compiler_path("${expected}" _cmp_expected)
    if(NOT _cmp_actual STREQUAL _cmp_expected)
        message(FATAL_ERROR "${target}: shipping targets require the pinned llvm-mingw ${lang} compiler (${expected}), got ${actual}")
    endif()
endfunction()

function(_impossible_configure_program name is_test)
    cmake_parse_arguments(arg "WINDOW;CONSOLE;UNCHECKED;CXX;GPU;FILE_TEST" "TIER" "SOURCES" ${ARGN})
    if(arg_WINDOW)
        set(subsystem windows)
        list(APPEND arg_SOURCES "${IMPOSSIBLE_SDK_DIR}/src/app.rc")
        set_source_files_properties("${IMPOSSIBLE_SDK_DIR}/src/app.rc" PROPERTIES
            OBJECT_DEPENDS "${IMPOSSIBLE_SDK_DIR}/src/app.manifest")
    elseif(arg_CONSOLE)
        set(subsystem console)
    else()
        message(FATAL_ERROR "${name}: say WINDOW or CONSOLE")
    endif()
    if(is_test)
        file(REAL_PATH "${CMAKE_SOURCE_DIR}" _src_real)
        file(REAL_PATH "${IMPOSSIBLE_SDK_DIR}" _sdk_real)
        if(CMAKE_HOST_WIN32)
            string(TOLOWER "${_src_real}" _src_real)
            string(TOLOWER "${_sdk_real}" _sdk_real)
        endif()
        if(NOT _src_real STREQUAL _sdk_real)
            message(FATAL_ERROR "${name}: impossible_add_test_program is reserved for internal SDK test fixtures")
        endif()
        list(APPEND arg_SOURCES "${IMPOSSIBLE_SDK_DIR}/src/test_marker.c")
    elseif(arg_UNCHECKED)
        message(FATAL_ERROR "${name}: UNCHECKED is not allowed on impossible_add_program; use impossible_add_test_program for internal SDK test fixtures")
    elseif(arg_FILE_TEST)
        message(FATAL_ERROR "${name}: FILE_TEST is not allowed on impossible_add_program; link ImpossibleFileTest in a separate test executable instead")
    endif()
    _impossible_check_pinned_compiler(${name} C "${CMAKE_C_COMPILER}" "${IMPOSSIBLE_PINNED_C_COMPILER}")
    set(_has_cxx FALSE)
    set(_regular_sources "")
    set(_cxx_module_sources "")
    set(_module_exts cppm ixx ccm cxxm c++m mpp)
    foreach(_src IN LISTS arg_SOURCES)
        get_source_file_property(_src_lang "${_src}" LANGUAGE)
        cmake_path(GET _src EXTENSION LAST_ONLY _ext)
        string(REGEX REPLACE "^\\." "" _ext_no_dot "${_ext}")
        if(_src_lang STREQUAL "CXX")
            set(_has_cxx TRUE)
        elseif(NOT _src_lang OR _src_lang STREQUAL "NOTFOUND")
            if(_ext_no_dot IN_LIST CMAKE_CXX_SOURCE_FILE_EXTENSIONS)
                set(_has_cxx TRUE)
            endif()
        endif()
        if(arg_CXX AND _ext_no_dot IN_LIST _module_exts)
            list(APPEND _cxx_module_sources "${_src}")
        else()
            list(APPEND _regular_sources "${_src}")
        endif()
    endforeach()
    if(_has_cxx AND NOT arg_CXX)
        message(FATAL_ERROR "${name}: C++ sources require the CXX keyword in impossible_add_program")
    endif()
    add_executable(${name} ${_regular_sources})
    if(_cxx_module_sources)
        _impossible_normalize_compiler_path("${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}" _cmp_scan_actual)
        _impossible_normalize_compiler_path("${IMPOSSIBLE_PINNED_SCAN_DEPS}" _cmp_scan_expected)
        if(NOT _cmp_scan_actual STREQUAL _cmp_scan_expected)
            message(FATAL_ERROR "${name}: shipping C++ modules require the pinned clang-scan-deps (${IMPOSSIBLE_PINNED_SCAN_DEPS}), got ${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}")
        endif()
        set(_cxx_module_base_dirs "")
        set(_cxx_module_abs_sources "")
        foreach(_mod IN LISTS _cxx_module_sources)
            get_filename_component(_mod_abs "${_mod}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
            file(REAL_PATH "${_mod_abs}" _mod_abs)
            get_filename_component(_mod_dir "${_mod_abs}" DIRECTORY)
            list(APPEND _cxx_module_abs_sources "${_mod_abs}")
            list(APPEND _cxx_module_base_dirs "${_mod_dir}")
        endforeach()
        list(REMOVE_DUPLICATES _cxx_module_base_dirs)
        list(SORT _cxx_module_base_dirs)
        set(_pruned_base_dirs "")
        foreach(_cand IN LISTS _cxx_module_base_dirs)
            set(_covered FALSE)
            foreach(_kept IN LISTS _pruned_base_dirs)
                cmake_path(IS_PREFIX _kept "${_cand}" NORMALIZE _is_sub)
                if(_is_sub)
                    set(_covered TRUE)
                    break()
                endif()
            endforeach()
            if(NOT _covered)
                list(APPEND _pruned_base_dirs "${_cand}")
            endif()
        endforeach()
        target_sources(${name} PRIVATE FILE_SET CXX_MODULES BASE_DIRS ${_pruned_base_dirs} FILES ${_cxx_module_abs_sources})
    endif()
    _impossible_compile(${name})
    target_link_options(${name} PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,${subsystem}
        -Wl,--gc-sections -Wl,--no-insert-timestamp -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va -s)
    if(is_test)
        set_target_properties(${name} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test"
            RULE_LAUNCH_LINK "")
        target_link_options(${name} PRIVATE -Wl,--undefined=im_test_build_marker)
        # Retire any unmarked legacy executable left at the build root by an earlier revision.
        # Use lstat/unlink via Python so unreadable files and broken links are removed or fail closed.
        set(_legacy_paths "${CMAKE_BINARY_DIR}/${name}.exe")
        if(CMAKE_EXECUTABLE_SUFFIX AND NOT CMAKE_EXECUTABLE_SUFFIX STREQUAL ".exe")
            list(APPEND _legacy_paths "${CMAKE_BINARY_DIR}/${name}${CMAKE_EXECUTABLE_SUFFIX}")
        endif()
        foreach(_legacy_exe IN LISTS _legacy_paths)
            execute_process(
                COMMAND "${Python3_EXECUTABLE}" -B -c "import os, sys; p = sys.argv[1]; os.unlink(p) if os.path.lexists(p) else None" "${_legacy_exe}"
                RESULT_VARIABLE _legacy_rm_rc
                OUTPUT_VARIABLE _legacy_rm_out
                ERROR_VARIABLE _legacy_rm_err
            )
            if(NOT _legacy_rm_rc EQUAL 0)
                string(STRIP "${_legacy_rm_err}" _legacy_rm_err)
                message(FATAL_ERROR "${name}: could not remove legacy unmarked executable ${_legacy_exe}: ${_legacy_rm_err}")
            endif()
        endforeach()
        add_custom_command(TARGET ${name} POST_BUILD VERBATIM
            COMMAND "${CMAKE_COMMAND}" -E rm -f "${CMAKE_BINARY_DIR}/${name}$<TARGET_FILE_SUFFIX:${name}>"
            COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py" publish
                --objects-dir "${_im_objects_dir}"
                --db "${_im_objects_db}"
                --build-dir "${CMAKE_BINARY_DIR}")
    else()
        set_property(GLOBAL APPEND PROPERTY IMPOSSIBLE_SHIPPING_TARGETS "${name}")
        add_custom_command(TARGET ${name} PRE_LINK VERBATIM
            COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py" prepare-link
                --objects-dir "${_im_objects_dir}"
                --build-dir "${CMAKE_BINARY_DIR}"
                --output "$<TARGET_FILE:${name}>"
                --target "${name}")
        add_custom_command(TARGET ${name} POST_BUILD VERBATIM
            COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py" verify-link
                --objects-dir "${_im_objects_dir}"
                --build-dir "${CMAKE_BINARY_DIR}"
                --output "$<TARGET_FILE:${name}>")
        set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS
            "${IMPOSSIBLE_SDK_DIR}/tools/link_check.py"
            "${IMPOSSIBLE_SDK_DIR}/parts.json"
            "${IMPOSSIBLE_SDK_DIR}/parts/cxx/runtime_sources.json")
    endif()
    set(_im_sys_libs "")
    if(is_test)
        set(_im_sys_libs kernel32 user32 gdi32 shell32 winmm ws2_32 bcrypt crypt32 dwmapi)
    endif()
    set(_im_file_test_lib "")
    if(arg_FILE_TEST)
        set(_im_file_test_lib ImpossibleFileTest)
    endif()
    set(_im_gpu_lib "")
    if(arg_GPU)
        if(is_test)
            set(_im_gpu_lib ImpossibleGpuTest)
        else()
            set(_im_gpu_lib ImpossibleGpu)
        endif()
    endif()
    if(arg_CXX)
        _impossible_check_pinned_compiler(${name} CXX "${CMAKE_CXX_COMPILER}" "${IMPOSSIBLE_PINNED_CXX_COMPILER}")
        if(NOT TARGET ImpossibleCxx)
            message(FATAL_ERROR "${name}: CXX requires ImpossibleCxx (pass -DIMPOSSIBLE_LLVM_RUNTIMES=<path> or run tools/bootstrap.py)")
        endif()
        set_target_properties(${name} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(${name} PRIVATE
            "$<$<COMPILE_LANGUAGE:CXX>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.>"
            "$<$<COMPILE_LANGUAGE:CXX>:-ffile-prefix-map=${IMPOSSIBLE_SDK_DIR}=sdk>")
        target_link_libraries(${name} PRIVATE ${_im_file_test_lib} ${_im_gpu_lib} ImpossibleCxx ImpossibleParts ImpossibleUI ImpossibleSDK ${_im_sys_libs})
    else()
        # Catch C++ sources added later via target_sources() or generator expressions.
        target_compile_options(${name} PRIVATE
            "$<$<COMPILE_LANGUAGE:CXX>:-include>"
            "$<$<COMPILE_LANGUAGE:CXX>:${IMPOSSIBLE_SDK_DIR}/cmake/require_cxx_keyword.h>")
        target_link_libraries(${name} PRIVATE ${_im_file_test_lib} ${_im_gpu_lib} ImpossibleParts ImpossibleUI ImpossibleSDK ${_im_sys_libs})
    endif()
    if(NOT arg_UNCHECKED)
        if(NOT DEFINED arg_TIER)
            message(FATAL_ERROR "${name}: say which TIER it needs")
        endif()
        set(_check_flags "")
        if(is_test)
            list(APPEND _check_flags --allow-test-build)
        else()
            set_target_properties(${name} PROPERTIES IMPOSSIBLE_LINK_VERIFIED TRUE)
            list(APPEND _check_flags --objects-dir "${CMAKE_BINARY_DIR}/.objects" --build-dir "${CMAKE_BINARY_DIR}")
        endif()
        if(CMAKE_CONFIGURATION_TYPES)
            set(_im_parts_file "${CMAKE_BINARY_DIR}/.im-parts/targets-$<CONFIG>.txt")
        else()
            set(_im_parts_file "${CMAKE_BINARY_DIR}/.im-parts/targets.txt")
        endif()
        add_custom_command(TARGET ${name} POST_BUILD VERBATIM
            COMMAND Python3::Interpreter "${IMPOSSIBLE_SDK_DIR}/tools/check_imports.py" "$<TARGET_FILE:${name}>" --tier ${arg_TIER}
                --parts-file "${_im_parts_file}" --target "${name}"
                --parts-json "${IMPOSSIBLE_SDK_DIR}/parts.json" ${_check_flags})
        set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS
            "${IMPOSSIBLE_SDK_DIR}/abi/tiers.json" "${IMPOSSIBLE_SDK_DIR}/parts.json"
            "${_im_parts_file}"
            "${IMPOSSIBLE_SDK_DIR}/tools/check_imports.py" "${IMPOSSIBLE_SDK_DIR}/tools/tiers.py")
    endif()
endfunction()

function(impossible_add_program name)
    _impossible_configure_program(${name} FALSE ${ARGN})
endfunction()

function(impossible_add_test_program name)
    _impossible_configure_program(${name} TRUE ${ARGN})
endfunction()

# Compile an HLSL shader at build time into a validated DXBC C byte array and
# attach the generated source to <target> so shipping builds record its object
# in build/objects.json.
function(impossible_add_shader target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "impossible_add_shader: target '${target}' does not exist")
    endif()
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SOURCE;PROFILE;SYMBOL;ENTRY" "")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "impossible_add_shader(${target}): unexpected arguments: ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "impossible_add_shader(${target}): missing value for keyword(s): ${arg_KEYWORDS_MISSING_VALUES}")
    endif()
    if(NOT DEFINED arg_SOURCE OR "${arg_SOURCE}" STREQUAL ""
            OR NOT DEFINED arg_PROFILE OR "${arg_PROFILE}" STREQUAL ""
            OR NOT DEFINED arg_SYMBOL OR "${arg_SYMBOL}" STREQUAL "")
        message(FATAL_ERROR "impossible_add_shader(${target}): SOURCE, PROFILE, and SYMBOL are required")
    endif()
    if(NOT DEFINED arg_ENTRY)
        set(arg_ENTRY "main")
    elseif("${arg_ENTRY}" STREQUAL "")
        message(FATAL_ERROR "impossible_add_shader(${target}): ENTRY must not be empty")
    endif()
    if(NOT arg_SYMBOL MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
        message(FATAL_ERROR "impossible_add_shader(${target}): invalid C identifier SYMBOL '${arg_SYMBOL}'")
    endif()
    if(IS_ABSOLUTE "${arg_SOURCE}")
        set(_src "${arg_SOURCE}")
    else()
        set(_src "${CMAKE_CURRENT_SOURCE_DIR}/${arg_SOURCE}")
    endif()
    set(_out_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders/${target}")
    set(_out_c "${_out_dir}/${arg_SYMBOL}.c")
    set(_depfile "${_out_c}.d")
    set(_always "${_out_dir}/${arg_SYMBOL}.always")
    set_source_files_properties("${_always}" PROPERTIES SYMBOLIC TRUE)
    add_custom_command(
        OUTPUT "${_always}"
        COMMAND "${CMAKE_COMMAND}" -E true
    )
    add_custom_command(
        OUTPUT "${_out_c}"
        COMMAND Python3::Interpreter -B "${IMPOSSIBLE_SDK_DIR}/tools/shaders.py" compile
            --input "${_src}"
            --output "${_out_c}"
            --profile "${arg_PROFILE}"
            --symbol "${arg_SYMBOL}"
            --entry "${arg_ENTRY}"
            --depfile "${_depfile}"
            --tiers "${IMPOSSIBLE_SDK_DIR}/abi/tiers.json"
        DEPFILE "${_depfile}"
        DEPENDS
            "${_always}"
            "${_src}"
            "${IMPOSSIBLE_SDK_DIR}/tools/shaders.py"
            "${IMPOSSIBLE_SDK_DIR}/tools/vkd3d_driver.c"
            "${IMPOSSIBLE_SDK_DIR}/tools/tiers.py"
            "${IMPOSSIBLE_SDK_DIR}/tools/bootstrap.py"
            "${IMPOSSIBLE_SDK_DIR}/abi/tiers.json"
            "${IMPOSSIBLE_SDK_DIR}/toolchain.json"
        COMMENT "Compiling HLSL shader ${arg_SYMBOL} (${arg_PROFILE}:${arg_ENTRY})"
        VERBATIM
    )
    target_sources(${target} PRIVATE "${_out_c}")
endfunction()
