add_executable(lila_learn_tests
    main.cpp
    test_aliases.cpp
    test_lessons.cpp
    test_learn_pipeline.cpp)
target_link_libraries(lila_learn_tests PRIVATE LilaScene doctest::doctest)
target_include_directories(lila_learn_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
add_test(NAME lila_learn_tests COMMAND lila_learn_tests)
