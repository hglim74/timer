#include <stdio.h>
#include <unistd.h>
#include "timer.h"

static void hello(void *arg) {
    printf("fired: %s\n", (char*)arg);
}

int main(void) {
    timer_id_t a = timer_run_after_sec(1, hello, "1 sec");
    timer_id_t b = timer_run_after_sec(3, hello, "3 sec (will cancel)");

    timer_cancel(b);

    sleep(2);

    timer_shutdown();
    printf("shutdown done\n");
    return 0;
}
