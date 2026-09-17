load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")
load("//build/kernel/oplus:oplus_modules_define.bzl", "define_oplus_ddk_module", "oplus_ddk_get_target", "oplus_ddk_get_kernel_version", "bazel_support_platform")
load("//build/kernel/oplus:oplus_modules_dist.bzl", "ddk_copy_to_dist_dir")


def define_oplus_local_modules():
    bazel_support_target = oplus_ddk_get_target()

    if bazel_support_platform == "mtk":
        kernel_version = oplus_ddk_get_kernel_version()
        copts = [
            "-I$(ROOT_DIR)/kernel_device_modules-{}/drivers/gpu/mediatek/ged/include".format(kernel_version),
        ]
        local_defines = [
            "MTK_GED_KPI",
            "MTK_GPUFREQ_V2",
            "MTK_GPU_DVFS",
            "GED_DVFS_DEBUG_BUF",
            "MTK_GPU_BM_2",
        ]
        header_deps = []
        ko_deps = []
    else:
        copts = []
        local_defines = []
        header_deps = []
        ko_deps = []


    define_oplus_ddk_module(
        name = "oplus_bsp_game_opt",
        srcs = native.glob([
            "**/*.h",
            "cpu_load.c",
            "cpufreq_limits.c",
            "debug.c",
            "dsu_freq.c",
            "early_detect.c",
            "fake_cpufreq.c",
            "game_ctrl.c",
            "rt_info.c",
            "multi_rt_info.c",
            "task_load_track.c",
            "task_util.c",
            "multi_task_util.c",
            "yield_opt.c",
            "frame_load.c",
            "frame_sync.c",
            "task_boost/heavy_task_boost.c",
            "task_boost/boost_proc.c",
            "oem_data/game_oem_data.c",
            "critical_task_boost.c",
            "geas_ctrl.c",
            "hybrid_frame_sync.c",
            "game_sysctl.c",
            "gpu_ctrl.c",
        ]),
        includes = ["."],
        copts = copts + select({
            ("//build/kernel/kleaf:gcov_is_true" if bazel_support_platform == "unisoc" else "//build/kernel/kleaf:kocov_is_true"): ["-fprofile-arcs", "-ftest-coverage"],
            "//conditions:default": [],
        }),
        ko_deps = ko_deps,
        header_deps = header_deps,
        local_defines = local_defines,
        conditional_defines = {
            "mtk": ["CONFIG_OPLUS_SYSTEM_KERNEL_MTK"],
            "qcom": ["CONFIG_OPLUS_SYSTEM_KERNEL_QCOM"],
        },
    )

    ddk_copy_to_dist_dir(
        name = "oplus_bsp_game",
        module_list = [
            "oplus_bsp_game_opt",
        ],
    )
