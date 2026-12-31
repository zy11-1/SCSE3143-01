/*
 * qnx_sil_demo.c
 * QNX SIL environmental-control prototype:
 * control process + actuator/watchdog threads, sensor child processes,
 * analytics child process, periodic timer heartbeats, and QNX IPC.
 */
#include <errno.h>
#include <process.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/trace.h>
#include <time.h>
#include <unistd.h>

#define CONTROL_NAME "ubiq_control"
#define SENSOR_CO2  1
#define SENSOR_PM25 2
#define TYPE_SENSOR 1
#define TYPE_ANALYTICS 2
#define TYPE_STOP 3
#define PRIO_ACTUATOR  30
#define PRIO_WATCHDOG  25
#define PRIO_CONTROL   20
#define PRIO_SENSOR    15
#define PRIO_ANALYTICS 10
#define WATCHDOG_PULSE 77
#define HEARTBEAT_PERIOD_MS 500
#define MISS_LIMIT 3

typedef struct {
    int type;
    int source;
    int sequence;
    int value;
    int heartbeat;
} report_t;

static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t actuator_cv = PTHREAD_COND_INITIALIZER;
static int last_heartbeat[3] = {0, 0, 0};
static int heartbeat_tick;
static int safe_state;
static int running = 1;

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* Text marker visible in the System Profiler event log. */
static void mark(const char *text)
{
    TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, _NTO_TRACE_USERFIRST, text);
}

static void set_priority(int prio)
{
    struct sched_param p = { .sched_priority = prio };
    int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
    if (e) fprintf(stderr, "set priority %d: %s\n", prio, strerror(e));
}

/* CLOCK_MONOTONIC periodic timer that delivers a pulse to its own channel. */
static int periodic_pulse(int prio, int *chid, int *coid, timer_t *timerid)
{
    struct sigevent ev;
    struct itimerspec its;

    *chid = ChannelCreate(0);
    if (*chid == -1) { perror("ChannelCreate"); return -1; }
    *coid = ConnectAttach(0, 0, *chid, _NTO_SIDE_CHANNEL, 0);
    if (*coid == -1) { perror("ConnectAttach"); return -1; }
    SIGEV_PULSE_INIT(&ev, *coid, prio, WATCHDOG_PULSE, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, timerid) == -1) {
        perror("timer_create"); return -1;
    }
    memset(&its, 0, sizeof its);
    its.it_value.tv_nsec = HEARTBEAT_PERIOD_MS * 1000000L;
    its.it_interval = its.it_value;
    if (timer_settime(*timerid, 0, &its, NULL) == -1) {
        perror("timer_settime"); return -1;
    }
    return 0;
}

static void set_safe_state(const char *reason)
{
    pthread_mutex_lock(&state_lock);
    if (!safe_state) {
        safe_state = 1;
        mark("SAFE_STATE_SIGNAL");
        printf("[SAFE STATE] fan=ON alarm=ON reason=%s\n", reason);
        pthread_cond_signal(&actuator_cv);
    }
    pthread_mutex_unlock(&state_lock);
}

static void *actuator_ctrl(void *arg)
{
    (void)arg;
    set_priority(PRIO_ACTUATOR);
    pthread_mutex_lock(&state_lock);
    while (!safe_state && running)
        pthread_cond_wait(&actuator_cv, &state_lock);
    if (safe_state) {
        mark("ACTUATOR_ON");
        printf("[ACTUATOR] ventilation enabled; unsafe sensor data rejected\n");
    }
    pthread_mutex_unlock(&state_lock);
    return NULL;
}

static void *watchdog(void *arg)
{
    (void)arg;
    set_priority(PRIO_WATCHDOG);
    int chid, coid;
    timer_t timerid;
    if (periodic_pulse(PRIO_WATCHDOG, &chid, &coid, &timerid) == -1) return NULL;

    while (running) {
        struct _pulse p;
        int rcvid = MsgReceive(chid, &p, sizeof p, NULL);
        if (rcvid != 0 || p.code != WATCHDOG_PULSE) continue;

        pthread_mutex_lock(&state_lock);
        heartbeat_tick++;
        int tick = heartbeat_tick;
        int co2_age = tick - last_heartbeat[SENSOR_CO2];
        int pm25_age = tick - last_heartbeat[SENSOR_PM25];
        pthread_mutex_unlock(&state_lock);

        if (co2_age >= MISS_LIMIT) {
            printf("[WATCHDOG] CO2 heartbeat missed %d periods; data=STALE\n", co2_age);
            set_safe_state("CO2 sensor stopped");
        }
        if (pm25_age >= MISS_LIMIT) {
            printf("[WATCHDOG] PM2.5 heartbeat missed %d periods; data=STALE\n", pm25_age);
            set_safe_state("PM2.5 sensor stopped");
        }
        if (tick >= 18) {
            printf("[WATCHDOG] demo complete; safe state remains active\n");
            break;
        }
    }

    timer_delete(timerid);
    ConnectDetach(coid);
    ChannelDestroy(chid);

    /* tell the controller to shut down cleanly */
    int srv = name_open(CONTROL_NAME, 0);
    if (srv != -1) {
        report_t stop = {TYPE_STOP, 0, 0, 0, 0};
        MsgSend(srv, &stop, sizeof stop, NULL, 0);
        name_close(srv);
    }
    return NULL;
}

