/*
 * avmux.c -- ESP32-IPTV 音视频复用器 (v14, 2026-12-02)
 *
 * R200 新增（v14）：起播心跳。板端 NetTV 收到合法音频块会把 4 秒
 *   收流计时器重置（音视频块都算流存活）。而 ffmpeg 从拉上游 HLS 到
 *   吐出首帧要 4~6 秒（analyzeduration + 首段下载 + 编码器启动），
 *   板端 4 秒死线先到 -> 「收流超时」反复断连，永远起不来。
 *   现在起播阶段每 1000ms 发一帧合法静音 MP3（0x41，834 字节）续命，
 *   最长 12 秒；任一真实视频/音频帧发出后立即停发。心跳不进环形缓存、
 *   不改 last_data（上游断流判定/空闲退出语义不变）。
 *
 * 用法: avmux <video_fifo> <audio_fifo>
 *   stdin 不用；stdout 直接写 HTTP socket (由 socat EXEC 提供)。
 *
 * 输入: 两个 FIFO，分别是 ffmpeg 输出的 MJPEG 流和 MP3 流。
 * 输出: 带共同时间戳的 AA55 复用帧流：
 *   [AA][55][type][seq][len:4 BE][pts:4 BE][payload]
 *     type: 0x56 = video (MJPEG), 0x41 = audio (MP3)
 *     pts : 流内相对毫秒，从 1000 起，按真实墙钟 1:1 单调递增。
 *           回放缓存时同样只增不减，板端可安全用 (pts - 首包pts) 做时间轴。
 *
 * R191bj 修正（2026-12-01）：早期按包到达间隔累加并钳到 200ms，会把上游
 *   突发抖动系统性砍掉，实测 pts 只走真实时间的 ~95%，板端基准不重校准
 *   就会在约 12 秒后把所有帧判「迟到」全量丢弃（越播越卡 + 看门狗复位）。
 *   现改为直接取 CLOCK_MONOTONIC 墙钟差，pts 与真实时间严格 1:1。
 *
 * R191bk 修正（2026-12-01）：上游 404 的频道 ffmpeg 起不来，两个 FIFO
 *   永远无数据、缓存也空，avmux 停在 poll 里既不写 socket（发现不了客户端
 *   断开）也不退出，整条链路变僵尸进程（实测软路由堆了 25 个 avmux）。
 *   现加 30 秒「无输入且无缓存可回放」空闲退出；回放时写 socket 失败立即
 *   退出，不再 return 后空转。
 *
 * R191bn 修正（2026-12-01，v13.5）：ffmpeg 的 libmp3lame 在流开头先写
 *   44 字节 ID3v2 标签（"ID3\x04..."），它不是 MP3 音频帧。旧版把它当成
 *   音频块打 pts 发给板端，板端喂进 MP3 解码器后报 invalid Huffman code
 *   words / overran end of bitstream，表现就是换台/起播瞬间「卡一下、破音」。
 *   现在音频 FIFO 读到 ID3 开头的块直接丢弃：不 emit、不进缓存。
 *   视频分支、pts 墙钟、缓存回放、空闲退出一律不动。
 *
 * R191bc / R191bd 新增：
 *   - 环形缓存：每个发出的包同时存进内存环（或 mmap 文件），保留最近 CACHE_SEC 秒。
 *   - 断源回放：两个 FIFO 连续 SRC_TIMEOUT_MS 无数据（上游断网），按原 pts 节奏
 *     把缓存内容循环回放给板端，直到 ffmpeg 恢复输出。
 *   - 回放时把 pts 重写为连续递增，避免板端 pts 时间轴回退把回放帧全判「迟到」丢掉。
 *
 * 环境变量（由 iptv-http.sh 传入）：
 *   AVMUX_CACHE_SEC       默认 60，0=关闭，上限 120
 *   AVMUX_CACHE_MB        默认 24（实测 125KB/s，2 分钟约 15MB）
 *   AVMUX_CACHE_FILE      非空则把缓存 mmap 到该文件（可放 U 盘）；空=内存环
 *   AVMUX_SRC_TIMEOUT_MS  默认 1500，判定上游断流的静默时长
 *
 * 编译: gcc -O2 -static -o avmux avmux.c
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAGIC0      0xAA
#define MAGIC1      0x55
#define TYPE_VIDEO  0x56
#define TYPE_AUDIO  0x41
#define HDR_LEN     12
#define CHUNK       16384
#define MAX_REC     20000
#define PTS_ORIGIN    1000
#define IDLE_EXIT_MS 30000   /* 上游无数据且缓存空：客户端多半已断开，退出防僵尸 */

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static void put_be32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* 循环写满，避免短写导致帧截断 */
static int write_all(int fd, const unsigned char *buf, size_t len) {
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

/* ---------------------------------------------------------------------------
 * 流内时间轴：从 PTS_ORIGIN 起，直接取真实墙钟（CLOCK_MONOTONIC）差值，
 * 与真实时间严格 1:1。R191bj 之前按包到达间隔累加并钳到 200ms，上游突发
 * 抖动被系统性砍掉（实测 pts 只走墙钟 ~95%），板端基准不重校准就会把
 * 所有帧判「迟到」全量丢弃。回放缓存按原节奏 sleep 后同样取墙钟，
 * pts 仍单调连续，板端时间轴不会被打破。
 * ------------------------------------------------------------------------- */
static int64_t  av_start_ms = 0;

static uint32_t next_pts(void) {
    int64_t n = now_ms();
    if (!av_start_ms) av_start_ms = n;
    return (uint32_t)(PTS_ORIGIN + (n - av_start_ms));
}

/* ---------------- R200 起播心跳（v14） ----------------
 * 静音 MP3：MPEG-1 Layer III 128kbps 44.1kHz 立体声，每帧 417 字节，
 * 两帧共 834 字节（板端音频块合法范围 16..8192）。用 ffmpeg anullsrc
 * 生成后剥离 ID3v2 标签得到，解码输出为纯静音。 */
#define HB_INTERVAL_MS  1000   /* 心跳间隔 */
#define HB_WINDOW_MS    12000  /* 起播最长心跳窗口，过后停发让板端判无信号 */
#define HB_LEN          834
static const unsigned char silence_mp3[HB_LEN] = {
    0xFF, 0xFB, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x6E, 0x66, 0x6F, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x28,
    0x00, 0x00, 0x42, 0xEF, 0x00, 0x0C, 0x0C, 0x12, 0x12, 0x18, 0x18, 0x18, 0x1F, 0x1F, 0x25, 0x25,
    0x25, 0x2B, 0x2B, 0x31, 0x31, 0x31, 0x38, 0x38, 0x3E, 0x3E, 0x3E, 0x44, 0x44, 0x4A, 0x4A, 0x4A,
    0x51, 0x51, 0x57, 0x57, 0x57, 0x5D, 0x5D, 0x63, 0x63, 0x63, 0x6A, 0x6A, 0x70, 0x70, 0x70, 0x76,
    0x76, 0x7C, 0x7C, 0x7C, 0x83, 0x83, 0x89, 0x89, 0x89, 0x8F, 0x8F, 0x95, 0x95, 0x95, 0x9C, 0x9C,
    0xA2, 0xA2, 0xA2, 0xA8, 0xA8, 0xAE, 0xAE, 0xAE, 0xB5, 0xB5, 0xBB, 0xBB, 0xBB, 0xC1, 0xC1, 0xC7,
    0xC7, 0xC7, 0xCE, 0xCE, 0xD4, 0xD4, 0xD4, 0xDA, 0xDA, 0xE0, 0xE0, 0xE0, 0xE7, 0xE7, 0xED, 0xED,
    0xED, 0xF3, 0xF3, 0xF9, 0xF9, 0xF9, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x4C, 0x61, 0x76, 0x63,
    0x36, 0x31, 0x2E, 0x33, 0x2E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x24, 0x05, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x42, 0xEF, 0xC1, 0xFD, 0x04, 0x8A,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xFF, 0xFB, 0x90, 0x64, 0x00, 0x0F, 0xF0, 0x00, 0x00, 0x69, 0x00, 0x00, 0x00, 0x08, 0x00,
    0x00, 0x0D, 0x20, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0xA4, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00,
    0x34, 0x80, 0x00, 0x00, 0x04, 0x4C, 0x41, 0x4D, 0x45, 0x33, 0x2E, 0x31, 0x30, 0x30, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x4C, 0x41, 0x4D, 0x45, 0x33, 0x2E, 0x31, 0x30, 0x30, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55,
};

/* 心跳帧直接写 socket，不进环形缓存（缓存里全是静音没有意义） */
static int emit_heartbeat(int out, unsigned char *seq) {
    unsigned char hdr[HDR_LEN];
    hdr[0] = MAGIC0;
    hdr[1] = MAGIC1;
    hdr[2] = TYPE_AUDIO;
    hdr[3] = (*seq)++;
    put_be32(hdr + 4, (uint32_t)HB_LEN);
    put_be32(hdr + 8, next_pts());
    if (write_all(out, hdr, HDR_LEN) < 0) return -1;
    if (write_all(out, silence_mp3, HB_LEN) < 0) return -1;
    return 0;
}


/* ---------------------------------------------------------------------------
 * 环形缓存：保存完整包（12 字节头 + payload），索引里记 pts 供回放定时。
 * ------------------------------------------------------------------------- */
struct Rec { uint32_t off; uint32_t len; uint32_t pts; };
static struct Rec recs[MAX_REC];
static int      rhead = 0, rtail = 0, rcount = 0;
static unsigned char *cache = NULL;
static size_t   cache_cap = 0, wr_off = 0;
static int      cache_fd = -1;
static uint32_t cache_sec = 60;
static uint32_t src_timeout_ms = 1500;

static void cache_init(void) {
    const char *s = getenv("AVMUX_CACHE_SEC");
    if (s) { int v = atoi(s); if (v < 0) v = 0; if (v > 120) v = 120; cache_sec = (uint32_t)v; }
    s = getenv("AVMUX_SRC_TIMEOUT_MS");
    if (s) { int v = atoi(s); if (v < 200) v = 200; if (v > 10000) v = 10000; src_timeout_ms = (uint32_t)v; }
    if (!cache_sec) return;

    size_t mb = 24;
    s = getenv("AVMUX_CACHE_MB");
    if (s) { int v = atoi(s); if (v < 4) v = 4; if (v > 256) v = 256; mb = (size_t)v; }
    cache_cap = mb * 1024UL * 1024UL;

    /* 可选落盘：填了 AVMUX_CACHE_FILE 就用 mmap（U 盘/硬盘），否则用内存环 */
    const char *path = getenv("AVMUX_CACHE_FILE");
    if (path && *path) {
        cache_fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (cache_fd >= 0 && ftruncate(cache_fd, (off_t)cache_cap) == 0) {
            void *m = mmap(NULL, cache_cap, PROT_READ | PROT_WRITE, MAP_SHARED, cache_fd, 0);
            if (m != MAP_FAILED) cache = (unsigned char *)m;
        }
    }
    if (!cache) {
        cache = (unsigned char *)malloc(cache_cap);
        if (!cache) { cache_cap = 0; cache_sec = 0; return; }
    }
    fprintf(stderr, "avmux: 缓存 %u 秒 / %zu MB / %s\n",
            cache_sec, cache_cap / (1024 * 1024),
            (cache_fd >= 0) ? "文件" : "内存");
}

/* 只保留最近 cache_sec 秒的记录 */
static void cache_expire(uint32_t pts) {
    uint32_t win = cache_sec * 1000;
    uint32_t cutoff = (pts > win) ? pts - win : 0;
    while (rcount > 0 && recs[rtail].pts < cutoff) {
        rtail = (rtail + 1) % MAX_REC;
        rcount--;
    }
}

static void cache_store(const unsigned char *hdr, const unsigned char *payload,
                        size_t len, uint32_t pts) {
    if (!cache || !cache_cap) return;
    size_t total = HDR_LEN + len;
    if (total > cache_cap) return;
    cache_expire(pts);
    /* 写指针回卷时清索引（24MB / 125KB/s ≈ 192 秒才发生一次，远大于 120 秒上限） */
    if (wr_off + total > cache_cap) {
        wr_off = 0;
        rhead = rtail = rcount = 0;
    }
    memcpy(cache + wr_off, hdr, HDR_LEN);
    if (len) memcpy(cache + wr_off + HDR_LEN, payload, len);
    if (rcount == MAX_REC) { rtail = (rtail + 1) % MAX_REC; rcount--; }
    struct Rec *r = &recs[rhead];
    r->off = (uint32_t)wr_off;
    r->len = (uint32_t)total;
    r->pts = pts;
    rhead = (rhead + 1) % MAX_REC;
    rcount++;
    wr_off += total;
}

static int emit(int out, unsigned char type, unsigned char *seq,
                const unsigned char *data, size_t len, uint32_t pts) {
    unsigned char hdr[HDR_LEN];
    hdr[0] = MAGIC0;
    hdr[1] = MAGIC1;
    hdr[2] = type;
    hdr[3] = (*seq)++;
    put_be32(hdr + 4, (uint32_t)len);
    put_be32(hdr + 8, pts);
    cache_store(hdr, data, len, pts);
    if (write_all(out, hdr, HDR_LEN) < 0) return -1;
    if (len && write_all(out, data, len) < 0) return -1;
    return 0;
}

/* 上游断流：按缓存包的原 pts 间隔循环回放，pts 取当前墙钟（R191bj）。
 * 期间持续 poll 两个 FIFO，一旦 ffmpeg 恢复输出立刻退出回放续播。 */
static void replay(int out, struct pollfd *fds) {
    if (!rcount) return;
    int idx = rtail;
    uint32_t prev = 0, d = 0;
    int first = 1;
    for (;;) {
        int r = poll(fds, 2, 0);
        if (r > 0 && ((fds[0].revents & (POLLIN | POLLHUP)) ||
                      (fds[1].revents & (POLLIN | POLLHUP)))) break;
        if (!rcount) break;
        struct Rec *rec = &recs[idx];
        d = 0;
        if (!first) {
            d = rec->pts - prev;          /* 原包之间的真实时间间隔 */
            if (d > 1000) d = 1000;       /* 断源前偶发大间隔，单次最多睡 1 秒 */
        }
        if (d) poll(NULL, 0, (int)d);     /* 按原节奏回放 */
        uint32_t p = next_pts();          /* 墙钟：回放期间时间照走，pts 连续 */
        unsigned char hdr[HDR_LEN];
        memcpy(hdr, cache + rec->off, HDR_LEN);
        put_be32(hdr + 8, p);            /* 关键：重写 pts，避免板端判迟到 */
        if (write_all(out, hdr, HDR_LEN) < 0) _exit(0);
        if (rec->len > HDR_LEN &&
            write_all(out, cache + rec->off + HDR_LEN, rec->len - HDR_LEN) < 0) _exit(0);
        prev = rec->pts;
        first = 0;
        idx = (idx + 1) % MAX_REC;
        if (idx == rhead) { idx = rtail; first = 1; }   /* 一圈放完，循环回放 */
    }
}

int main(int argc, char **argv) {
    int vfd, afd;
    struct pollfd fds[2];
    unsigned char vseq = 0, aseq = 0;
    unsigned char vbuf[CHUNK], abuf[CHUNK];

    if (argc != 3) {
        fprintf(stderr, "usage: %s <video_fifo> <audio_fifo>\n", argv[0]);
        return 2;
    }
    /* R200v2: O_NONBLOCK 打开。阻塞式 open 会卡到 ffmpeg 打开写端（即真实
     * 数据就绪时刻），心跳循环根本没机会跑——首包实测 4.5s 无心跳就是它。
     * 非阻塞后 avmux 立即进主循环，起播心跳得以在等待期发出。 */
    vfd = open(argv[1], O_RDONLY | O_NONBLOCK);
    if (vfd < 0) { perror("open video fifo"); return 2; }
    afd = open(argv[2], O_RDONLY | O_NONBLOCK);
    if (afd < 0) { perror("open audio fifo"); close(vfd); return 2; }

    signal(SIGPIPE, SIG_IGN);
    cache_init();

    fds[0].fd = vfd; fds[0].events = POLLIN;
    fds[1].fd = afd; fds[1].events = POLLIN;

    int64_t last_data = now_ms();
    /* R200 起播心跳状态 */
    int     real_data   = 0;              /* 已发出任一真实视频/音频帧 */
    int64_t hb_last     = now_ms();       /* 上次心跳时间 */
    int64_t hb_deadline = now_ms() + HB_WINDOW_MS;
    for (;;) {
        int r = poll(fds, 2, 100);        /* 100ms 便于及时判定上游断流 */
        if (r < 0) {
            if (errno == EINTR) continue;
            _exit(0);
        }
        int64_t now = now_ms();
        /* R200 起播心跳：真实数据到来前按间隔发静音音频帧续命。
         * 不更新 last_data——上游真死了照常走回放/空闲退出，
         * 窗口过后停发，板端 4 秒后判无信号，用户可换台。
         * R200v2: 心跳按时间判定、每轮都查（原来只在 poll 空转分支，
         * 而非阻塞打开后 ffmpeg 未起时 POLLHUP 会让 poll 立刻返回，
         * 空转分支根本进不去）。 */
        if (!real_data && now < hb_deadline &&
            (now - hb_last) >= HB_INTERVAL_MS) {
            hb_last = now;
            if (emit_heartbeat(STDOUT_FILENO, &aseq) < 0) _exit(0);
        }
        /* 上游断流回放 / 空闲退出：按时间判定，每轮都查 */
        if (cache_sec && rcount &&
            (now - last_data) > (int64_t)src_timeout_ms) {
            replay(STDOUT_FILENO, fds);
            last_data = now_ms();
        } else if ((now - last_data) > (int64_t)IDLE_EXIT_MS) {
            /* R191bk: 上游 0 数据 + 无缓存可回放 -> 客户端多半已断开 */
            _exit(0);
        }
        /* R200v2: 只在有数据（POLLIN）时读。写端关闭后的 EOF 也是 POLLIN，
         * read 会返回 0 正常退出；单纯的 POLLHUP = 写端还没打开（ffmpeg
         * 尚未就绪），不能当 EOF 处理。 */
        if (fds[0].revents & POLLIN) {
            ssize_t n = read(vfd, vbuf, sizeof(vbuf));
            if (n > 0) {
                last_data = now_ms();
                uint32_t p = next_pts();
                if (emit(STDOUT_FILENO, TYPE_VIDEO, &vseq, vbuf, (size_t)n, p) < 0) _exit(0);
                real_data = 1;   /* R200: 真实流已到，停发心跳 */
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                _exit(0);
            }
        }
        if (fds[1].revents & POLLIN) {
            ssize_t n = read(afd, abuf, sizeof(abuf));
            if (n > 0) {
                last_data = now_ms();
                /* R191bn (v13.5): mp3 muxer 起播先写 ID3v2 标签，不是 MP3 帧。
                 * 按 syncsafe size 算出标签长度并跳过，别喂给板端解码器造成
                 * 起播破音；若同一 read 块里标签后面还跟着真实音频，只把后半
                 * 段发出去，不丢数据。仍记 last_data，避免把「刚连上有数据」
                 * 误判成上游静默。 */
                if (n >= 10 && abuf[0] == 'I' && abuf[1] == 'D' && abuf[2] == '3') {
                    uint32_t sz = ((uint32_t)(abuf[6] & 0x7f) << 21) |
                                  ((uint32_t)(abuf[7] & 0x7f) << 14) |
                                  ((uint32_t)(abuf[8] & 0x7f) <<  7) |
                                   (uint32_t)(abuf[9] & 0x7f);
                    size_t tag = 10 + (size_t)sz + ((abuf[5] & 0x10) ? 10 : 0);
                    if (tag < (size_t)n) {
                        uint32_t p = next_pts();
                        if (emit(STDOUT_FILENO, TYPE_AUDIO, &aseq,
                                 abuf + tag, (size_t)n - tag, p) < 0) _exit(0);
                        real_data = 1;   /* R200: 真实流已到，停发心跳 */
                    }
                    /* tag >= n: 整块都是 ID3 标签，丢弃 */
                } else {
                    uint32_t p = next_pts();
                    if (emit(STDOUT_FILENO, TYPE_AUDIO, &aseq, abuf, (size_t)n, p) < 0) _exit(0);
                    real_data = 1;   /* R200: 真实流已到，停发心跳 */
                }
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                _exit(0);
            }
        }
        /* R200v2: 写端未打开（只有 POLLHUP 没有 POLLIN）时 poll 会立刻返回，
         * 补 100ms 睡眠避免空转吃满 CPU；心跳/空闲退出在下一轮照常判定 */
        if (!(fds[0].revents & POLLIN) && !(fds[1].revents & POLLIN) &&
            ((fds[0].revents & POLLHUP) || (fds[1].revents & POLLHUP)))
            poll(NULL, 0, 100);
    }
    return 0;
}
