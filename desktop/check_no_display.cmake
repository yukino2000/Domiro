execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=DISPLAY --unset=WAYLAND_DISPLAY
            --unset=WAYLAND_SOCKET --unset=XDG_RUNTIME_DIR --unset=GDK_BACKEND
            "${SMOKE}" "${BACKEND}" overlay --probe
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 10)
if(NOT result STREQUAL "2" OR NOT stderr MATCHES "${BACKEND}.*${EXPECT}" OR NOT stdout STREQUAL "")
    message(FATAL_ERROR "Expected ${BACKEND} to reject launch (${EXPECT}), got ${result}\n${stdout}${stderr}")
endif()