static int sensor_process(const char *kind)
{
    int source = strcmp(kind, "co2") == 0 ? SENSOR_CO2 : SENSOR_PM25;
    int coid = name_open(CONTROL_NAME, 0);
    if (coid == -1) { perror("name_open sensor"); return EXIT_FAILURE; }

    set_priority(PRIO_SENSOR);
    int chid, tcoid;
    timer_t timerid;
    if (periodic_pulse(PRIO_SENSOR, &chid, &tcoid, &timerid) == -1) return EXIT_FAILURE;

    printf("[%s SENSOR] periodic timer started\n", kind);
    for (int i = 1; i <= 20; ++i) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) break;
        if (source == SENSOR_CO2 && i == 6) {
            printf("[%s SENSOR] simulated fault: stopped sending heartbeat\n", kind);
            break;
        }
        report_t msg = {TYPE_SENSOR, source, i, source == SENSOR_CO2 ? 680 + i : 35 + i, 1};
        if (MsgSend(coid, &msg, sizeof msg, NULL, 0) == -1) break;
    }
    timer_delete(timerid);
    ConnectDetach(tcoid);
    ChannelDestroy(chid);
    name_close(coid);
    return EXIT_SUCCESS;
}

static int analytics_process(void)
{
    int coid = name_open(CONTROL_NAME, 0);
    if (coid == -1) { perror("name_open analytics"); return EXIT_FAILURE; }
    set_priority(PRIO_ANALYTICS);
    printf("[ANALYTICS] lower-priority telemetry worker started\n");
    for (int i = 1; i <= 8; ++i) {
        report_t msg = {TYPE_ANALYTICS, 0, i, i * 10, 0};
        if (MsgSend(coid, &msg, sizeof msg, NULL, 0) == -1) break;
        usleep(700000);
    }
    name_close(coid);
    return EXIT_SUCCESS;
}

static int controller_process(const char *self)
{
    name_attach_t *attach = name_attach(NULL, CONTROL_NAME, 0);
    if (!attach) { perror("name_attach"); return EXIT_FAILURE; }

    set_priority(PRIO_CONTROL);
    pthread_t actuator, wd;
    pthread_create(&actuator, NULL, actuator_ctrl, NULL);
    pthread_create(&wd, NULL, watchdog, NULL);

    spawnl(P_NOWAIT, self, self, "sensor", "co2", NULL);
    spawnl(P_NOWAIT, self, self, "sensor", "pm25", NULL);
    spawnl(P_NOWAIT, self, self, "analytics", NULL);
    printf("[CONTROL] IPC server ready: %s\n", CONTROL_NAME);

    while (running) {
        union { report_t report; struct _pulse pulse; } in;
        int rcvid = MsgReceive(attach->chid, &in, sizeof in, NULL);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            break;
        }
        if (rcvid == 0) {
            if (in.pulse.code == _PULSE_CODE_DISCONNECT)
                ConnectDetach(in.pulse.scoid);
            continue;
        }
        report_t msg = in.report;
        if (msg.type == TYPE_STOP) {
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        if (msg.type == TYPE_SENSOR) {
            pthread_mutex_lock(&state_lock);
            last_heartbeat[msg.source] = heartbeat_tick;
            pthread_mutex_unlock(&state_lock);
            printf("[IPC] sensor=%s seq=%d value=%d heartbeat=OK\n",
                   msg.source == SENSOR_CO2 ? "CO2" : "PM2.5",
                   msg.sequence, msg.value);
        } else if (msg.type == TYPE_ANALYTICS) {
            printf("[IPC] analytics seq=%d value=%d\n", msg.sequence, msg.value);
        }
        MsgReply(rcvid, EOK, NULL, 0);
    }

    running = 0;
    pthread_cond_broadcast(&actuator_cv);
    pthread_join(wd, NULL);
    pthread_join(actuator, NULL);
    name_detach(attach, 0);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "sensor") == 0) return sensor_process(argv[2]);
    if (argc >= 2 && strcmp(argv[1], "analytics") == 0) return analytics_process();
    return controller_process(argv[0]);
}

