load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")
load("//build/kernel/oplus:oplus_modules_define.bzl", "define_oplus_ddk_module", "bazel_support_platform")
load("//build/kernel/oplus:oplus_modules_dist.bzl", "ddk_copy_to_dist_dir")

# unisoc 用 gcov_is_true，其他平台用 kocov_is_true
_COPTS_GCOV_LABEL = "//build/kernel/kleaf:gcov_is_true" if bazel_support_platform == "unisoc" else "//build/kernel/kleaf:kocov_is_true"

def define_oplus_local_modules():
    copts = select({
        _COPTS_GCOV_LABEL: ["-fprofile-arcs", "-ftest-coverage"],
        "//conditions:default": [],
    })

    define_oplus_ddk_module(
        name = "horae_shell_temp",
        srcs = native.glob([
            "**/*.h",
            "horae_shell_temp.c",
        ]),
        includes = ["."],
        copts = copts,
    )

    define_oplus_ddk_module(
        name = "thermal_pa_adc",
        srcs = native.glob([
            "**/*.h",
            "thermal_pa_adc.c",
        ]),
        includes = ["."],
        copts = copts,
    )

    define_oplus_ddk_module(
        name = "oplus_ipa_thermal",
        srcs = native.glob([
            "**/*.h",
            "oplus_ipa_thermal.c",
        ]),
        ko_deps = [
            "//vendor/oplus/kernel/cpu/thermal:horae_shell_temp",
        ],
        includes = ["."],
        copts = copts,
    )

    ddk_copy_to_dist_dir(
        name = "oplus_horae",
        module_list = [
            "horae_shell_temp",
            "thermal_pa_adc",
            "oplus_ipa_thermal",
        ],
    )
