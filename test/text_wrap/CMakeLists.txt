add_executable(TextWrapTest
  TextWrapTest.cpp
  ${REPO_ROOT}/src/util/TextWrap.cpp
)

target_include_directories(TextWrapTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(TextWrapTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(TextWrapTest)
