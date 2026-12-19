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
 * One slot per slot of the bridge's handle table, indexed the same way, so every handle the bridge can hand out has
 * room. A title that leaks an event per call needs that: HP1 creates one for every rumble and never closes it. The
 * table had 256 slots searched in turn; once full, XInputSetState could not reference the event, dropped it, the
 * title's wait on it returned at once and the USB transfer completed into the title's dead stack frame.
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

/* The slot for token (whose handle-table slot is index), now resolving to host: OB_OBJ_SAME (its object stands),
 * OB_OBJ_REPOINT (the handle value now names another host object: the object stays, its shadow must follow host) or
 * OB_OBJ_NEW (the slot was free or held another token: token and host stored, obj 0, the caller makes the object).
 * Returns index, or -1 when index is not a slot of the table (0, or n and above). */
static inline int ob_handle_obj_slot(ObHandleObj *t, int n, uint32_t index, uint32_t token, void *host, int *what)
{
    ObHandleObj *s;

    if (index == 0 || index >= (uint32_t)n)
        return -1;
    s = &t[index];
    if (s->token == token) {
        *what = s->host == host ? OB_OBJ_SAME : OB_OBJ_REPOINT;
        s->host = host;
        return (int)index;
    }
    s->token = token;
    s->host = host;
    s->obj = 0;
    *what = OB_OBJ_NEW;
    return (int)index;
}

#endif
