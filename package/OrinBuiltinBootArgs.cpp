// SPDX-License-Identifier: MIT
// Static kernel-only boot arguments built into libOrinBoardServices.a.
// Explicit command-line arguments in unixnu.toml always override these defaults
// (requires pexpert/gen/bootargs.c fallback via orin-builtin-boot-args.patch;
// static_if callers such as validation_disables are already wired via
// kperf-static-if-builtin-args.patch).
//
// Keeps unixnu.toml kernel_args well below DarwinBoot's 980-byte budget.
// Userspace-read switches (such as ci-mps=0) remain in board.toml kernel_args.

extern "C" char PE_builtin_boot_args[] =
    "sched_preemption_disable_debug_mode=0 "
    "interrupt-masked-debug-mode=0 "
    "validation_disables=0x3ddfc "
    "acm_fastsim=1 "
    "exec-env=iconservicesagent:CI_ENABLE_MPS=0 "
    "vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd,corebrightnessd,apsd,"
    "identityservicesd,imagent,AirPlayXPCHelper,AirPlayUIAgent,sharingd,rapportd,"
    "ControlCenter,wifip2pd,Weather,WeatherWidget";
