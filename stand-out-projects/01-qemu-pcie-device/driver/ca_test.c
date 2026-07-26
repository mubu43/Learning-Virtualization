/*
 * ca_test.c - user-space exerciser for /dev/crypto_accel (project #1).
 *
 * Wire format to the device: write [1 byte key][payload...]; then read back
 * the XOR-transformed payload. Because XOR with the same key is its own
 * inverse, encrypting twice returns the original — an easy correctness check.
 *
 *   ca_test "secret message"          # uses default key 0x5A
 *   ca_test "secret message" 0x42     # custom key
 *
 * Build:  cc -std=c11 -Wall -o ca_test ca_test.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#define DEV "/dev/crypto_accel"

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <text> [key]\n", argv[0]);
        return 2;
    }
    const char *msg = argv[1];
    unsigned key = (argc >= 3) ? strtoul(argv[2], NULL, 0) : 0x5A;
    size_t len = strlen(msg);

    int fd = open(DEV, O_RDWR);
    if (fd < 0) { perror("open " DEV); return 1; }

    /* Build [key][payload] and submit it. */
    unsigned char *req = malloc(len + 1);
    req[0] = (unsigned char)key;
    memcpy(req + 1, msg, len);
    if (write(fd, req, len + 1) < 0) { perror("write"); return 1; }

    /* Read the transformed bytes back. */
    unsigned char *out = malloc(len + 1);
    lseek(fd, 0, SEEK_SET);
    ssize_t n = read(fd, out, len);
    if (n < 0) { perror("read"); return 1; }

    printf("key      : 0x%02X\n", key);
    printf("input    : %s\n", msg);
    printf("encrypted: ");
    for (ssize_t i = 0; i < n; i++) printf("%02X ", out[i]);
    printf("\n");

    free(req); free(out); close(fd);
    return 0;
}
