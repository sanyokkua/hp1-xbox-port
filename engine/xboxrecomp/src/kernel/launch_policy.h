/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * launch_policy.h -- what HalReturnToFirmware does with a title's request to leave.
 *
 * On the Xbox a title hands off to the dashboard by filling the launch data page (type 1, "launch the dashboard",
 * with a reason in the first dword of its data at +0x400) and rebooting (routine 2). The port has no dashboard. For
 * "quit to the main menu" and "a fatal error" leaving is still right: the process exits. Any other reason asks the
 * dashboard to show a page of its own -- memory, settings, music, network set-up, or an Xbox Live task such as
 * creating an account. The port cannot show those, and the console is offline, so the request is refused: the call
 * returns to the title with a failure (XWriteTitleInfoAndReboot then returns an error from XLaunchNewImage) and the
 * title stays in its menu instead of the app closing. Pure, so the unit test can drive it. */
#ifndef LAUNCH_POLICY_H
#define LAUNCH_POLICY_H
#include <stdint.h>

#define LAUNCH_ROUTINE_QUICK_REBOOT  2u   /* HalQuickRebootRoutine: how XLaunchNewImage reboots */
#define LAUNCH_TYPE_DASHBOARD        1u   /* LDT_LAUNCH_DASHBOARD */
#define LAUNCH_REASON_MAIN_MENU      0u   /* XLD_LAUNCH_DASHBOARD_MAIN_MENU: the title quits */
#define LAUNCH_REASON_ERROR          1u   /* XLD_LAUNCH_DASHBOARD_ERROR: the title cannot go on */

enum { LAUNCH_EXIT = 0, LAUNCH_REFUSE = 1 };

/* routine: HalReturnToFirmware's argument; has_page: the launch data page pointer is set; type: its first dword;
 * reason: the first dword of its launch data. */
static inline int launch_policy(uint32_t routine, int has_page, uint32_t type, uint32_t reason)
{
    if (routine != LAUNCH_ROUTINE_QUICK_REBOOT || !has_page || type != LAUNCH_TYPE_DASHBOARD)
        return LAUNCH_EXIT;
    if (reason == LAUNCH_REASON_MAIN_MENU || reason == LAUNCH_REASON_ERROR)
        return LAUNCH_EXIT;
    return LAUNCH_REFUSE;
}
#endif
