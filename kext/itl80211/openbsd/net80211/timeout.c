//
//  timeout.cpp
//  AppleIntelWifiAdapter
//
//  Created by 钟先耀 on 2020/1/30.
//  Copyright © 2020 钟先耀. All rights reserved.
//

/*
 * Copyright (C) 2020  钟先耀
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#ifndef timeout_cpp
#define timeout_cpp

#include <sys/timeout.h>
#include <IOKit/IOCommandGate.h>

extern IOWorkLoop *gMtkWorkloop;
extern IOCommandGate *gMtkCommandGate;

int splnet()
{
    return 1;
}

void splx(int s)
{
}

void timeout_set(MtkTimeout **t, void (*fn)(void *), void *arg)
{
    gMtkCommandGate->runAction(&MtkTimeout::timeout_set, t, (void*)fn, arg);
}

int timeout_add_msec(MtkTimeout **to, int msecs)
{
    return gMtkCommandGate->runAction(&MtkTimeout::timeout_add_msec, to, gMtkWorkloop, &msecs) == kIOReturnSuccess ? 1 : 0;
}

int timeout_add_sec(MtkTimeout **to, int secs)
{
    return timeout_add_msec(to, secs * 1000);
}

int timeout_add_usec(MtkTimeout **to, int usecs)
{
    return timeout_add_msec(to, (int) usecs / 1000);
}

int timeout_del(MtkTimeout **to)
{
    //    IOLog("timeout_del\n");
    return gMtkCommandGate->runAction(&MtkTimeout::timeout_del, to, gMtkWorkloop) == kIOReturnSuccess ? 1 : 0;
}

int timeout_free(MtkTimeout **to)
{
    return gMtkCommandGate->runAction(&MtkTimeout::timeout_free, to, gMtkWorkloop) == kIOReturnSuccess ? 1 : 0;
}

int timeout_pending(MtkTimeout **to)
{
    MtkTimeout *tm;

    /* Read the shadow pending flag directly: this is called on the RX hot
     * path and dispatching through the command gate costs a cross-thread
     * round trip per call.  isPending is only ever toggled inside the
     * timeout helpers or the timer callback on the same workloop. */
    if (to == NULL || (tm = *to) == NULL)
        return 0;
    return tm->isPending ? 1 : 0;
}

int timeout_initialized(MtkTimeout **to)
{
    return (*to) != NULL;
}

#endif /* timeout_cpp */
