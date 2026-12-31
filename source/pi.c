#include <stdio.h>
#include <pthread.h>
#include <unistd.h>

static int alerts, use_lock;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

static void *sensor(void *arg) {   /* CO2 and PM2.5 sensors */
    (void)arg;
    for (int i = 0; i < 100; i++) {
        if (use_lock) pthread_mutex_lock(&m);
        int old = alerts;          /* read shared counter */
        usleep(1000);              /* other thread can run here */
        alerts = old + 1;          /* write it back */
        if (use_lock) pthread_mutex_unlock(&m);
    }
    return NULL;
}

int main(void) {
    for (use_lock = 0; use_lock <= 1; use_lock++) {
        pthread_t co2, pm25;
        alerts = 0;
        pthread_create(&co2, NULL, sensor, NULL);
        pthread_create(&pm25, NULL, sensor, NULL);
        pthread_join(co2, NULL);
        pthread_join(pm25, NULL);
        printf("%s: expected 200 alerts, got %d\n",
               use_lock ? "RESOLUTION (mutex)" : "BASELINE (no lock)", alerts);
    }
    return 0;
}
