// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-run-end: how the in-process guest's boot thread ends a run
// (src/vm_run_end.h). A halt is STOPPED with its status and the error as it
// was; a reboot runs again; a run the lost GPU context ended (a reboot
// too) FAILED with its reason; a stop asked for meanwhile STOPPED with the
// error as it was (not the lost context's); a run that did not stop (rc <
// 0) FAILED with the kernel's error, the lost context's reason after it.
#include <string>

#include "check.h"
#include "van/kernel_host.h"
#include "vm_run_end.h"

namespace vmi = van::runtime::vm;

namespace {

const std::string kGpu = "the renderer's GPU context was lost (the probe's context reports a reset); Android "
                         "cannot draw again in this process: open the app again";
const std::string kStuck = "a vCPU did not leave the kernel within 30 s of the stop request";

}  // namespace

TEST(halt_and_reboot)
{
    vmi::RunEnd e = vmi::run_end(0, "", false, false, "", "");
    CHECK(!e.reboot);
    CHECK_EQ(e.state, VAN_VM_STOPPED);
    CHECK_EQ(e.detail, 0);
    CHECK(e.error.empty());
    e = vmi::run_end(VAN_BRIDGE_REBOOT, "", false, false, "", "");
    CHECK(e.reboot);
    CHECK_EQ(e.state, VAN_VM_REBOOTING);
    // a reboot asked for while stopping is the stop
    e = vmi::run_end(VAN_BRIDGE_REBOOT, "", true, false, "", "");
    CHECK(!e.reboot);
    CHECK_EQ(e.state, VAN_VM_STOPPED);
    e = vmi::run_end(VAN_KERNEL_HOST_STOPPED, "", true, false, "", "earlier");
    CHECK_EQ(e.state, VAN_VM_STOPPED);
    CHECK_EQ(e.detail, VAN_KERNEL_HOST_STOPPED);
    CHECK(e.error == "earlier");
}

TEST(lost_gpu_context)
{
    // the run that the loss stopped, and a reboot that came with the loss
    for (const int64_t rc : {int64_t{VAN_KERNEL_HOST_STOPPED}, int64_t{VAN_BRIDGE_REBOOT}, int64_t{0}}) {
        const vmi::RunEnd e = vmi::run_end(rc, "", false, true, kGpu, "");
        CHECK(!e.reboot);
        CHECK_EQ(e.state, VAN_VM_FAILED);
        CHECK_EQ(e.detail, -1);
        CHECK(e.error == kGpu);
    }
}

TEST(a_stop_meanwhile_is_a_stop)
{
    const vmi::RunEnd e = vmi::run_end(VAN_KERNEL_HOST_STOPPED, "", true, true, kGpu, "");
    CHECK(!e.reboot);
    CHECK_EQ(e.state, VAN_VM_STOPPED);
    CHECK_EQ(e.detail, VAN_KERNEL_HOST_STOPPED);
    CHECK(e.error.empty());
}

TEST(a_run_that_did_not_stop_keeps_the_kernels_error)
{
    vmi::RunEnd e = vmi::run_end(-1, kStuck, false, false, "", "");
    CHECK_EQ(e.state, VAN_VM_FAILED);
    CHECK_EQ(e.detail, -1);
    CHECK(e.error == kStuck);
    // with the loss (its stop left a vCPU in the kernel), and with a stop
    // asked for meanwhile
    for (const bool stop : {false, true}) {
        e = vmi::run_end(-1, kStuck, stop, true, kGpu, "");
        CHECK(!e.reboot);
        CHECK_EQ(e.state, VAN_VM_FAILED);
        CHECK_EQ(e.detail, -1);
        CHECK(e.error == kStuck + "; " + kGpu);
    }
    e = vmi::run_end(-1, "", false, true, kGpu, "");
    CHECK(e.error == kGpu);
}
