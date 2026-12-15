/*
 * avmux - ATS-Mini network TV A/V multiplexer
 *
 * Reads a raw MJPEG stream (concatenated SOI..EOI JPEG frames) from argv[1]
 * and a raw MP3 stream from argv[2], and writes one multiplexed stream to
 * stdout for a single TCP connection.
 *
 * Wire format (big-endian), repeated per frame:
 *   offset 0  : magic 0xAA 0x55
 *   offset 2  : type  0x56 = 'V' video JPEG, 0x41 = 'A' audio MP3
 *   offset 3  : seq   (wraps at 256, informational)
 *   offset 4  : len   4 bytes, payload length
 *   offset 8  : pts   4 bytes, milliseconds since stream start
 *   offset 12 : payload (len bytes)
 *
 * Video frames are cut at FFD8(SOI) .. FFD9(EOI) boundaries.
 * Audio is emitted in fixed-size chunks (default 4096 bytes).
 *
 * Build (on x86_64 host, static so it runs on musl OpenWrt):
 *   gcc -O2 -static -o avmux avmux.c
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <signal.h>

#define HDR_LEN      12
#define VID_CAP      (256 * 1024)
#define AUD_CHUNK    4096

static const uint8_t MAGIC0 = 0xAA;
static const uint8_t MAGIC1 = 0x55;
static const uint8_t TYPE_V = 0x56;
static const uint8_t TYPE_A = 0x41;

static int64_t t0_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static void emit(int fd, uint8_t type, uint8_t seq, const uint8_t *payload,
                 size_t len, uint32_t pts) {
    uint8_t hdr[HDR_LEN];
    hdr[0] = MAGIC0;
    hdr[1] = MAGIC1;
    hdr[2] = type;
    hdr[3] = seq;
    put_be32(hdr + 4, (uint32_t)len);
    put_be32(hdr + 8, pts);
    if (write_all(fd, hdr, HDR_LEN) != 0) _exit(0);   // socket closed -> let script clean up
    if (write_all(fd, payload, len) != 0) _exit(0);
}

/* video state machine: 0 = wait SOI, 1 = in frame */
static int   vstate   = 0;
static int   vlen     = 0;
static int   vseq     = 0;
static int   aseg      = 0;
static int   alen      = 0;
static int   aseq      = 0;
static int64_t start   = 0;
static uint8_t *vbuf   = NULL;
static uint8_t *abuf   = NULL;

static uint32_t now_pts(void) {
    int64_t d = t0_ms() - start;
    if (d < 0) d = 0;
    if (d > 0xFFFFFFFFLL) d = 0xFFFFFFFFLL;
    return (uint32_t)d;
}

static void feed_video(const uint8_t *d, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = d[i];
        if (vstate == 0) {
            /* wait for FFD8 */
            if (vlen == 0) {
                if (c == 0xFF) vbuf[vlen++] = c;
            } else {
                vbuf[vlen++] = c;
                if (c == 0xD8) {
                    vstate = 1;
                } else {
                    vlen = 0; /* false start */
                }
            }
        } else {
            if (vlen < VID_CAP) vbuf[vlen++] = c;
            if (vlen >= 2 && vbuf[vlen - 2] == 0xFF && vbuf[vlen - 1] == 0xD9) {
                /* complete JPEG frame */
                emit(STDOUT_FILENO, TYPE_V, (uint8_t)vseq++, vbuf, (size_t)vlen, now_pts());
                vlen = 0;
                vstate = 0;
            } else if (vlen >= VID_CAP) {
                /* overflow: drop and resync */
                vlen = 0;
                vstate = 0;
            }
        }
    }
}

static void feed_audio(const uint8_t *d, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        abuf[alen++] = d[i];
        if (alen >= AUD_CHUNK) {
            emit(STDOUT_FILENO, TYPE_A, (uint8_t)aseq++, abuf, (size_t)alen, now_pts());
            alen = 0;
        }
    }
}

int main(int argc, char **argv) {
    int vfd, afd;
    struct pollfd fds[2];
    uint8_t vb[8192], ab[8192];

    if (argc < 3) {
        fprintf(stderr, "usage: %s <mjpeg-fifo> <mp3-fifo>\n", argv[0]);
        return 2;
    }

    /* O_RDWR avoids blocking when the writer has not opened the FIFO yet. */
    vfd = open(argv[1], O_RDWR | O_NONBLOCK);
    afd = open(argv[2], O_RDWR | O_NONBLOCK);
    if (vfd < 0 || afd < 0) {
        perror("open fifo");
        return 3;
    }

    vbuf = (uint8_t *)malloc(VID_CAP);
    abuf = (uint8_t *)malloc(AUD_CHUNK);
    if (!vbuf || !abuf) {
        fprintf(stderr, "malloc failed\n");
        return 4;
    }

    start = t0_ms();
    signal(SIGPIPE, SIG_IGN);

    fds[0].fd = vfd; fds[0].events = POLLIN;
    fds[1].fd = afd; fds[1].events = POLLIN;

    for (;;) {
        int r = poll(fds, 2, 1000);
        if (r < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 5;
        }
        if (fds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(vfd, vb, sizeof(vb));
            if (n > 0) feed_video(vb, (size_t)n);
        }
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(afd, ab, sizeof(ab));
            if (n > 0) feed_audio(ab, (size_t)n);
        }
    }
    return 0;
}
