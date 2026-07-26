/*
 * rb_test.c - user-space exerciser for /dev/ringbuf (Stage 2).
 *
 * Demonstrates the producer/consumer nature of the device:
 *   rb_test write "hello"     # push a string into the kernel ring buffer
 *   rb_test read  32          # pull up to 32 bytes back out
 *   rb_test demo              # fork a writer + reader to show blocking I/O
 *
 * Build:  cc -std=c11 -Wall -o rb_test rb_test.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>

#define DEV_PATH "/dev/ringbuf"

static int do_write(const char *msg)
{
    int fd = open(DEV_PATH, O_WRONLY);
    if (fd < 0) { perror("open(write)"); return 1; }
    ssize_t n = write(fd, msg, strlen(msg));
    if (n < 0) { perror("write"); close(fd); return 1; }
    printf("wrote %zd bytes: \"%s\"\n", n, msg);
    close(fd);
    return 0;
}

static int do_read(size_t max)
{
    int fd = open(DEV_PATH, O_RDONLY);
    if (fd < 0) { perror("open(read)"); return 1; }
    char *buf = malloc(max + 1);
    if (!buf) { close(fd); return 1; }
    ssize_t n = read(fd, buf, max);
    if (n < 0) { perror("read"); free(buf); close(fd); return 1; }
    buf[n] = '\0';
    printf("read %zd bytes: \"%s\"\n", n, buf);
    free(buf);
    close(fd);
    return 0;
}

/*
 * Fork a consumer that blocks on an empty buffer, then have the parent
 * produce after a short delay. This proves the wait-queue wakeup path works.
 */
static int do_demo(void)
{
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }

    if (pid == 0) {                     /* child: consumer */
        int fd = open(DEV_PATH, O_RDONLY);
        if (fd < 0) { perror("child open"); _exit(1); }
        char buf[64];
        printf("[consumer] blocking read()...\n");
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n >= 0) { buf[n] = '\0'; printf("[consumer] got: \"%s\"\n", buf); }
        close(fd);
        _exit(0);
    }

    /* parent: producer, writes after the child is surely blocked */
    sleep(1);
    int fd = open(DEV_PATH, O_WRONLY);
    if (fd < 0) { perror("parent open"); return 1; }
    const char *msg = "message-from-producer";
    printf("[producer] writing \"%s\"\n", msg);
    write(fd, msg, strlen(msg));
    close(fd);

    wait(NULL);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "write") == 0)
        return do_write(argv[2]);
    if (argc >= 3 && strcmp(argv[1], "read") == 0)
        return do_read((size_t)atoi(argv[2]));
    if (argc >= 2 && strcmp(argv[1], "demo") == 0)
        return do_demo();

    fprintf(stderr,
        "usage:\n"
        "  %s write <string>   push bytes into the ring buffer\n"
        "  %s read  <maxlen>   pull bytes out of the ring buffer\n"
        "  %s demo             fork a blocking reader + a writer\n",
        argv[0], argv[0], argv[0]);
    return 2;
}
