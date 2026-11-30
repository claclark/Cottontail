load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")

cc_library(
    name = "monitor",
    srcs = ["monitor.cc"],
    hdrs = ["monitor.h"],
    implementation_deps = [":ignore", "//third_party/efsw"],
    visibility = ["//visibility:public"],
)

cc_library(
    name = "ignore",
    srcs = ["ignore.cc"],
    hdrs = ["ignore.h"],
)

cc_test(
    name = "ignore_test",
    size = "small",
    srcs = ["ignore_test.cc"],
    deps = [":ignore", "@googletest//:gtest_main"],
)

cc_test(
    name = "monitor_test",
    size = "small",
    srcs = ["monitor_test.cc"],
    deps = [":monitor", "@googletest//:gtest_main"],
)
