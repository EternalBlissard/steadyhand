// G0 network check: connect to host:port over TCP, send one line, print the reply line.
//   net_probe <ipv4> <port> <text>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: net_probe <ipv4> <port> <text>\n");
        return 2;
    }
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)atoi(argv[2]));
    if (inet_pton(AF_INET, argv[1], &addr.sin_addr) != 1) {
        fprintf(stderr, "net_probe: bad address %s\n", argv[1]);
        return 2;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) { perror("socket"); return 1; }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == -1) { perror("connect"); return 1; }

    char line[256];
    int n = snprintf(line, sizeof line, "%s\n", argv[3]);
    if (write(fd, line, (size_t)n) != n) { perror("write"); return 1; }

    char reply[256];
    ssize_t got = read(fd, reply, sizeof reply - 1);
    if (got <= 0) { fprintf(stderr, "net_probe: no reply\n"); return 1; }
    reply[got] = '\0';
    printf("guest got: %s", reply);
    close(fd);
    return 0;
}
