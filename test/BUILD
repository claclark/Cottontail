load("@rules_cc//cc:defs.bzl", "cc_test")
load("@rules_shell//shell:sh_test.bzl", "sh_test")

cc_test(
    name = "tests",
    srcs = glob(["**/*.cc"], exclude = [
        "cgrep.cc",
        "erasures.cc",
        "filewatcher.cc",
        "hazel.cc",
        "monitor.cc",
        "nfa.cc",
        "optimizer.cc",
        "remote_warren.cc",
        "splade.cc",
    ]) + glob(["**/*.h"]),
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
    linkopts = [
        "-lz",
        "-pthread",
    ],
    data = [
        "books.json",
        "code.txt",
        "ranking.txt",
        "sonnet0.txt",
        "sonnet1.txt",
        "sonnet2.txt",
        "test.tsv",
        "test0.txt",
        "tokenless.txt",
        "test.qrels",
    ],
)

cc_test(
    name = "monitor_test",
    size = "small",
    srcs = ["monitor.cc"],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "filewatcher_test",
    size = "small",
    srcs = ["filewatcher.cc"],
    deps = [
        "//third_party/efsw",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "erasures_test",
    size = "small",
    srcs = ["erasures.cc"],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "splade_test",
    size = "small",
    srcs = ["splade.cc"],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "remote_warren_test",
    size = "small",
    srcs = ["remote_warren.cc"],
    tags = ["requires-network"],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
)

sh_test(
    name = "manage_app_test",
    size = "small",
    srcs = ["manage.sh"],
    data = [
        "//apps:fluffy",
        "//apps:meadowlark",
    ],
    tags = ["requires-network"],
)

sh_test(
    name = "splade_app_test",
    size = "small",
    srcs = ["splade.sh"],
    data = [
        "//apps:fluffy",
        "//apps:meadowlark",
        "//apps:splade",
    ],
)

cc_test(
    name = "cgrep_test",
    size = "small",
    srcs = [
        "cgrep.cc",
    ],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
    linkopts = [
        "-lz",
        "-pthread",
    ],
)

sh_test(
    name = "cgrep_app_test",
    size = "small",
    srcs = [
        "cgrep.sh",
    ],
    data = [
        "//apps:cgrep",
    ],
)

cc_test(
    name = "hazel_test",
    size = "small",
    srcs = [
        "hazel.cc",
    ],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
    linkopts = [
        "-lz",
        "-pthread",
    ],
)

cc_test(
    name = "nfa_test",
    size = "small",
    srcs = [
        "nfa.cc",
    ],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
    linkopts = [
        "-lz",
        "-pthread",
    ],
)

cc_test(
    name = "optimizer_test",
    size = "small",
    srcs = [
        "optimizer.cc",
    ],
    deps = [
        "//src:cottontail",
        "@googletest//:gtest_main",
    ],
    linkopts = [
        "-lz",
        "-pthread",
    ],
)
