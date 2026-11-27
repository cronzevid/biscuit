add_executable(BarcodeTablesTest
  BarcodeTablesTest.cpp
  QrVersionTest.cpp
)

target_include_directories(BarcodeTablesTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(BarcodeTablesTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(BarcodeTablesTest)
