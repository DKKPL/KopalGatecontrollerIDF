#ifndef FREERTOS_EVENT_GROUPS_H
#define FREERTOS_EVENT_GROUPS_H

// Host test stub: an event group is a plain bit set, wait() returns at once.
#include "freertos/FreeRTOS.h"

struct EventGroupDef_t {
    uint32_t bits = 0;
};
typedef EventGroupDef_t* EventGroupHandle_t;
typedef uint32_t EventBits_t;

inline EventGroupHandle_t xEventGroupCreate()
{
    return new EventGroupDef_t();
}

inline EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits)
{
    group->bits |= bits;
    return group->bits;
}

inline EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t bits)
{
    const EventBits_t before = group->bits;
    group->bits &= ~bits;
    return before;
}

inline EventBits_t xEventGroupGetBits(EventGroupHandle_t group)
{
    return group->bits;
}

inline EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t, BaseType_t, BaseType_t, TickType_t)
{
    return group->bits;
}

#endif
