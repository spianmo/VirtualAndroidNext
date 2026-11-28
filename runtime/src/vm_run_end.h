// SPDX-License-Identifier: GPL-2.0-or-later
//
// How the in-process guest's boot thread ends a run of the kernel (vm.cpp,
// boot_loop()): from the kernel's result, whether a stop was asked for and
// whether the renderer's GPU context was lost meanwhile (van/vm.h,
// van_vm_gpu_pause()). A run that did not stop (a vCPU that did not leave
// the kernel) fails with the kernel's error, the lost context's reason
// after it; a run the lost context ended fails with its reason; a stop
// asked for meanwhile is a stop, its error unchanged; a reboot runs the
// kernel again unless one of those came.
#pragma once

#include <cstdint>
#include <string>

#include "van/kernel_bridge.h"
#include "van/vm.h"

namespace van::runtime::vm {

struct RunEnd {
    bool reboot = false;                  // the next run (REBOOTING)
    van_vm_state state = VAN_VM_STOPPED;  // else the last state, with its detail
    int64_t detail = 0;
    std::string error;                    // van_vm_info.error from now
};

// rc and kernel_error: van_kernel_host_run()'s (the error for rc < 0);
// gpu_failure: the lost context's text (gpu_failed); error: van_vm_info's
// error so far
inline RunEnd run_end(int64_t rc, const std::string& kernel_error, bool stop_requested, bool gpu_failed,
                      const std::string& gpu_failure, const std::string& error)
{
    RunEnd e;
    e.error = error;
    if (rc < 0) {
        e.state = VAN_VM_FAILED;
        e.detail = rc;
        e.error = kernel_error;
        if (gpu_failed) e.error = kernel_error.empty() ? gpu_failure : kernel_error + "; " + gpu_failure;
        return e;
    }
    if (gpu_failed && !stop_requested) {
        e.state = VAN_VM_FAILED;
        e.detail = -1;
        e.error = gpu_failure;
        return e;
    }
    if (rc == VAN_BRIDGE_REBOOT && !stop_requested) {
        e.reboot = true;
        e.state = VAN_VM_REBOOTING;
        return e;
    }
    e.state = VAN_VM_STOPPED;
    e.detail = rc;
    return e;
}

}  // namespace van::runtime::vm
