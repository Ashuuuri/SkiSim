// Host stand-ins for the few Pico SDK calls render.c uses.
#ifndef PREVIEW_PICO_STDLIB_H
#define PREVIEW_PICO_STDLIB_H
#include <stdint.h>
#include <stdbool.h>
typedef uint64_t absolute_time_t;
extern uint64_t preview_now_us;
static inline absolute_time_t get_absolute_time(void) { return preview_now_us; }
static inline absolute_time_t make_timeout_time_ms(uint32_t ms) { return preview_now_us + (uint64_t)ms * 1000; }
static inline int64_t absolute_time_diff_us(absolute_time_t a, absolute_time_t b) { return (int64_t)(b - a); }
static inline void tight_loop_contents(void) {}
#endif
