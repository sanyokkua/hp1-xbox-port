/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * ob_handle_obj.h -- the guest objects ObReferenceObjectByHandle hands out for handles that are not threads.
 *
 * On the Xbox the call returns the kernel object behind a handle (for an event, its KEVENT), and the caller may pass
 * it to KeSetEvent or KeWaitForSingleObject. The XDK's XInput does exactly that for XInputSetState with an event in
 * the feedback header: it references the event at submission and its USB completion calls KeSetEvent on the object,
 * while the title waits on the handle. Here a handle's object is a host object, so the bridge makes a small guest
 * object (a dispatcher header) per handle, shadowed to that host object (kernel_bridge.c, ke_shadow), and keeps it in
 * this table: the same handle gives the same object, a handle value reused for another host object re-points it.
 *
 * Pure: no locks, no allocation (the caller holds its lock and makes the guest object). */
#ifndef OB_HANDLE_OBJ_H
#define OB_HANDLE_OBJ_H

#include <stdint.h>

typedef struct {
    uint32_t token;    /* the guest handle value; 0 = free slot */
    void    *host;     /* the host object it resolved to when the guest object was (re)pointed */
    uint32_t obj;      /* the guest object (dispatcher header); 0 until the caller makes it */
} ObHandleObj;

enum { OB_OBJ_SAME = 0, OB_OBJ_REPOINT = 1, OB_OBJ_NEW = 2 };

/* The slot for token, now resolving to host: OB_OBJ_SAME (its object stands), OB_OBJ_REPOINT (the handle value now
 * names another host object: the object stays, its shadow must follow host) or OB_OBJ_NEW (a free slot, token and
 * host stored, obj 0: the caller makes the object). Returns the slot index, or -1 when the table is full. */
static inline int ob_handle_obj_slot(ObHandleObj *t, int n, uint32_t token, void *host, int *what)
{
    int i, free_slot = -1;

    for (i = 0; i < n; i++) {
        if (t[i].token == token) {
            *what = t[i].host == host ? OB_OBJ_SAME : OB_OBJ_REPOINT;
            t[i].host = host;
            return i;
        }
        if (!t[i].token && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return -1;
    t[free_slot].token = token;
    t[free_slot].host = host;
    t[free_slot].obj = 0;
    *what = OB_OBJ_NEW;
    return free_slot;
}

#endif
