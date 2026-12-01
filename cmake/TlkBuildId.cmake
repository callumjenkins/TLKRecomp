# Writes OUT, a header defining TLK_BUILD_ID: 12 hex digits of a SHA-256 over the code a save state depends on, then
# LAYOUT, the data layout tag such as lp64le. That code is the generated C, snesrecomp's runtime sources, our hunks to
# them except the FRONT_END_HUNKS, the CORE runner files, and the runner headers any of those include.
# Savestates are snapshots of the runtime's memory, so a state loads only into the build whose id wrote it.
# TLK_BUILD_VERSION is `git describe --always --dirty` in ROOT, a label that leaves the id alone, so a commit that
# changes no code keeps every save.
#
#   cmake -DROOT=DIR -DGEN=DIR -DRUNTIME=DIR -DOUT=FILE -DLAYOUT=TAG -DCORE=runner/a.c,... -DFRONT_END_HUNKS=x.hunks,...
#         -P TlkBuildId.cmake
#
# The file is rewritten only when its text changes, so a build with no new code or commit recompiles nothing.
foreach(dir ROOT GEN RUNTIME)
    if(NOT IS_DIRECTORY "${${dir}}")   # an empty one globs from /
        message(FATAL_ERROR "TlkBuildId.cmake: ${dir} is not a directory: '${${dir}}'")
    endif()
endforeach()
execute_process(COMMAND git describe --always --dirty
    WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE describe OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE git_rc ERROR_QUIET)
if(NOT git_rc EQUAL 0 OR describe STREQUAL "")
    set(describe "nogit")
endif()

file(GLOB gen RELATIVE "${GEN}" "${GEN}/*.c" "${GEN}/*.h")
string(REPLACE "," ";" core "${CORE}")
string(REPLACE "," ";" front_end_hunks "${FRONT_END_HUNKS}")

file(GLOB hunks RELATIVE "${ROOT}" "${ROOT}/cmake/runtime-patches/*.hunks")
set(own "")
foreach(f IN LISTS hunks)
    get_filename_component(name "${f}" NAME)
    if(NOT name IN_LIST front_end_hunks)
        list(APPEND own "${f}")
    endif()
endforeach()

if(NOT DEFINED CORE OR CORE STREQUAL "")
    message(FATAL_ERROR "TlkBuildId.cmake: CORE is empty")
endif()
file(GLOB_RECURSE runtime RELATIVE "${RUNTIME}" "${RUNTIME}/*.c" "${RUNTIME}/*.h" "${RUNTIME}/*.cpp" "${RUNTIME}/*.hpp")

# Appends to QUEUE each runner header that FILE names in an #include "...".
function(queue_runner_headers file)
    file(STRINGS "${file}" includes REGEX "^[ \t]*#[ \t]*include[ \t]*\"")
    foreach(line IN LISTS includes)
        string(REGEX REPLACE "^[^\"]*\"([^\"]+)\".*" "\\1" header "${line}")
        if(EXISTS "${ROOT}/runner/${header}" AND NOT IS_DIRECTORY "${ROOT}/runner/${header}")
            list(APPEND queue "runner/${header}")
        endif()
    endforeach()
    set(queue "${queue}" PARENT_SCOPE)
endfunction()

# The CORE files, and every runner header that they, the runtime, or a hashed hunk include, followed through headers.
set(queue "")
foreach(f IN LISTS core)
    if(NOT EXISTS "${ROOT}/${f}")
        message(FATAL_ERROR "TlkBuildId.cmake: CORE file ${f} is not in ${ROOT}")
    endif()
    list(APPEND queue "${f}")
endforeach()
foreach(f IN LISTS runtime)
    queue_runner_headers("${RUNTIME}/${f}")
endforeach()
foreach(f IN LISTS own)
    queue_runner_headers("${ROOT}/${f}")
endforeach()
while(queue)
    list(POP_FRONT queue f)
    if(f IN_LIST own)
        continue()
    endif()
    list(APPEND own "${f}")
    queue_runner_headers("${ROOT}/${f}")
endwhile()
list(SORT gen)
list(SORT own)
list(SORT runtime)
set(sums "")
foreach(f IN LISTS gen)
    file(SHA256 "${GEN}/${f}" h)
    string(APPEND sums "gen/${f} ${h}\n")
endforeach()
foreach(f IN LISTS runtime)
    file(SHA256 "${RUNTIME}/${f}" h)
    string(APPEND sums "runtime/${f} ${h}\n")
endforeach()
foreach(f IN LISTS own)
    file(SHA256 "${ROOT}/${f}" h)
    string(APPEND sums "${f} ${h}\n")
endforeach()
string(SHA256 all "${sums}")
string(SUBSTRING "${all}" 0 12 short)

set(text "#define TLK_BUILD_ID \"${short}-${LAYOUT}\"\n#define TLK_BUILD_VERSION \"${describe}\"\n")
set(old "")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
    file(WRITE "${OUT}" "${text}")
endif()
