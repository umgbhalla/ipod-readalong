#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

static pthread_t worker, ui;
static atomic_int detached, task_returned;
static int fail_spawn;
static void sleep_us(uint32_t us)
{
    struct timespec delay = {0, us * 1000};
    nanosleep(&delay, NULL);
}
static void *(*job)(void *);
static void *dispatch(void *arg)
{
    job(arg);
    atomic_store(&task_returned, 1);
    return NULL;
}
static int spawn(void *(*entry)(void *))
{
    if (fail_spawn) return 0;
    job = entry;
    assert(!pthread_create(&worker, NULL, dispatch, NULL));
    thread = 1;
    return 1;
}
static int returned(void)
{
    if (!atomic_load(&task_returned)) return 0;
    assert(!pthread_join(worker, NULL));
    assert(!atomic_exchange(&detached, 1));
    return 1;
}
