# L-201: wsm_find_test_bash on a fake PATH. Run: cmake -DWORK=<empty dir> -P find-test-bash-tests.cmake
include("${CMAKE_CURRENT_LIST_DIR}/find_test_bash.cmake")
if(NOT WORK)
    message(FATAL_ERROR "set -DWORK=<scratch folder>")
endif()
file(REMOVE_RECURSE "${WORK}")
foreach(f cmd/git.exe bin/bash.exe usr/bin/bash.exe plain/bash.exe sys/System32/bash.exe apps/WindowsApps/bash.exe)
    file(WRITE "${WORK}/${f}" "")
endforeach()
file(TO_NATIVE_PATH "${WORK}" W)

function(expect path_value want what)
    set(ENV{PATH} "${path_value}")
    wsm_find_test_bash(got "${WORK}/no-source")
    if(NOT got STREQUAL want)
        message(FATAL_ERROR "${what}: got '${got}', want '${want}'")
    endif()
endfunction()

# Git's installer puts only Git\cmd on PATH: the bash beside git.exe is found (the L-201 host).
expect("${W}\\sys\\System32;${W}\\cmd" "${WORK}/bin/bash.exe" "git.exe on PATH")
# A bash.exe on PATH comes first, in PATH order.
expect("${W}\\plain;${W}\\cmd" "${WORK}/plain/bash.exe" "bash.exe on PATH")
# Git Bash's PATH (Git\usr\bin): Git\bin\bash.exe, as CI uses.
expect("${W}\\usr\\bin;${W}\\cmd" "${WORK}/bin/bash.exe" "Git usr/bin on PATH")
# WSL's launchers are never taken.
if(NOT EXISTS "C:/Program Files/Git/bin/bash.exe")
    expect("${W}\\sys\\System32;${W}\\apps\\WindowsApps" "" "WSL bash only")
else()
    expect("${W}\\sys\\System32;${W}\\apps\\WindowsApps" "C:/Program Files/Git/bin/bash.exe" "WSL bash only")
endif()
file(REMOVE_RECURSE "${WORK}")
message(STATUS "wsmac_find_test_bash_tests passed")
