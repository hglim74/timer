#ifndef TIMER_LIB_H
#define TIMER_LIB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t timer_id_t;

/**
 * Reserve a callback to run after delay_ms milliseconds (async).
 * Returns: non-zero timer_id on success, 0 on failure (e.g., shutdown in progress).
 */
timer_id_t timer_run_after_ms(uint64_t delay_ms, void (*func)(void *), void *arg);

/**
 * Convenience: seconds version.
 */
static inline timer_id_t timer_run_after_sec(uint64_t delay_sec, void (*func)(void *), void *arg) {
    return timer_run_after_ms(delay_sec * 1000ULL, func, arg);
}

/**
 * Cancel a scheduled timer if it has not fired yet.
 * Returns: 1 if canceled, 0 if not found / already fired.
 */
int timer_cancel(timer_id_t id);

/**
 * Gracefully shutdown the timer system:
 * - Rejects new timers
 * - Cancels all pending (not-yet-fired) timers
 * - Waits for the timer thread to exit (join)
 *
 * Safe to call multiple times; subsequent calls are no-ops.
 */
void timer_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif // TIMER_LIB_H
