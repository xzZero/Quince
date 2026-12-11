set(QUINCE_DEV_ROOT "$ENV{HOME}/Working_2/.quince-dev" CACHE PATH "Root for test temp, data, config, cache and runtime dirs")
foreach(_d tmp data config cache)
    file(MAKE_DIRECTORY "${QUINCE_DEV_ROOT}/${_d}")
endforeach()
file(MAKE_DIRECTORY "${QUINCE_DEV_ROOT}/run")
file(CHMOD "${QUINCE_DEV_ROOT}/run" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

add_executable(quince_test_sandbox_check quince_test_sandbox_check.cpp)
target_compile_definitions(quince_test_sandbox_check PRIVATE QUINCE_DEV_ROOT="${QUINCE_DEV_ROOT}")
add_test(NAME quince_test_sandbox_check COMMAND quince_test_sandbox_check)

foreach(_t wsmac_host_proxy_tests wsmac_http_message_tests
        wsmac_port_forward_tests wsmac_app_quit_tests wsmac_bench_tests wsmac_sleep_ledger_tests
        wsmac_stream_dirty_tests wsmac_window_pixels_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE quince-core)
    add_test(NAME ${_t} COMMAND ${_t})
endforeach()
target_include_directories(wsmac_bench_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsmac-bench/include")
target_compile_definitions(wsmac_window_pixels_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/window_pixels")

find_program(QUINCE_TEST_BASH NAMES bash REQUIRED)
foreach(_s IN ITEMS
        "wsmac-boot-tests.sh|src/wsm-guest/agent/wsmac-boot.sh"
        "wsmac-grow-disk-tests.sh|src/wsm-guest/agent/wsm-grow-disk.sh"
        "wsmac-offline-setup-tests.sh|src/wsm-guest/provision/wsm-offline-setup.sh"
        "wsmac-pick-disk-tests.sh|src/wsm-guest/provision/wsm-pick-disk.sh"
        "wsm-stage-installer-tests.sh|src/wsm-guest/provision/wsm-stage-installer.sh"
        "wsmac-devtools-tests.sh|src/wsm-guest/agent/wsmac-devtools.sh"
        "wsmac-git-credential-tests.sh|src/wsm-guest/agent/git-credential-wsmac.sh"
        "wsmac-install-xcode-tests.sh|src/wsm-guest/agent/wsm-install.sh"
        "wsmac-sim-tests.sh|src/wsm-guest/agent/wsmac-sim.sh")
    string(REPLACE "|" ";" _p "${_s}")
    list(GET _p 0 _test)
    list(GET _p 1 _script)
    string(REGEX REPLACE "\\.sh$" "" _name "${_test}")
    string(REPLACE "-" "_" _name "${_name}")
    add_test(NAME ${_name} COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/${_test}" "${PROJECT_SOURCE_DIR}/${_script}")
endforeach()
add_test(NAME porting_map_check_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/porting-map-check-tests.sh" "${PROJECT_SOURCE_DIR}/scripts/porting-map-check.sh")
add_test(NAME quince_cleanup_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-cleanup-tests.sh" "${PROJECT_SOURCE_DIR}/scripts/quince-cleanup.sh")

find_program(QUINCE_TEST_NODE NAMES node)
if(QUINCE_TEST_NODE)
    foreach(_j IN ITEMS setup_install:setup.js quit_notice:app.js settings:app.js setup_access:setup.js
            settings_nav:app.js settings_sync:app.js settings_pages:app.js contrast:styles.css
            settings_keyboard:app.js instances:app.js library_menu:app.js a11y:styles.css)
        string(REPLACE ":" ";" _p "${_j}")
        list(GET _p 0 _n)
        list(GET _p 1 _f)
        add_test(NAME js_${_n}_tests COMMAND "${QUINCE_TEST_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/js/${_n}_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/${_f}")
    endforeach()
else()
    message(WARNING "node not found: the Manager JS tests are not registered")
endif()

# One call: every test above gets the sandbox env.
get_directory_property(_all_tests TESTS)
set_tests_properties(${_all_tests} PROPERTIES ENVIRONMENT
    "TMPDIR=${QUINCE_DEV_ROOT}/tmp;XDG_DATA_HOME=${QUINCE_DEV_ROOT}/data;XDG_CONFIG_HOME=${QUINCE_DEV_ROOT}/config;XDG_CACHE_HOME=${QUINCE_DEV_ROOT}/cache;XDG_RUNTIME_DIR=${QUINCE_DEV_ROOT}/run")
