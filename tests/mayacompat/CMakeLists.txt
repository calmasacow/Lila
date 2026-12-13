add_subdirectory(mel)

# Python suites, run inside lilabatch.
function(lila_mayacompat_test name script)
    add_test(NAME lila_mayacompat_${name} COMMAND lilabatch -q -b ${CMAKE_CURRENT_SOURCE_DIR}/${script})
    set_tests_properties(lila_mayacompat_${name} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LILA_CRASH_NO_UI=1;LILA_CONFIG_DIR=${CMAKE_BINARY_DIR}/mayacompat/config/${name}" TIMEOUT 300)
endfunction()
lila_mayacompat_test(cmds test_cmds.py)
lila_mayacompat_test(loops test_loops.py)
lila_mayacompat_test(translate test_translate.py)
lila_mayacompat_test(translate_mel test_translate_mel.py)
lila_mayacompat_test(om om_harness.py)
lila_mayacompat_test(ui ui_harness.py)

# The corpus of real Maya tools, where it is fetched (scripts/maya_corpus.py): run by its label, never by a routine -R.
if(EXISTS "X:/maya-corpus")
    add_test(NAME mayacompat_corpus COMMAND ${Python_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/maya_harness.py
        --lilabatch $<TARGET_FILE:lilabatch> --out ${CMAKE_BINARY_DIR}/mayacompat)
    set_tests_properties(mayacompat_corpus PROPERTIES LABELS "mayacompat_corpus;known_failing" TIMEOUT 1200)
endif()
