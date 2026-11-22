// G0 feasibility check: QNX message passing and a timer pulse in one small program.
//
//   hello_msg server   attach the name "steadyhand-hello", arm a 100 ms periodic timer
//                      that delivers a pulse to the channel, serve messages, and exit
//                      after the client says "quit"
//   hello_msg client   open the name, send three messages, print each reply, send "quit"
//
// The server prints the priority it runs at for each message. By default a receiving
// thread takes the sender's priority; the real supervisor must not rely on that.
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#define ATTACH_NAME "steadyhand-hello"
#define TIMER_PULSE_CODE (_PULSE_CODE_MINAVAIL + 0)

typedef struct {
    char text[64];
} hello_msg_t;

typedef union {
    struct _pulse pulse;
    hello_msg_t msg;
} receive_buf_t;

static void die(const char *what) {
    fprintf(stderr, "hello_msg: %s: %s\n", what, strerror(errno));
    exit(EXIT_FAILURE);
}

static int run_server(void) {
    name_attach_t *attach = name_attach(NULL, ATTACH_NAME, 0);
    if (attach == NULL) die("name_attach");

    // Timer -> pulse on our own channel.
    int coid = ConnectAttach(0, 0, attach->chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) die("ConnectAttach");
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TIMER_PULSE_CODE, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) die("timer_create");
    struct itimerspec its = {
        .it_value = {.tv_sec = 0, .tv_nsec = 100 * 1000 * 1000},
        .it_interval = {.tv_sec = 0, .tv_nsec = 100 * 1000 * 1000},
    };
    if (timer_settime(timer, 0, &its, NULL) == -1) die("timer_settime");

    printf("server: attached \"%s\", chid %d, timer 100 ms\n", ATTACH_NAME, attach->chid);
    fflush(stdout);

    unsigned ticks = 0, messages = 0;
    for (;;) {
        receive_buf_t buf;
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(attach->chid, &buf, sizeof buf, &info);
        if (rcvid == -1) die("MsgReceive");

        if (rcvid == 0) {  // pulse
            if (buf.pulse.code == TIMER_PULSE_CODE) {
                ++ticks;
            } else if (buf.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(buf.pulse.scoid);
            }
            continue;
        }

        // name_open() sends an _IO_CONNECT message first; it must be acknowledged.
        if (buf.pulse.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (buf.pulse.type > _IO_BASE && buf.pulse.type <= _IO_MAX) {
            MsgError(rcvid, ENOSYS);
            continue;
        }

        buf.msg.text[sizeof buf.msg.text - 1] = '\0';
        ++messages;
        struct sched_param sp;
        SchedGet(0, 0, &sp);
        printf("server: msg %u from pid %d \"%s\" (ticks so far %u, my priority now %d)\n",
               messages, (int)info.pid, buf.msg.text, ticks, sp.sched_curpriority);
        fflush(stdout);

        hello_msg_t reply;
        snprintf(reply.text, sizeof reply.text, "ack %u, ticks %u", messages, ticks);
        if (MsgReply(rcvid, EOK, &reply, sizeof reply) == -1) die("MsgReply");

        if (strcmp(buf.msg.text, "quit") == 0) break;
    }

    printf("server: done, %u messages, %u timer pulses\n", messages, ticks);
    timer_delete(timer);
    ConnectDetach(coid);
    name_detach(attach, 0);
    return ticks > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int run_client(void) {
    int coid = -1;
    for (int attempt = 0; attempt < 50 && coid == -1; ++attempt) {
        coid = name_open(ATTACH_NAME, 0);
        if (coid == -1) {
            struct timespec wait = {.tv_sec = 0, .tv_nsec = 100 * 1000 * 1000};
            nanosleep(&wait, NULL);
        }
    }
    if (coid == -1) die("name_open");

    const char *texts[] = {"hello 1", "hello 2", "hello 3", "quit"};
    for (unsigned i = 0; i < sizeof texts / sizeof texts[0]; ++i) {
        hello_msg_t msg = {0}, reply = {0};
        // First byte pair must not look like an _IO_* message type; plain text is fine
        // here because 'h' and 'q' are above _IO_MAX in the low 16 bits.
        strncpy(msg.text, texts[i], sizeof msg.text - 1);
        if (MsgSend(coid, &msg, sizeof msg, &reply, sizeof reply) == -1) die("MsgSend");
        reply.text[sizeof reply.text - 1] = '\0';
        printf("client: sent \"%s\", reply \"%s\"\n", texts[i], reply.text);
        struct timespec gap = {.tv_sec = 0, .tv_nsec = 250 * 1000 * 1000};
        nanosleep(&gap, NULL);
    }
    name_close(coid);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "server") == 0) return run_server();
    if (argc == 2 && strcmp(argv[1], "client") == 0) return run_client();
    fprintf(stderr, "usage: hello_msg server|client\n");
    return EXIT_FAILURE;
}
