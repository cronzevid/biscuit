add_executable(VersionUtilsTest
  VersionUtilsTest.cpp
)

target_include_directories(VersionUtilsTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(VersionUtilsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(VersionUtilsTest)
