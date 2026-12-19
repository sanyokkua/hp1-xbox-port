/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* ohci_core.c -- see ohci_core.h. */
#include "ohci_core.h"
#include "../kernel/xbox_phys_tag.h"

#include <stdlib.h>

#define OHCI_GUEST_PHYS_BASE 0x80000000u   /* XBOX_CONTIG_BASE */
#define OHCI_LOW_PHYS_LIMIT  0x00010000u

uint32_t ohci_bus_to_guest(uint32_t bus, int (*is_physical)(uint32_t bus))
{
    if (bus == 0)
        return 0;
    if (xbox_phys_is_lowram(bus))
        return xbox_phys_lowram_va(bus);
    if (bus < OHCI_LOW_PHYS_LIMIT || (is_physical && is_physical(bus)))
        return OHCI_GUEST_PHYS_BASE + bus;
    return bus;
}

void ohci_done_push(uint32_t *held, uint32_t td, ohci_wr32_fn wr)
{
    wr(td + 8, *held);
    *held = td;
}

int ohci_done_publish(uint32_t *held, uint32_t *intr_status, uint32_t hcca, ohci_wr32_fn wr)
{
    if (!*held || (*intr_status & OHCI_INTR_WDH))
        return 0;
    if (hcca)
        wr(hcca + OHCI_HCCA_DONEHEAD, *held);
    *held = 0;
    ohci_reg_set(intr_status, OHCI_INTR_WDH);
    return 1;
}

void ohci_reg_set(uint32_t *reg, uint32_t bits)
{
    __atomic_fetch_or(reg, bits, __ATOMIC_SEQ_CST);
}

void ohci_reg_clear(uint32_t *reg, uint32_t bits)
{
    __atomic_fetch_and(reg, ~bits, __ATOMIC_SEQ_CST);
}

/* A decimal switch, or `fallback` when it is unset or not a number. */
static long env_number(const char *text, long fallback)
{
    char *end;
    long v;

    if (!text || !*text)
        return fallback;
    v = strtol(text, &end, 10);
    return end == text ? fallback : v;
}

int ohci_plan_pad_ports(const char *port1_env, const char *port2_env, const char *pads_env,
                        unsigned nports, int ports_out[2])
{
    long last = nports ? (long)nports - 1 : 0;
    long first = env_number(port1_env, 0);
    long second;

    first = first < 0 ? 0 : (first > last ? last : first);
    second = env_number(port2_env, first == 0 ? 1 : 0);
    ports_out[0] = (int)first;
    ports_out[1] = (int)second;

    if (env_number(pads_env, 2) == 1)
        return 1;
    if (second < 0 || second > last || second == first)
        return 1;                          /* also covers a one-port hub */
    return 2;
}

int ohci_pick_pad(int npads, const int *live, const uint8_t *address,
                  const uint32_t *reset_seq, uint8_t fa)
{
    int i, best = -1;

    for (i = 0; i < npads; i++) {
        if (!live[i] || address[i] != fa)
            continue;
        if (best < 0 || reset_seq[i] > reset_seq[best])
            best = i;
    }
    return best;
}
