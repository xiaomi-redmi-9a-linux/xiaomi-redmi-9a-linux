/*
 * modem-at.c — Lightweight AT command CLI for MediaTek GSM 07.10 MUX (/dev/radio/pttycmd1)
 *
 * Compile:
 *   gcc -O2 modem-at.c -o modem-at
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static int send_at(int fd, const char *cmd, int wait_ms) {
    char buf[1024];
    int len = snprintf(buf, sizeof(buf), "%s\r\n", cmd);
    if (write(fd, buf, (size_t)len) != len) {
        perror("write");
        return 1;
    }

    int elapsed = 0;
    while (elapsed < wait_ms) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = {0, 100000};
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r > 0 && FD_ISSET(fd, &rfds)) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                printf("%s", buf);
                if (strstr(buf, "\nOK") || strstr(buf, "OK\r") ||
                    strstr(buf, "ERROR") || strstr(buf, "+CME ERROR")) {
                    break;
                }
            }
        }
        elapsed += 100;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *dev = "/dev/radio/pttycmd1";
    const char *cmd = (argc > 1) ? argv[1] : "ATI";
    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        fprintf(stderr, "Usage: %s [AT_COMMAND] [DEVICE]\n", argv[0]);
        return 0;
    }
    if (argc > 2) dev = argv[2];

    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        perror(dev);
        return 1;
    }

    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        tcsetattr(fd, TCSANOW, &tio);
    }

    int rc = send_at(fd, cmd, 2000);
    close(fd);
    return rc;
}
