#ifndef ESP_TIMER_H
#define ESP_TIMER_H

// Host test stub: timers are created but never run.
#include <cstdint>

typedef int esp_err_t;
#define ESP_OK 0

struct esp_timer {
    bool active = false;
};
typedef esp_timer* esp_timer_handle_t;

struct esp_timer_create_args_t {
    void (*callback)(void*);
    void* arg;
    const char* name;
};

inline esp_err_t esp_timer_create(const esp_timer_create_args_t*, esp_timer_handle_t* timer)
{
    *timer = new esp_timer();
    return ESP_OK;
}

inline esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t)
{
    timer->active = true;
    return ESP_OK;
}

inline esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t)
{
    timer->active = true;
    return ESP_OK;
}

inline esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    timer->active = false;
    return ESP_OK;
}

inline bool esp_timer_is_active(esp_timer_handle_t timer)
{
    return timer->active;
}

#endif
