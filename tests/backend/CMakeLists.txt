add_test(
    NAME backend.smoke
    COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/backend.test.cjs"
)
add_test(NAME backend.console COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/console.test.cjs")
add_test(NAME backend.users-transport COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/users-transport.test.cjs")
add_test(NAME backend.users-roster-saved COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/users-roster-saved.test.cjs")
add_test(NAME backend.user-stats COMMAND node --test
    "${CMAKE_CURRENT_SOURCE_DIR}/user-stats.test.cjs" "${CMAKE_CURRENT_SOURCE_DIR}/user-stats-lifecycle.test.cjs")
add_test(NAME backend.backup COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/backup.test.cjs")
add_test(NAME backend.config-drafts COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/config-drafts.test.cjs")
add_test(NAME backend.core-reboot-resume COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/core-reboot-resume.test.cjs")
add_test(NAME backend.host-metrics COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/host-metrics.test.cjs")
add_test(NAME backend.waterwall-upgrade COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/waterwall-upgrade.test.cjs")
set_tests_properties(backend.smoke backend.console backend.users-transport backend.users-roster-saved backend.user-stats backend.backup backend.config-drafts backend.core-reboot-resume backend.host-metrics PROPERTIES
    ENVIRONMENT "WAVE_BACKEND=$<TARGET_FILE:wave-backend>"
    LABELS backend
)
# These limits cover entire Node suites. Individual requests have their own deadlines.
# Smoke includes multiple process restarts and scheduled catalog checks.
set_tests_properties(backend.smoke PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,180,120>")
set_tests_properties(backend.console backend.users-transport backend.user-stats PROPERTIES TIMEOUT 45)
# Debug builds spend more time parsing large rosters, configs and backup fixtures.
set_tests_properties(backend.users-roster-saved PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,75,45>")
set_tests_properties(backend.config-drafts backend.backup PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,120,75>")
# Startup-resume coverage includes several five-second healthy-launch observations.
set_tests_properties(backend.core-reboot-resume PROPERTIES TIMEOUT 240)
set_tests_properties(backend.host-metrics PROPERTIES TIMEOUT 45)
set_tests_properties(backend.waterwall-upgrade PROPERTIES
    ENVIRONMENT "WAVE_BACKEND=$<TARGET_FILE:wave-backend>"
    LABELS backend
    TIMEOUT 90
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(wave-test-listener-faults MODULE listener_faults.c)
    target_link_libraries(wave-test-listener-faults PRIVATE ${CMAKE_DL_LIBS})
    set_property(TEST backend.user-stats APPEND PROPERTY ENVIRONMENT
        "WAVE_TEST_LISTENER_FAULTS=$<TARGET_FILE:wave-test-listener-faults>")
endif()

if(WAVE_ENABLE_AUTH)
    add_test(NAME backend.auth COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/auth.test.cjs")
    add_test(NAME backend.tls COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/tls.test.cjs")
    add_test(NAME backend.user-stats-transport COMMAND node --test "${CMAKE_CURRENT_SOURCE_DIR}/user-stats-transport.test.cjs")
    set_tests_properties(backend.auth backend.tls backend.user-stats-transport PROPERTIES
        ENVIRONMENT "WAVE_BACKEND=$<TARGET_FILE:wave-backend>"
        LABELS backend
        TIMEOUT 60
    )
    set_tests_properties(backend.auth PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,120,60>")
endif()
