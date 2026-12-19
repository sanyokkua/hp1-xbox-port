/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/*
 * ohci_core.h -- the pure parts of the OHCI model in ohci.c: where a bus
 * address lives in guest memory, the done queue the controller holds until the
 * driver has taken the last one, and which pad a transfer is for. No guest
 * memory of its own: callers pass the accessors, so the unit test can use a
 * plain array (engine/tests/test_usb_pad.c).
 */
#ifndef XBOX_OHCI_CORE_H
#define XBOX_OHCI_CORE_H

#include <stdint.h>

/* Every address a USB driver gives the controller (HCCA, ED and TD links,
 * buffers) is a bus address from MmGetPhysicalAddress. For memory from the
 * contiguous arena that is its physical offset, reached in the guest at
 * 0x80000000 + bus; so is anything below 0x10000 (contiguous memory handed
 * out before the arena moved above the image). A tagged address is ordinary
 * RAM (kernel/xbox_phys_tag.h). Anything else is already a guest address.
 * 0 stays 0 (no descriptor). */
uint32_t ohci_bus_to_guest(uint32_t bus, int (*is_physical)(uint32_t bus));

/* Guest word access by bus address, as the done queue needs it. */
typedef uint32_t (*ohci_rd32_fn)(uint32_t bus);
typedef void     (*ohci_wr32_fn)(uint32_t bus, uint32_t v);

#define OHCI_INTR_WDH      0x00000002u
#define OHCI_HCCA_DONEHEAD 0x84u

/* Retire one TD: link it in front of the held list (its NextTD = the old
 * head), newest first as OHCI orders the done queue. `held` is HcDoneHead. */
void ohci_done_push(uint32_t *held, uint32_t td, ohci_wr32_fn wr);

/* Hand the held list to the driver: only when something is held and WDH is
 * clear (while WDH is set, HccaDoneHead belongs to the driver). Writes it to
 * HccaDoneHead (when the HCCA is set), empties HcDoneHead, raises WDH.
 * Returns 1 when it published. */
int ohci_done_publish(uint32_t *held, uint32_t *intr_status, uint32_t hcca, ohci_wr32_fn wr);

/* Which pad a transfer to function address `fa` is for: among the pads that
 * are live (plugged, port enabled) and have that address, the one reset last.
 * Address 0 is thus the pad being enumerated. -1 = nobody answers. */
int ohci_pick_pad(int npads, const int *live, const uint8_t *address,
                  const uint32_t *reset_seq, uint8_t fa);

/* Set or clear bits of a register the guest and the controller thread both
 * write (HcInterruptStatus), as one atomic step each. */
void ohci_reg_set(uint32_t *reg, uint32_t bits);
void ohci_reg_clear(uint32_t *reg, uint32_t bits);

/* Where the pads go on the device controller's root hub. `port1_env`,
 * `port2_env` and `pads_env` are RECOMP_USB_PORT, RECOMP_USB_PORT2 and
 * RECOMP_USB_PADS (NULL when unset); `nports` is the root hub's port count.
 * The first pad's port is clamped into range (default 0). The second pad takes
 * its own port (default: the first port not used by the first pad) and is left
 * out when RECOMP_USB_PADS is 1 or no distinct valid port exists. Fills
 * `ports_out[0..1]`; returns how many pads go on the bus (1 or 2). */
int ohci_plan_pad_ports(const char *port1_env, const char *port2_env, const char *pads_env,
                        unsigned nports, int ports_out[2]);

#endif /* XBOX_OHCI_CORE_H */
