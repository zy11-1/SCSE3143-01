#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>

static pthread_mutex_t lock;

static double ms(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void one_cpu(void)
{
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)1);
}

static void work(double d)
{
    double s = ms(CLOCK_THREAD_CPUTIME_ID);
    while (ms(CLOCK_THREAD_CPUTIME_ID) - s < d) {
        /* busy work: consume approximately d ms of CPU time */
    }
}

static void *low(void *a)
{
    (void)a;
    one_cpu();
    pthread_mutex_lock(&lock);
    work(50);
    pthread_mutex_unlock(&lock);
    return NULL;
}

static void *high(void *a)
{
    (void)a;
    one_cpu();
    double s = ms(CLOCK_MONOTONIC);
    pthread_mutex_lock(&lock);
    double w = ms(CLOCK_MONOTONIC) - s;
    pthread_mutex_unlock(&lock);
    printf("Actuator waited %.1f ms (limit 100 ms): %s\n",
           w, w <= 100 ? "MET" : "MISSED");
    return NULL;
}

static void *medium(void *a)
{
    (void)a;
    one_cpu();
    work(300);
    return NULL;
}

static int start(pthread_t *t, void *(*f)(void *), int prio)
{
    pthread_attr_t a;
    struct sched_param p = { .sched_priority = prio };
    int e;

    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &p);
    e = pthread_create(t, &a, f, NULL);
    pthread_attr_destroy(&a);

    if (e) {
        printf("create failed: %s\n", strerror(e));
    }
    return e;
}

int main(void)
{
    one_cpu();
    pthread_setschedprio(pthread_self(), 50);

    for (int fix = 0; fix <= 1; fix++) {
        pthread_t l, h, med;
        pthread_mutexattr_t a;

        pthread_mutexattr_init(&a);
        pthread_mutexattr_setprotocol(&a,
            fix ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE);/////////////
        pthread_mutex_init(&lock, &a);
        pthread_mutexattr_destroy(&a);

        printf("\n%s\n", fix ?
               "RESOLUTION (priority inheritance)" :
               "BASELINE (no inheritance)");

        start(&l, low, 10);////
        usleep(10000);
        start(&h, high, 30);////
        start(&med, medium, 20);/////

        pthread_join(h, NULL);
        pthread_join(med, NULL);
        pthread_join(l, NULL);
        pthread_mutex_destroy(&lock);
    }
    return 0;
}
