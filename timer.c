#include "timer.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

/* ---------- internal structures ---------- */

typedef struct task {
    timer_id_t id;
    struct timespec exec_time;     // CLOCK_MONOTONIC absolute time
    void (*func)(void *);
    void *arg;
    struct task *next;
} task_t;

/* ---------- globals (protected by lock) ---------- */

static task_t *g_head = NULL;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cond;                 // uses CLOCK_MONOTONIC
static pthread_t       g_thread;

static pthread_once_t  g_once = PTHREAD_ONCE_INIT;

static int             g_started = 0;          // thread created?
static int             g_shutting_down = 0;    // reject new timers
static int             g_shutdown_done = 0;    // shutdown completed

static timer_id_t      g_next_id = 1;

/* ---------- helpers ---------- */

static int timespec_cmp(const struct timespec *a, const struct timespec *b) {
    if (a->tv_sec < b->tv_sec) return -1;
    if (a->tv_sec > b->tv_sec) return  1;
    if (a->tv_nsec < b->tv_nsec) return -1;
    if (a->tv_nsec > b->tv_nsec) return  1;
    return 0;
}

static struct timespec timespec_add_ms(struct timespec t, uint64_t ms) {
    t.tv_sec  += (time_t)(ms / 1000ULL);
    t.tv_nsec += (long)((ms % 1000ULL) * 1000000ULL);
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec += 1;
        t.tv_nsec -= 1000000000L;
    }
    return t;
}

static void task_list_insert_sorted(task_t *t) {
    // g_lock must be held
    if (!g_head || timespec_cmp(&t->exec_time, &g_head->exec_time) < 0) {
        t->next = g_head;
        g_head = t;
        return;
    }
    task_t *cur = g_head;
    while (cur->next && timespec_cmp(&cur->next->exec_time, &t->exec_time) <= 0) {
        cur = cur->next;
    }
    t->next = cur->next;
    cur->next = t;
}

static void free_all_pending_tasks_locked(void) {
    // g_lock must be held
    task_t *cur = g_head;
    while (cur) {
        task_t *n = cur->next;
        free(cur);
        cur = n;
    }
    g_head = NULL;
}

/* ---------- timer thread ---------- */

static void *timer_thread_main(void *arg) {
    (void)arg;

    pthread_mutex_lock(&g_lock);

    while (1) {
        if (g_shutting_down && !g_head) {
            break; // graceful exit
        }

        if (!g_head) {
            pthread_cond_wait(&g_cond, &g_lock);
            continue;
        }

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);

        if (timespec_cmp(&g_head->exec_time, &now) <= 0) {
            task_t *t = g_head;
            g_head = t->next;

            // Execute without holding the lock
            pthread_mutex_unlock(&g_lock);
            t->func(t->arg);
            free(t);
            pthread_mutex_lock(&g_lock);
        } else {
            // Sleep until the next task time or a new task/cancel/shutdown signal
            pthread_cond_timedwait(&g_cond, &g_lock, &g_head->exec_time);
        }
    }

    pthread_mutex_unlock(&g_lock);
    return NULL;
}

/* ---------- init (pthread_once) ---------- */

static void timer_init_once(void) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    // Use MONOTONIC clock for timed waits (prevents issues if wall clock changes)
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cond, &attr);
    pthread_condattr_destroy(&attr);

    // Start thread
    g_started = 1;
    pthread_create(&g_thread, NULL, timer_thread_main, NULL);
}

/* ---------- public API ---------- */

timer_id_t timer_run_after_ms(uint64_t delay_ms, void (*func)(void *), void *arg) {
    if (!func) return 0;

    pthread_once(&g_once, timer_init_once);

    pthread_mutex_lock(&g_lock);
    if (g_shutting_down || g_shutdown_done) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    task_t *t = (task_t *)malloc(sizeof(task_t));
    if (!t) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);

    t->id = g_next_id++;
    t->exec_time = timespec_add_ms(now, delay_ms);
    t->func = func;
    t->arg = arg;
    t->next = NULL;

    task_list_insert_sorted(t);

    // Wake timer thread: next deadline may have changed
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);

    return t->id;
}

int timer_cancel(timer_id_t id) {
    if (id == 0) return 0;

    pthread_once(&g_once, timer_init_once);

    pthread_mutex_lock(&g_lock);

    task_t *cur = g_head;
    task_t *prev = NULL;

    while (cur) {
        if (cur->id == id) {
            if (prev) prev->next = cur->next;
            else g_head = cur->next;

            free(cur);

            // Wake timer thread: head might have changed
            pthread_cond_signal(&g_cond);
            pthread_mutex_unlock(&g_lock);
            return 1;
        }
        prev = cur;
        cur = cur->next;
    }

    pthread_mutex_unlock(&g_lock);
    return 0;
}

void timer_shutdown(void) {
    // If never used, nothing to do
    // (pthread_once not called => thread not started)
    // But calling shutdown before any use is okay: just mark done.
    int need_join = 0;

    // Ensure init has happened if user wants shutdown semantics after use.
    // If user calls shutdown before any use, g_started will be 0.
    pthread_once(&g_once, timer_init_once);

    pthread_mutex_lock(&g_lock);

    if (g_shutdown_done) {
        pthread_mutex_unlock(&g_lock);
        return;
    }

    g_shutting_down = 1;

    // Cancel all pending timers (not-yet-fired)
    free_all_pending_tasks_locked();

    // Wake timer thread so it can exit
    pthread_cond_signal(&g_cond);

    need_join = g_started;
    pthread_mutex_unlock(&g_lock);

    if (need_join) {
        pthread_join(g_thread, NULL);
    }

    pthread_mutex_lock(&g_lock);
    g_shutdown_done = 1;
    pthread_mutex_unlock(&g_lock);

    // Optional: you could destroy cond/mutex here, but leaving them is fine for a library.
}
