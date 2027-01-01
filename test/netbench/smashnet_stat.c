/*
 * smashnet_stat
 * -------------
 * Shows the poll statistics of a running smashnet.device: polls done,
 * polls which found a frame, frames sent, and the current poll interval
 * in milliseconds (see ../docs/netbench.md).
 *
 * This reaches into the driver's private context, so it must be built
 * from the same amiga/smashnet.h as the driver it is used with.
 */
#include "smashnet.h"

const char version_tag[] = "$VER: smashnet_stat 1.0 (2026-12-31)";

int
main(void)
{
    struct SmashNetDevice *device;
    ULONG st[4] = { 0, 0, 0, 0 };
    int found = 0;

    Forbid();
    device = (struct SmashNetDevice *)
             FindName(&SysBase->DeviceList, (STRPTR) SMASHNET_NAME);
    if (device != NULL && device->context != NULL) {
        found = 1;
        st[0] = device->context->stat_polls;
        st[1] = device->context->stat_hits;
        st[2] = device->context->stat_tx;
        st[3] = device->context->stat_poll_ms;
    }
    Permit();

    if (!found) {
        printf("%s is not running\n", SMASHNET_NAME);
        return (5);
    }
    printf("polls %lu hits %lu tx %lu poll_ms %lu\n",
           st[0], st[1], st[2], st[3]);
    return (0);
}
