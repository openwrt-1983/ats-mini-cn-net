
// ============================================================
// 修改前必读 —— ats-mini/实施规划.md（实时台账）
// ============================================================
// 每次打开本源码先读实施规划.md 的规则清单 + 待确认清单 + 交接页。
// 硬规则：①一次只改一条，先登记 R 号再动手；②默认只编/只发 16M，
// 8M 不复制桌面、不复制归档；③默认增量编译，clean 才全量；
// ④桌面旧固件用 rm -f 永久删除，不进回收站；⑤已否决方案不得重做；
// ⑥音频播放一律跳过封面/元数据（udta/meta/ilst/chpl），不解析不缓存，
//   只要 ASC+mdat+stsz 齐全就回跳 mdat 播音频；跳的是封面那段数据，不是跳
//   过整个节目；只有明确说"要封面"才解析（实施规划规则 29 / R213）。
// ⑦编译归档/复制桌面后不自动上传 GitHub Release，只有阿龙明确说"上传"
//   才传最新能用的一版（实施规划规则 30）。
// ============================================================

/*****************************************************************************************************************************************************
    audio.cpp

    Created on: 28.10.2018                                                                                                  */
char audioI2SVers[] = "\
    Version 4.0.1f                                                                                                                         ";
/*  Updated on: Nov 13, 2026

    Author: Wolle (schreibfaul1)
    Audio library for ESP32, ESP32-S3 or ESP32-P4
    Arduino Vers. V3 is mandatory
    PSRAM is mandatory
    external DAC is mandatory

*****************************************************************************************************************************************************/

#include "Audio.h"
#include <esp_heap_caps.h>   // R220：b64 临时缓冲改 PSRAM

// R377(b401) 库内部自动重连续播信号（定义于此，extern 于 Audio.h）
// volatile：Audio 任务写、NetRadio 主任务读，跨任务防编译器缓存优化
volatile uint32_t g_autoReconnectByte = 0;
volatile uint8_t  g_autoReconnectSrc  = 0;
volatile uint32_t g_autoReconnectMs   = 0;
// R450: 记忆播放前置注入位置——用户重新点播上次听过的文件时，NetRadio 在连接前
// 把「上次位置回退 10 秒」的字节数放这里，connecttohost(URL) / connecttoFS(Samba)
// 在 setDefaults() 之后装进 m_resumeFilePos，走 newInBuffStart 可靠跳转。
// 与断流续播 g_autoReconnectByte 分开，两条路径互不干扰。0 = 无记忆位置。
volatile uint32_t g_memSeekPos = 0;
#include "aac_decoder/aac_decoder.h"
#include "flac_decoder/flac_decoder.h"
#include "mp3_decoder/mp3_decoder.h"
#include "opus_decoder/opus_decoder.h"
#include "psram_unique_ptr.hpp"
#include "vorbis_decoder/vorbis_decoder.h"
#include "wav_decoder/wav_decoder.h"

// constants
constexpr size_t m_frameSizeWav = 4096;
constexpr size_t m_frameSizeMP3 = 18000;         //  more than one icy-metaint
// R191af: 网络电视外部喂数据流专用解码门槛。普通 MP3 用 18000 字节(约1.1s @128kbps)
// 抗网络抖动，但网络电视是「收到 JPEG 立即画、音频却要攒 18000 字节才出声」——
// 结果视频比音频快约 1 秒。外部流是局域网 avmux 单连接、码率恒定、无抖动，
// 用 2048 字节(约0.13s)即可：视频 ~40ms vs 音频 ~130ms，差距落进人眼可容忍的
// ±125ms 内。只覆盖外部流，不影响网络电台/播客的 18000 全局值。
constexpr size_t m_frameSizeMP3External = 2048;
constexpr size_t m_frameSizeAAC = 18000;         //  more than one icy-metaint
constexpr size_t m_frameSizeFLAC = UINT16_MAX;   // max ogg size
constexpr size_t m_frameSizeOPUS = UINT16_MAX;   // max ogg size
constexpr size_t m_frameSizeVORBIS = UINT16_MAX; // OGG length is normally 4080 bytes, but can be reach 64KB in the metadata block
constexpr size_t m_outbuffSize = 4608 * 2;
constexpr size_t m_resamplesBuffSize = m_outbuffSize * 8; // SRmin: 6KHz -> SRmax: 48K

constexpr size_t AUDIO_STACK_SIZE = 6144;   // SBR (HE-AAC) needs a deeper stack

// static allocations for Audio task
StaticTask_t __attribute__((unused)) xAudioTaskBuffer;
StackType_t __attribute__((unused))  xAudioStack[AUDIO_STACK_SIZE];
//-------------------------------------------------------------------------------------------------------------------
// weak default implementation - can be overridden by user
// ===== R720/R721 卡碟（瞬时断流）探针 =====
// 目标：抓"播着播着抖一下/哑一下/像卡碟"的现场。三层同时取证，定位断在哪一层：
//   A 喂流层 R720GAP/R720LOW : playChunk 两次喂流间隔 + SamplesBuff 环形缓冲水位见底
//                              （网络/分片供不上、主循环/音频任务被阻塞）
//   B DMA层  R720DMA         : m_dmaFreeDesc 余量 / i2s 写入超时 / 部分写（DMA 区被读空）
//   C 信号层 R720PRE/POST + R720SILENT : 逐批全零(静音)与连续静音批，2秒汇总 + 静音当场打印
// 原则：只读统计、零 malloc、单 audioTask 访问无需锁；异常即时打印带 1 秒限频，
//       不刷屏、不改任何送 DAC 数据、不碰连接/解码器/IIR/Gain 逻辑本身。
// 说明：旧版只有 2 秒平均（rms/hf/z），会把瞬时卡顿抹平——故本版新增"异常即时打印"。
// 注意：AUDIO_LOG_WARN 宏展开为 Audio 类静态模板 AUDIO_LOG_IMPL，只能在 Audio 成员
// 函数作用域内用；下面这些探针是全局函数，须显式加 Audio:: 前缀，故定义 R720LOG。
#define R720LOG(...) Audio::AUDIO_LOG_IMPL(2, __FILE__, __LINE__, __func__, __VA_ARGS__)

// --- C 层：PRE/POST PCM 探针（IIR/Gain 前后同口径）---
struct R720Probe {
    uint32_t t0 = 0, frames = 0, batches = 0;
    uint64_t sumSq = 0, diffSq = 0;             // 样本平方和 / 相邻差分平方和
    uint32_t peak = 0, zero = 0, lr = 0;
    uint32_t zeroBatches = 0, runZero = 0, maxRunZero = 0;  // 全零批次 / 连续全零
    int32_t  prevL = 0, prevR = 0;               // 上一帧样本(跨批次连续算差分)
    uint32_t lastSilentLogMs = 0;
};
static void r720Feed(R720Probe& a, int32_t* buf, int16_t validSamples, uint32_t now, const char* tag) {
    if (!buf || validSamples <= 0) return;
    if (a.t0 == 0) a.t0 = now;
    bool batchAllZero = true;
    for (int i = 0; i + 1 < validSamples; i += 2) {
        const int32_t l = buf[i], r = buf[i + 1];
        uint32_t al = (l < 0) ? (uint32_t)(-(int64_t)l) : (uint32_t)l;
        uint32_t ar = (r < 0) ? (uint32_t)(-(int64_t)r) : (uint32_t)r;
        al >>= 16; ar >>= 16;                    // →16bit 尺度
        const uint32_t m = (al > ar) ? al : ar;
        if (m > a.peak) a.peak = m;
        a.sumSq += (uint64_t)al * al + (uint64_t)ar * ar;
        const int64_t dl = (int64_t)al - a.prevL, dr = (int64_t)ar - a.prevR;
        a.diffSq += (uint64_t)(dl * dl) + (uint64_t)(dr * dr);
        a.prevL = (int32_t)al; a.prevR = (int32_t)ar;
        if (l == 0 && r == 0) a.zero++; else batchAllZero = false;
        if (l != r) a.lr++;
        a.frames++;
    }
    a.batches++;
    if (batchAllZero) {                          // 整批静音 = 送 DAC 的是静音 → 哑一下
        a.zeroBatches++;
        a.runZero++;
        if (a.runZero > a.maxRunZero) a.maxRunZero = a.runZero;
        if ((uint32_t)(now - a.lastSilentLogMs) >= 1000) {   // 1 秒限频
            a.lastSilentLogMs = now;
            R720LOG("R720SILENT {} run={} n={}", tag, (int)a.runZero, (int)validSamples);
        }
    } else {
        a.runZero = 0;
    }
}
static void r720Report(R720Probe& a, uint32_t now, const char* tag) {
    if ((uint32_t)(now - a.t0) < 2000 || a.frames == 0) return;
    const uint32_t frames = a.frames;
    const uint32_t rms = (uint32_t)sqrtf((float)a.sumSq / (float)(frames * 2));
    const uint32_t hf  = (a.sumSq > 0) ? (uint32_t)((uint64_t)a.diffSq * 500 / a.sumSq) : 0;
    const uint32_t zeroPct = (uint32_t)((uint64_t)a.zero        * 100 / frames);
    const uint32_t lrPct   = (uint32_t)((uint64_t)a.lr          * 100 / frames);
    const uint32_t zbPct   = a.batches ? (uint32_t)((uint64_t)a.zeroBatches * 100 / a.batches) : 0;
    R720LOG("R720{} n={} pk={} rms={} hf={}‰ z={}% lr={}% zb={}% mz={}",
            tag, (int)frames, (int)a.peak, (int)rms, (int)hf,
            (int)zeroPct, (int)lrPct, (int)zbPct, (int)a.maxRunZero);
    a.frames = 0; a.sumSq = 0; a.diffSq = 0; a.peak = 0; a.zero = 0; a.lr = 0;
    a.zeroBatches = 0; a.runZero = 0; a.maxRunZero = 0; a.batches = 0;
    a.t0 = now;
}
__attribute__((weak)) void audio_process_i2s(int32_t* outBuff, int16_t validSamples, bool* continueI2S) {
    (void)continueI2S;
    static R720Probe post;
    const uint32_t now = millis();
    r720Feed(post, outBuff, validSamples, now, "POST");
    r720Report(post, now, "POST");
}
__attribute__((weak)) void audio_process_raw_samples(int32_t* outBuff, int16_t validSamples) {
    static R720Probe pre;
    const uint32_t now = millis();
    r720Feed(pre, outBuff, validSamples, now, "PRE");
    r720Report(pre, now, "PRE");
}

// --- A 层：喂流间隔 + 环形缓冲水位（在 playChunk 开头调用）---
static uint32_t r720LastPlayMs = 0, r720GapLogMs = 0, r720LowLogMs = 0;
static void r720Tick(uint32_t fill, uint32_t workWords) {
    const uint32_t now = millis();
    if (r720LastPlayMs) {
        const uint32_t dt = now - r720LastPlayMs;
        if (dt > 100 && (uint32_t)(now - r720GapLogMs) >= 1000) {   // 喂流断档 >100ms
            r720GapLogMs = now;
            R720LOG("R720GAP dt={}ms fill={}/{}", (int)dt, (int)fill, (int)workWords);
        }
    }
    r720LastPlayMs = now;
    if (workWords && fill < workWords / 2 && (uint32_t)(now - r720LowLogMs) >= 1000) {  // 水位见底
        r720LowLogMs = now;
        R720LOG("R720LOW fill={}/{}", (int)fill, (int)workWords);
    }
}

// --- B 层：DMA 余量 / 写失败（在 i2s_channel_write 后调用）---
static uint32_t r720DmaLogMs = 0;
static void r720DmaWarn(int err, uint32_t freeDesc, uint32_t consumed, uint32_t wanted, uint32_t now) {
    if ((uint32_t)(now - r720DmaLogMs) >= 1000) {   // 1 秒限频
        r720DmaLogMs = now;
        R720LOG("R720DMA free={} err={:X} wc={}/{}", (int)freeDesc, err, (int)consumed, (int)wanted);
    }
}
//-------------------------------------------------------------------------------------------------------------------
static bool IRAM_ATTR i2s_tx_sent_callback(i2s_chan_handle_t handle, i2s_event_data_t* event, void* user_ctx) {
    Audio* audio = static_cast<Audio*>(user_ctx);
    audio->m_dmaFreeDesc.fetch_add(1);
    return false; // keine höhere Task geweckt
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// 📌📌📌  A U D I O   📌📌📌
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
Audio::Audio(uint8_t i2sPort) : bt_source(this, &Audio::bt_info_callback) {

    m_f_I2S_init = false;
    mutex_audioTask = xSemaphoreCreateMutex();
    mutex_audioTaskIsDecoding = xSemaphoreCreateMutex();
    if (ESP_ARDUINO_VERSION_MAJOR < 4) {
        clientsecure.setInsecure();
    } else {
        clientsecure.useBuiltinCACertBundle();
    }
    m_i2s_items.i2s_num = i2sPort; // i2s port number

    i2s_event_callbacks_t cbs = {};
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
Audio::~Audio() {
    stopSong();
    setDefaults();

    i2s_channel_disable(m_i2s_tx_handle);
    i2s_del_channel(m_i2s_tx_handle);
    stopAudioTask();
    dsps_fft2r_deinit_fc32();
    vSemaphoreDelete(mutex_audioTask);
    vSemaphoreDelete(mutex_audioTaskIsDecoding);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::destroy_decoder() {
    if (m_decoder && m_decoder->isValid()) {
        info(*this, Audio::evt_info, "{}Decoder has been destroyed", m_decoder->whoIsIt());
        m_decoder->reset();
        m_decoder.reset();
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
std::unique_ptr<Decoder> Audio::createDecoder(const std::string& type) {
    destroy_decoder();
    if (type == "MP3") return std::make_unique<MP3Decoder>(*this);
    if (type == "FLAC") return std::make_unique<FlacDecoder>(*this);
    if (type == "OPUS") return std::make_unique<OpusDecoder>(*this);
    if (type == "AAC") return std::make_unique<AACDecoder>(*this);
    if (type == "VORBIS") return std::make_unique<VorbisDecoder>(*this);
    if (type == "WAV") return std::make_unique<WavDecoder>(*this);
    return nullptr;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::initInBuff() {
    if (!InBuff.isInitialized()) {
        size_t size = InBuff.init();
        if (size > 0) { info(*this, Audio::evt_info, "inputBufferSize: {} bytes", size - 1); }
    }
}
// R683: 停播空闲后归还 InBuff 占用的整块 PSRAM（最大 4MB），下次起播
// 由 setDefaults()/beginExternalMP3() 的 initInBuff() 按当时可用量重分。
// 只在真正停流（既不在播放，也不是暂停）且拿得到解码锁时执行；播放/暂停中
// 一律拒绝，避免影响续播。不碰连接/客户端。
bool Audio::releaseInBuff() {
    if (!InBuff.isInitialized()) return false;
    if (m_f_running || m_f_lockInBuffer || isStream() || isFile()) return false;
    if (m_audioTaskHandle && xTaskGetCurrentTaskHandle() == m_audioTaskHandle) return false;
    if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    m_f_lockInBuffer = true;       // 挡住外部喂流（TV）等并发写
    m_f_stream = false;
    m_dataMode = AUDIO_NONE;
    m_streamType = ST_NONE;
    destroy_decoder();
    const bool ok = InBuff.release();
    m_f_lockInBuffer = false;
    xSemaphoreGive(mutex_audioTaskIsDecoding);
    if (ok) { info(*this, Audio::evt_info, "inputBuffer released"); }
    return ok;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
esp_err_t Audio::I2Sstart() {
    zeroI2Sbuff();
    esp_err_t err = ESP_FAIL;
    if (!m_f_i2s_channel_enabled) {
        err = i2s_channel_enable(m_i2s_tx_handle);
        if (err == ESP_OK) m_f_i2s_channel_enabled = true;
        m_dmaFreeDesc = settings.DMA_DESC_NUM;
    }
    return err;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
esp_err_t Audio::I2Sstop() {
    m_outBuff.clear();       // Clear OutputBuffer
    m_resamplesBuff.clear(); // Clear m_resamplesBuff
    esp_err_t err = ESP_FAIL;
    if (m_f_i2s_channel_enabled) err = i2s_channel_disable(m_i2s_tx_handle);
    m_f_i2s_channel_enabled = false;
    return err;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::zeroI2Sbuff() {
    uint8_t buff[2] = {0, 0}; // From IDF V5 there is no longer the zero_dma_buff() function.
    size_t  bytes_loaded = 0; // As a replacement, we write a small amount of zeros in the buffer and thus reset the entire buffer.
    i2s_channel_preload_data(m_i2s_tx_handle, buff, 2, &bytes_loaded);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// R394: 取流钩子（由 NetRadio.cpp 注入）。返回的连接对库是标准 NetworkClient，
// m_client 直接指向它就等于拿到明文流，不能再套 clientsecure，否则会二次 TLS。
Audio::StreamOpenFn  Audio::s_streamOpen  = nullptr;
Audio::StreamCloseFn Audio::s_streamClose = nullptr;

void Audio::setStreamHooks(StreamOpenFn openFn, StreamCloseFn closeFn) {
    s_streamOpen  = openFn;
    s_streamClose = closeFn;
}

void Audio::releaseStreamClient() {
    if (!m_streamClient) return;
    NetworkClient* old = m_streamClient;
    m_streamClient = nullptr;
    if (m_client == old) m_client = static_cast<NetworkClient*>(&client);
    if (s_streamClose) s_streamClose(old);
    else old->stop();
}

NetworkClient* Audio::openStreamClient(const char* host, uint16_t port, bool ssl) {
    releaseStreamClient();
    if (!s_streamOpen) return nullptr;
    m_streamClient = s_streamOpen(host, port, ssl);
    return m_streamClient;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setDefaults() {
    stopSong();
    initInBuff(); // initialize InputBuffer if not already done

    InBuff.reset();
    SamplesBuff.reset();
    m_streamTitle.reset();
    m_streamURL.reset();
    m_playlistBuff.reset();
    m_m3u8_host.reset();
    m_cab.reset();
    m_cat.reset();
    m_content_type.reset();

    m_outBuff.clear();       // Clear OutputBuffer
    m_resamplesBuff.clear(); // Clear ResamplesBuff
    m_syltTimeStamp.clear();
    memset(m_audio_items.state_biquad, 0, sizeof(m_audio_items.state_biquad)); // clear biquad history

    m_playlistURL.clear();
    m_playlistURL.shrink_to_fit();
    m_playlistContent.clear();
    m_playlistContent.shrink_to_fit();
    m_syltLines.clear();
    m_syltLines.shrink_to_fit();
    m_linesWithURL.clear();
    m_linesWithURL.shrink_to_fit();
    m_linesWithEXTINF.clear();
    m_linesWithEXTINF.shrink_to_fit();

    releaseStreamClient(); // R394: 换流/重连前回收旧连接
    client.stop();
    clientsecure.stop();
    m_client = static_cast<NetworkClient*>(&client); /* default to *something* so that no NULL deref can happen */

    m_f_timeout = false;
    m_f_chunked = false; // Assume not chunked
    m_f_firstmetabyte = false;
    m_f_playing = false;
    m_f_tts = false;
    m_f_firstCall = true;             // InitSequence for processWebstream and processLocalFile
    m_pplM3U8.firstCall = true;       // InitSequence for parsePlaylist_M3U8
    m_f_firstPlayCall = true;         // InitSequence for playAudioData
    m_f_firstChunkCall = true;        // InitSequence for playChunk
    m_f_firstCacheSamplesCall = true; // InitSequence for cacheSamples
    m_f_first_vu_call = true;         // InitSequence for calculateVUlevel
    m_f_first_fft_call = true;        // InitSequence for calculateSpectrum
    m_f_firstLoop = true;
    m_f_unsync = false;   // set within ID3 tag but not used
    m_f_exthdr = false;   // ID3 extended header
    m_f_rtsp = false;     // RTSP (m3u8)stream
    m_f_m3u8data = false; // set again in processM3U8entries() if necessary
    m_f_continue = false;
    m_f_ts = false;
    m_f_ogg = false;
    m_f_m4aID3dataAreRead = false;
    m_f_stream = false;
    m_f_decode_ready = false;
    m_f_eof = false;
    m_f_ID3v1TagFound = false;
    m_f_lockInBuffer = false;
    m_f_acceptRanges = false;
    m_f_connectionClose = false;
    m_f_m4aRangeSession = false;
    m_rangeResponseEnd = UINT32_MAX;
    m_f_allDataReceived = false;
    m_f_haveNewFilePos = false;
    m_f_alternative_user_agent = false;

    m_codec = CODEC_NONE;
    m_dataMode = AUDIO_NONE;
    m_streamType = ST_NONE;
    m_playlistFormat = FORMAT_NONE;
    m_m3u8Codec = CODEC_AAC;
    m_r738Refetch = 0; // R738: 新一轮连接清零 HLS 源站错误重取计数

    m_audioCurrentTime = 0;
    m_resumeFilePos = -1;
    m_resumeIsMemory = false;   // R456: 换流重置来源标志；connect 里注入时再置位
    m_f_seekPending = false;    // R490: 换流丢弃未消费的播放中 seek 请求
    m_audioDataStart = 0;
    m_audioDataSize = 0;
    m_audioFileSize = 0;
    m_samples_since_start = 0;

    m_nominal_bitrate = 0;
    m_avr_bitrate = 0;
    m_total_samples_in_file = 0;
    m_avr_samples_in_file = 0;
    m_audio_file_duration = 0;
    m_avr_file_duration = 0;

    m_bytesNotConsumed = 0; // counts all not decodable bytes
    m_chunkcount = 0;       // for chunked streams
    m_LFcount = 0;          // For end of header detection
    m_controlCounter = 0;   // Status within readID3data() and readWaveHeader()
    m_channels = 2;         // assume stereo
    m_ID3Size = 0;
    m_M4A_chConfig = 0;
    m_M4A_objectType = 0;
    m_M4A_ascLen = 0;
    m_M4A_sbr = false;
    m_M4A_sampleRate = 0;
    m_lastGranulePosition = 0;
    m_validSamples = 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setConnectionTimeout(uint16_t timeout_ms, uint16_t timeout_ms_ssl) {
    if (timeout_ms) m_timeout_ms = timeout_ms;
    if (timeout_ms_ssl) m_timeout_ms_ssl = timeout_ms_ssl;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setHttpUserAgent(const char* ua) {
    if (ua && ua[0]) {
        strlcpy(m_httpUserAgent, ua, sizeof(m_httpUserAgent));
    } else {
        m_httpUserAgent[0] = '\0';
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setCACert(const char* rootCA) {
    clientsecure.setCACert(rootCA);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————

/*
    Text to speech API provides a speech endpoint based on our TTS (text-to-speech) model.
    More info: https://platform.openai.com/docs/guides/text-to-speech/text-to-speech

    Request body:
    model (string) [Required] - One of the available TTS models: tts-1 or tts-1-hd
    input (string) [Required] - The text to generate audio for. The maximum length is 4096 characters.
    instructions (string) [Optional] - A description of the desired characteristics of the generated audio.
    voice (string) [Required] - The voice to use when generating the audio. Supported voices are alloy, echo, fable, onyx, nova, and shimmer.
    response_format (string) [Optional] - Defaults to mp3. The format to audio in. Supported formats are mp3, opus, aac, and flac.
    speed (number) [Optional] - Defaults to 1. The speed of the generated audio. Select a value from 0.25 to 4.0. 1.0 is the default.

    Usage: audio.openai_speech(OPENAI_API_KEY, "tts-1", input, instructions, "shimmer", "mp3", "1");
*/
bool Audio::openai_speech(const char* api_key, const char* model, const char* input, const char* instructions, const char* voice, const char* response_format, const char* speed) {
    ps_ptr<char> host;
    host.assign("api.openai.com");
    char path[] = "/v1/audio/speech";

    if (!input || *input == '\0') {
        AUDIO_LOG_WARN("input text is empty");
        stopSong();
        return false;
    }

    auto clean = [](const char* input) -> ps_ptr<char> {
        ps_ptr<char> in;
        if (!input) return in;
        in = input;

        in.replace("\\", "\\\\"); // first!
        in.replace("\"", "\\\"");
        in.replace("\n", "\\n");
        in.replace("\r", "\\r");
        in.replace("\t", "\\t");
        in.replace("\b", "\\b");
        in.replace("\f", "\\f");
        return in;
    };

    setDefaults();
    m_f_ssl = true;

    ps_ptr<char> input_clean = clean(input);
    ps_ptr<char> instructions_clean = clean(instructions);

    ps_ptr<char> post_body = {};
    post_body.reserve(4096);
    post_body.assignf("{\"model\":\"{}\","
                      "\"stream\":true,"
                      "\"input\":\"{}\","
                      "\"instructions\":\"{}\","
                      "\"voice\":\"{}\","
                      "\"response_format\":\"{}\","
                      "\"speed\":{}}",
                      model, input_clean, instructions_clean, voice, response_format, speed);

    ps_ptr<char> http_request = {};
    http_request.reserve(post_body.strlen() + 300);
    http_request.assignf("POST {} HTTP/1.1\r\n"
                         "Host: {}\r\n"
                         "Authorization: Bearer {}\r\n"
                         "Accept-Encoding: identity;q=1,*;q=0\r\n"
                         "User-Agent: nArija/1.0\r\n"
                         "Content-Type: application/json; charset=utf-8\r\n"
                         "Content-Length: {}\r\n\r\n"
                         "{}\r\n",
                         path, host, api_key, post_body.strlen(), post_body);

    bool res = true;
    int  port = 443;
    m_client = static_cast<NetworkClientSecure*>(&clientsecure);

    uint32_t t = millis();
    info(*this, Audio::evt_info, "Connect to: \"{}\"", host.get());
    res = m_client->connect(host.get(), port, m_timeout_ms_ssl);
    if (res) {
        uint32_t dt = millis() - t;
        m_lastHost.assign(host.get());
        m_currentHost.clone_from(host);
        info(*this, Audio::evt_info, "{} has been established in {} ms", m_f_ssl ? "SSL" : "Connection", dt);
        m_f_running = true;
    }

    m_expectedCodec = CODEC_NONE;
    m_expectedPlsFmt = FORMAT_NONE;

    if (res) {
        m_client->print(http_request.c_get());
        if (strcmp(response_format, "mp3") == 0) m_expectedCodec = CODEC_MP3;
        if (strcmp(response_format, "opus") == 0) m_expectedCodec = CODEC_OPUS;
        if (strcmp(response_format, "aac") == 0) m_expectedCodec = CODEC_AAC;
        if (strcmp(response_format, "flac") == 0) m_expectedCodec = CODEC_FLAC;

        m_dataMode = HTTP_RESPONSE_HEADER;
        m_f_tts = true;
    } else {
        AUDIO_LOG_WARN("Request {} failed!", host.get());
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
audiolib::hwoe_t Audio::dismantle_host(const char* host) {
    if (!host) return {};

    audiolib::hwoe_t result;

    const char* p = host;

    // 🔐 1. SSL check
    if (strncmp(p, "https://", 8) == 0) {
        result.ssl = true;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        result.ssl = false;
        p += 7;
    } else { // No valid scheme -> error or acceptance http
        result.ssl = false;
    }

    // ❓ 2. extract host (from p to ':' or '/' or '?')
    const char* host_start = p;
    const char* port_sep = strchr(p, ':');
    const char* path_sep = strchr(p, '/');
    const char* query_sep = strchr(p, '?');

    const char* host_end = p + strlen(p); // default: end of string
    if (port_sep && port_sep < host_end) host_end = port_sep;
    if (path_sep && path_sep < host_end) host_end = path_sep;
    if (query_sep && query_sep < host_end) host_end = query_sep;
    result.hwoe.copy_from(host_start, host_end - host_start);
    result.rqh_host.clone_from(result.hwoe);

    // ❓ 3. extract port
    result.port = result.ssl ? 443 : 80; // default
    if (port_sep && (!path_sep || port_sep < path_sep)) {
        result.port = atoi(port_sep + 1);
        result.rqh_host.appendf(":{}", result.port);
    }

    // ❓ 4. extract extension (path)
    if (path_sep) {
        const char* path_start = path_sep + 1;
        const char* path_end = query_sep ? query_sep : host + strlen(host);
        result.extension.copy_from(path_start, path_end - path_start);
    }

    // ❓ 5. extract query string
    if (query_sep) { result.query_string.assign(query_sep + 1); }

    return result;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::connecttohost(const char* host, const char* user, const char* pwd) { // user and pwd for authentification only, can be empty

    ps_ptr<char> c_host = host; // copy of host
    ps_ptr<char> c_user = user; // copy of user
    ps_ptr<char> c_pwd = pwd;   // copy of password

    // R647 审查修复（M5）：新一轮真实连接从这里开始，重定向计数清零；
    // 重定向链内部走 httpPrint 递归不经过这里，计数才能累积到上限。
    m_redirectCount = 0;

    if (!c_host.valid()) {
        AUDIO_LOG_ERROR("Hostaddress is empty");
        stopSong();
        return false;
    }

    c_host.trim();

    if (c_host.strlen() < 8) {
        AUDIO_LOG_ERROR("Hostaddress is too short");
        stopSong();
        return false;
    }

    if (c_host.strlen() > 2048) {
        AUDIO_LOG_ERROR("Hostaddress is too long");
        stopSong();
        return false;
    } // max length in Chrome DevTools

    // R152: 自定义 UA（WebDAV 之类按客户端类型放行的服务端需要）
    const char* user_agent = m_httpUserAgent[0] ? m_httpUserAgent : "Mozilla/5.0 (X11; Linux x86_64) Chrome/146.0.0.0 Safari/537.36";

    bool     res = false;   // return value
    uint16_t port = 0;      // port number
    uint16_t authLen = 0;   // length of authorization
    uint32_t timestamp = 0; // timeout surveillance

    ps_ptr<char> hwoe;         // host without extension
    ps_ptr<char> rqh_host;     // host for request header
    ps_ptr<char> extension;    // extension
    ps_ptr<char> query_string; // parameter
    ps_ptr<char> path;         // extension + '?' + parameter
    ps_ptr<char> rqh;          // request header

    auto dismantledHost = dismantle_host(c_host.get());

    //  https://edge.live.mp3.mdn.newmedia.nacamar.net:8000/ps-charivariwb/livestream.mp3;?user=ps-charivariwb;&pwd=ps-charivariwb-------
    //      |   |                                     |    |                              |
    //      |   |                                     |    |                              |             (query string)
    //  ssl?|   |<-----host without extension-------->|port|<----- --extension----------->|<-first parameter->|<-second parameter->.......
    //                                                     |
    //                                                     |<-----------------------------path------------------------------------>......

    m_f_ssl = dismantledHost.ssl;
    port = dismantledHost.port;
    hwoe = dismantledHost.hwoe.c_get();
    rqh_host = dismantledHost.rqh_host.c_get();
    extension = dismantledHost.extension.c_get();
    query_string = dismantledHost.query_string.c_get();

    const bool m4aPath = extension.ends_with_icase(".m4a");
    if (query_string.strlen()) extension.appendf("?{}", query_string);
    path = urlencode(extension.get(), true);

    // optional basic authorization
    if (c_user.valid() && c_pwd.valid()) authLen = c_user.strlen() + c_pwd.strlen();
    ps_ptr<char> authorization;
    ps_ptr<char> toEncode;
    authorization.calloc(base64_encode_expected_len(authLen + 1) + 1, "authorization");
    if (authLen > 0) {
        toEncode.assignf("{}:{}", c_user, c_pwd);
        b64encode((const char*)toEncode.get(), toEncode.strlen(), authorization.get());
    }
    // 记住凭据：httpRange()/httpPrint() 是另开的连接，以前不带 Authorization，
    // 对要密码的 WebDAV 一律 401（快进、记忆续播、断流重连都会失败）。
    // R660: 库内自动重连（connecttohost(m_lastHost.get())，见 8883/9430 行）只带
    // URL、不传 user/pwd，这里 authLen=0。以前无条件 assign("") 把上次记住的
    // 凭据清掉，重连请求头就丢了 Authorization（日志 [auth]→[NO-auth]），需密码
    // 的 WebDAV/坚果云重连后一律失败。现在没有新凭据时从记忆恢复，与下面
    // httpRange/httpPrint 的处理同口径；带明文凭据时照旧更新记忆。
    if (authLen > 0) m_basicAuth.clone_from(authorization);
    else if (m_basicAuth.valid() && m_basicAuth.strlen() > 0) authorization.clone_from(m_basicAuth);

    setDefaults();
    // R410(b410): 库内部重连（src=1/2）时，NetRadio 已在重连前把已播字节存进
    // g_autoReconnectByte。setDefaults() 清掉了 m_resumeFilePos 和进度基准，
    // 这里在新流发出 Range 请求之前装回去，让新流一开始就从 saved 位置拉数据。
    // 旧做法是等新流 header 就绪后由 NetRadio 调 setAudioFilePosition 事后 seek，
    // 实测返回 false（日志 2287s）→ 从头播，看着像"没播完就跳了"。
    // src=3 由 NetRadio 自己清零标志后显式重连，走到这里标志已为 0，不受影响。
    // 只认库自己打的 1/2：src=0（用户主动点播/切集）即使标志残留也绝不预置，
    // 否则会把新歌 seek 到上一首的旧字节位置。
    // R456: 在注入 m_resumeFilePos 的这一刻把来源捕获到成员 m_resumeIsMemory，
    // applyResumeAfterHeader 只读该成员判断 softFail，不再读会被 NetRadio 任务
    // 跨任务清零的 g_autoReconnectSrc——那是 softFail 误判的根因。
    m_resumeIsMemory = false;   // 默认断流续播；下面记忆播放分支会覆盖为 true
    if (g_autoReconnectByte > 0 &&
        (g_autoReconnectSrc == 1 || g_autoReconnectSrc == 2)) {
        m_resumeFilePos = (int32_t)g_autoReconnectByte;
        m_resumeIsMemory = false;   // 断流续播 src=1/2
    }
    // R450: 记忆播放——用户重新点播上次听过的文件，NetRadio 在连接前把上次位置
    // （已回退 10 秒）放进 g_memSeekPos。这里和断流续播一样在新流 Range 请求前
    // 装进 m_resumeFilePos，让 processWebFile 走 newInBuffStart 可靠跳转，
    // 不再用会被 br=0 守卫挡掉的事后 setAudioFilePosition。
    // 记忆播放是用户主动点播：此时 g_autoReconnectByte 已被 NetRadio 清零，
    // 故两条路径不会同时置位；g_memSeekPos 仅在此消费一次后立即清零。
    if (g_memSeekPos > 0) {
        m_resumeFilePos = (int32_t)g_memSeekPos;
        m_resumeIsMemory = true;    // R456: 记忆播放，失败要从头播不切集
        g_memSeekPos = 0;
    }
    // R172：M4A 先用有界首段，完整消费后可在同一 TLS 连接上读 moov/mdat。
    // 服务器若忽略 Range 而返回 200，响应头阶段会关闭此模式并沿用原逻辑。
    m_f_m4aRangeSession = m4aPath;

    rqh.assignf("GET /{}", path);
    rqh.append(" HTTP/1.1\r\n");
    rqh.appendf("Host: {}\r\n", rqh_host);
    // R736: HLS 主清单请求不带 Icy-MetaData 与 Range。RFC 8216 客户端语义本就不
    // 发这两头；实测 hndt 对**过期分片**无论带不带 Range 一律 404（分片窗口仅
    // 3×10s），此前「Range→404」结论系在过期分片上测得，已被证伪。头修正用于
    // 消除源站对头的敏感面；WebDAV/文件流保持原样。
    const bool r736Hls = extension.contains(".m3u8") > 0;
    if (!r736Hls) rqh.append("Icy-MetaData:1\r\n");
    rqh.append("Pragma: no-cache\r\n");
    rqh.append("Cache-Control: no-cache\r\n");
    if (r736Hls) { /* HLS 清单：无 Range */ }
    else if (m4aPath)
        rqh.append("Range: bytes=0-20479\r\n");
    else
        rqh.append("Range: bytes=0-\r\n");
    rqh.append("Accept: */*\r\n");
    rqh.appendf("User-Agent: {}\r\n", user_agent);
    // R660: 用凭据实际内容判断，而不是 authLen——库内重连时 authLen=0，但上面
    // 已从 m_basicAuth 恢复出 authorization，这里必须把 Authorization 头带上。
    if (authorization.strlen() > 0) {
        rqh.append("Authorization: Basic ");
        rqh.append(authorization);
        rqh.append("\r\n");
    }
    rqh.append("Accept-Encoding: identity;q=1,*;q=0\r\n");
    rqh.append(r736Hls ? "Connection: close\r\n\r\n" : "Connection: keep-alive\r\n\r\n");

    if (m_f_ssl && port == 80) port = 443;

    // R394: 注入取流（国内直连聚合流）；返回的连接直接当标准流用。
    NetworkClient* cli = openStreamClient(hwoe.get(), port, m_f_ssl);
    if (cli) {
        m_client = cli;
        info(*this, Audio::evt_info, "stream hook \"{}\":{}", hwoe.get(), port);
    } else if (m_f_ssl) {
        m_client = static_cast<NetworkClientSecure*>(&clientsecure);
    } else {
        m_client = static_cast<NetworkClient*>(&client);
    }

    timestamp = millis();
    m_client->setTimeout(m_f_ssl ? m_timeout_ms_ssl : m_timeout_ms);

    info(*this, Audio::evt_info, "connect to: \"{}\" on port {} path \"/{}\"", hwoe.get(), port, path.get());
    res = m_client->connect(hwoe.get(), port);

    m_expectedCodec = CODEC_NONE;
    m_expectedPlsFmt = FORMAT_NONE;

    if (res) {
        uint32_t dt = millis() - timestamp;
        info(*this, Audio::evt_info, "{} has been established in {} ms", m_f_ssl ? "SSL" : "Connection", dt);
        m_f_running = true;
        m_client->print(rqh.get());
        // R481: extension 在 531 行已被拼上 "?查询串"（签名 URL），ends_with(".m4a")
        // 恒 false → m_expectedCodec 停在 NONE → parseContentType 把 m_codec 打回 MP3
        // → decoder 早在 magic sniff 前就按 MP3 建好、永不重建 → 用 MP3 解 HE-AAC
        // → 时钟恒 0 → 30s/300s 都等不到音频。用 530 行拼接前算好的干净 m4aPath。
        // 改互斥链（原为独立 if）：query 若以音频后缀结尾（如 ?file=x.mp3）也不会
        // 把已判好的 M4A 覆盖回 MP3，与 httpPrint() 同口径，彻底清除 query 污染。
        if (m4aPath) m_expectedCodec = CODEC_M4A;
        else if (extension.ends_with_icase(".mp3")) m_expectedCodec = CODEC_MP3;
        else if (extension.ends_with_icase(".aac")) m_expectedCodec = CODEC_AAC;
        else if (extension.ends_with_icase(".wav")) m_expectedCodec = CODEC_WAV;
        else if (extension.ends_with_icase(".ogg") || extension.ends_with_icase(".oga")) m_expectedCodec = CODEC_OGG;
        else if (extension.ends_with_icase(".flac") || extension.ends_with_icase("-flac")) m_expectedCodec = CODEC_FLAC;
        else if (extension.ends_with_icase(".opus") || extension.ends_with_icase("/opus")) m_expectedCodec = CODEC_OPUS;
        if (extension.ends_with_icase(".asx")) m_expectedPlsFmt = FORMAT_ASX;
        if (extension.ends_with_icase(".m3u")) m_expectedPlsFmt = FORMAT_M3U;
        if (extension.ends_with_icase(".pls")) m_expectedPlsFmt = FORMAT_PLS;
        if (extension.contains(".m3u8")) m_expectedPlsFmt = FORMAT_M3U8;

        m_currentHost = c_host;
        m_lastHost = c_host;
        info(*this, Audio::evt_lasthost, "{}", m_lastHost.c_get());
        m_dataMode = HTTP_RESPONSE_HEADER; // Handle header
        m_streamType = ST_WEBSTREAM;
    } else {
        // R741 连接失败取证：区分 DNS 解析失败 / TCP 拒绝。WiFi.hostByName 走
        // 同一套 lwip DNS，结果与本次 connect 的 DNS 行为基本一致（失败时
        // 顺带暴露设备当前 DNS 能不能解析该域名）。
        IPAddress r741ip;
        const bool r741dns = (WiFi.hostByName(hwoe.get(), r741ip) == 1);
        AUDIO_LOG_ERROR("R741 fail host={} port={} dns={} ip={}", hwoe.get(), (int)port,
                        r741dns ? 1 : 0, r741dns ? r741ip.toString().c_str() : "-");
        AUDIO_LOG_ERROR("Request \"{}\" failed!", c_host.get());
        m_f_running = false;
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::httpPrint(const char* host) {

    ps_ptr<char> c_host = host; // copy of host

    if (!c_host.valid() || !c_host.strlen()) { // nullptr or empty string
        AUDIO_LOG_ERROR("Hostaddress is empty");
        stopSong();
        return false;
    }

    uint16_t     port = 0;     // port number
    ps_ptr<char> hwoe;         // host without extension
    ps_ptr<char> rqh_host;     // host in request header
    ps_ptr<char> extension;    // extension
    ps_ptr<char> query_string; // parameter
    ps_ptr<char> path;         // extension + '?' + parameter
    ps_ptr<char> rqh;          // request header
    ps_ptr<char> cur_hwoe;     // m_currenthost without extension

    c_host.trim();
    auto dismantledHost = dismantle_host(c_host.get());

    //  https://edge.live.mp3.mdn.newmedia.nacamar.net:8000/ps-charivariwb/livestream.mp3;?user=ps-charivariwb;&pwd=ps-charivariwb-------
    //      |   |                                     |    |                              |
    //      |   |                                     |    |                              |             (query string)
    //  ssl?|   |<-----host without extension-------->|port|<----- --extension----------->|<-first parameter->|<-second parameter->.......
    //                                                     |
    //                                                     |<-----------------------------path------------------------------------------->

    m_f_ssl = dismantledHost.ssl;
    port = dismantledHost.port;
    hwoe = dismantledHost.hwoe;
    rqh_host = dismantledHost.rqh_host;
    extension = dismantledHost.extension;
    query_string = dismantledHost.query_string;

    // R481: 拼接 query 前先记住干净的 .m4a 后缀（签名 URL 的 query 会污染
    // extension，导致下方 769 行 ends_with(".m4a") 恒 false），与 connecttohost
    // 530 行 m4aPath 同口径。
    const bool m4aPath = extension.ends_with_icase(".m4a");
    if (query_string.strlen()) extension.appendf("?{}", query_string);
    path = urlencode(extension.get(), true);

    if (!m_currentHost.valid()) m_currentHost.assign("");
    auto dismantledLastHost = dismantle_host(m_currentHost.get());
    cur_hwoe = dismantledLastHost.hwoe;

    bool f_equal = true;
    if (hwoe == cur_hwoe && port == dismantledLastHost.port && m_f_ssl == dismantledLastHost.ssl) {
        f_equal = true;
    } else {
        f_equal = false;
    }
    // Classic playlist entries often leave a stale keep-alive socket; force a fresh connection for the resolved stream URL.
    if (m_playlistFormat != FORMAT_M3U8 && (m_dataMode == AUDIO_PLAYLISTINIT || m_dataMode == AUDIO_PLAYLISTDATA)) {
        if (m_client && m_client->connected()) m_client->stop();
        f_equal = false;
    }

    const char* user_agent = m_httpUserAgent[0] ? m_httpUserAgent : "Mozilla/5.0 (X11; Linux x86_64) Chrome/146.0.0.0 Safari/537.36";
    if (m_httpUserAgent[0] == '\0' && m_f_alternative_user_agent) user_agent = "VLC/3.0.21 LibVLC/3.0.21 AppleWebKit/537.36 (KHTML, like Gecko)";

    rqh.assignf("GET /{}", path);
    rqh.append(" HTTP/1.1\r\n");
    rqh.appendf("Host: {}\r\n", rqh_host);
    // R736: HLS 会话内清单/分片请求不带 Icy-MetaData 与 Range（同 connecttohost
    // 处注释；会话由 m_playlistFormat==FORMAT_M3U8 或 URL 含 .m3u8 识别）。
    const bool r736Hls = (m_playlistFormat == FORMAT_M3U8) || (extension.contains(".m3u8") > 0);
    if (!r736Hls) rqh.append("Icy-MetaData:1\r\n");
    rqh.append("Pragma: no-cache\r\n");
    rqh.append("Cache-Control: no-cache\r\n");
    if (!r736Hls) rqh.append("Range: bytes=0-\r\n");
    rqh.append("Accept:*/*\r\n");
    rqh.appendf("User-Agent: {}\r\n", user_agent);
    rqh.append("Accept-Encoding: identity;q=1,*;q=0\r\n");
    if (m_basicAuth.valid() && m_basicAuth.strlen() > 0) { // 重连/换源也要带认证
        rqh.append("Authorization: Basic ");
        rqh.append(m_basicAuth);
        rqh.append("\r\n");
    }
    rqh.append(r736Hls ? "Connection: close\r\n\r\n" : "Connection: keep-alive\r\n\r\n");

    info(*this, Audio::evt_info, "next URL: \"{}\"", c_host.get());

    // R739: HLS 每条请求强制断开重连 + Connection: close。实证（本机 curl）：
    // 同一条 keep-alive 连接上第 4 个请求挂起 63s 后回 200 空体、第 7~10 个直接
    // 504 网关超时（hndt play-radio-stream3 与 stream3 两节点均现）；而每次全新
    // 连接 0.14~0.25s 稳定 200。不赌服务端是否遵守 close，直接每请求重连，
    // 代价仅每 10s 一片+清单轮询各一次 TCP 握手，换取彻底绕开源站坏掉的
    // 连接状态机（对应设备上“播 46s→无声→断流重连循环、R711 reload f=1/3”。
    if (f_equal == false || m_f_connectionClose || r736Hls) {
        if (m_client->connected()) m_client->stop();
        releaseStreamClient(); // R394: 换主机/连接关闭时回收旧连接
        client.stop();        // 别让旧的直连 socket 被误当成新主机的连接复用
        clientsecure.stop();
    }
    m_f_connectionClose = false;

    if (!m_client->connected()) {
        if (m_f_ssl && port == 80) port = 443;
        // R394: 跳转/重连到新主机时重新走取流钩子（httpPrint 也负责 3xx Location）
        NetworkClient* cli = openStreamClient(hwoe.get(), port, m_f_ssl);
        if (cli) {
            m_client = cli;
            info(*this, Audio::evt_info, "stream hook reconnect \"{}\":{}", hwoe.get(), port);
        } else if (m_f_ssl) {
            m_client = static_cast<NetworkClientSecure*>(&clientsecure);
        } else {
            m_client = static_cast<NetworkClient*>(&client);
        }
        if (f_equal) info(*this, Audio::evt_info, "The host has disconnected, reconnecting");

        if (!m_client->connect(hwoe.get(), port)) {
            AUDIO_LOG_ERROR("connection lost {}", c_host.c_get());
            stopSong();
            return false;
        }
    }
    m_currentHost = c_host;
    m_client->print(rqh.get());

    // R481: 用拼接 query 前算好的干净 m4aPath，签名 URL 也能正确判成 M4A。
    if (m4aPath)
        m_expectedCodec = CODEC_M4A;
    else if (extension.ends_with_icase(".mp3"))
        m_expectedCodec = CODEC_MP3;
    else if (extension.ends_with_icase(".aac"))
        m_expectedCodec = CODEC_AAC;
    else if (extension.ends_with_icase(".wav"))
        m_expectedCodec = CODEC_WAV;
    else if (extension.ends_with_icase(".flac"))
        m_expectedCodec = CODEC_FLAC;
    else if (extension.ends_with_icase(".m4s")) { // is MP4-Container
        stopSong();
        AUDIO_LOG_WARN("MP4-Container not supported");
        return false;
    } else
        m_expectedCodec = CODEC_NONE;

    if (extension.ends_with_icase(".asx"))
        m_expectedPlsFmt = FORMAT_ASX;
    else if (extension.ends_with_icase(".m3u"))
        m_expectedPlsFmt = FORMAT_M3U;
    else if (extension.contains(".m3u8"))
        m_expectedPlsFmt = FORMAT_M3U8;
    else if (extension.ends_with_icase(".pls"))
        m_expectedPlsFmt = FORMAT_PLS;
    else
        m_expectedPlsFmt = FORMAT_NONE;

    m_audioFileSize = 0;
    m_dataMode = HTTP_RESPONSE_HEADER; // Handle header
    m_streamType = ST_WEBSTREAM;
    m_f_chunked = false;
    AUDIO_LOG_DEBUG("playlistFormat {}, dataMode {}, streamType: {}", plsFmtStr[m_playlistFormat], dataModeStr[m_dataMode], streamTypeStr[m_streamType]);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::httpRange(uint32_t seek, uint32_t length) {

    if (!m_f_running) return false;

    uint16_t     port = 0;     // port number
    ps_ptr<char> c_host;       // copy of host
    ps_ptr<char> hwoe;         // host without extension
    ps_ptr<char> rqh_host;     // host in request header
    ps_ptr<char> extension;    // extension
    ps_ptr<char> query_string; // parameter
    ps_ptr<char> path;         // extension + '?' + parameter
    ps_ptr<char> rqh;          // request header
    ps_ptr<char> cur_hwoe;     // m_currenthost without extension
    ps_ptr<char> range;        // e.g. "Range: bytes=124-"

    c_host.clone_from(m_currentHost);
    c_host.trim();
    auto dismantledHost = dismantle_host(c_host.get());

    //  https://edge.live.mp3.mdn.newmedia.nacamar.net:8000/ps-charivariwb/livestream.mp3;?user=ps-charivariwb;&pwd=ps-charivariwb-------
    //      |   |                                     |    |                              |
    //      |   |                                     |    |                              |             (query string)
    //  ssl?|   |<-----host without extension-------->|port|<----- --extension----------->|<-first parameter->|<-second parameter->.......
    //                                                     |
    //                                                     |<-----------------------------path------------------------------------------->

    m_f_ssl = dismantledHost.ssl;
    port = dismantledHost.port;
    if (dismantledHost.hwoe.valid()) hwoe.clone_from(dismantledHost.hwoe);
    if (dismantledHost.rqh_host.valid()) rqh_host.clone_from(dismantledHost.rqh_host);
    if (dismantledHost.extension.valid()) extension.clone_from(dismantledHost.extension);
    if (dismantledHost.query_string.valid()) query_string.clone_from(dismantledHost.query_string);

    if (extension.valid()) path.assign(extension.get());
    if (query_string.valid()) {
        path.append("?");
        path.append(query_string.get());
    }
    if (!hwoe.valid()) hwoe.assign("");
    if (!extension.valid()) extension.assign("");
    if (!path.valid()) path.assign("");

    path = urlencode(path.get(), true);

    if (!m_currentHost.valid()) m_currentHost.assign("");
    auto dismantledLastHost = dismantle_host(m_currentHost.get());
    cur_hwoe.clone_from(dismantledLastHost.hwoe);

    if (length == UINT32_MAX)
        range.assignf("Range: bytes={}-\r\n", seek);
    else
        range.assignf("Range: bytes={}-{}\r\n", seek, seek + length - 1);

    rqh.assignf("GET /{} HTTP/1.1\r\n", path.get());
    rqh.appendf("Host: {}\r\n", rqh_host.get());
    rqh.append("Accept: */*\r\n");
    rqh.append("Accept-Encoding: identity;q=1,*;q=0\r\n");
    rqh.append("Cache-Control: no-cache\r\n");
    if (m_basicAuth.valid() && m_basicAuth.strlen() > 0) { // 快进/续播也要带认证
        rqh.append("Authorization: Basic ");
        rqh.append(m_basicAuth);
        rqh.append("\r\n");
    }
    rqh.append("Connection: keep-alive\r\n");
    rqh.appendf(range.c_get());
    rqh.appendf("Referer: {}\r\n", m_currentHost.c_get());
    rqh.append("Sec-GPC: 1\r\n");
    // R152: Range 请求（快进/续播/m4a 尾部）也要带同一个 UA，否则被服务端 403
    rqh.appendf("User-Agent: {}\r\n\r\n",
                m_httpUserAgent[0] ? m_httpUserAgent : "VLC/3.0.21 LibVLC/3.0.21 AppleWebKit/537.36 (KHTML, like Gecko)");

    // R172：只有完整消费上一条有界响应、且对端允许 keep-alive 时才复用。
    // 若还有大量未读数据或连接已关闭，回退到原来的重新连接，绝不混读两个响应。
    bool reuseConnection = m_f_m4aRangeSession && m_client->connected() && !m_f_connectionClose;
    if (reuseConnection && !drainRangeResponse()) {
        AUDIO_LOG_WARN("range {} cannot drain/reuse, reconnect", (unsigned long)seek);
        // R617: 不在这里裸 m_client->stop()——那只停不删，会留下"已停但仍登记"的
        // 悬空 LaneStream，被另一任务(stopSong)重复释放。统一置 false 进下面的
        // stop → releaseStreamClient(delete+置空+重指) 单一序列。
        reuseConnection = false;
    }

    if (!reuseConnection) {
        // R617: 统一原子释放序列：stop（若仍连着）→ releaseStreamClient 内 delete+置空。
        // closeAudioStream 已幂等+临界区，双任务并发也只会删一次（杜绝 gdg.m4a 的 UAF 崩溃）。
        if (m_client->connected()) { m_client->stop(); }
        releaseStreamClient(); // R394/R617: Range 重连前回收旧连接（delete+置空）
        if (m_f_ssl && port == 80) port = 443;
        NetworkClient* cli = openStreamClient(hwoe.get(), port, m_f_ssl);
        if (cli) {
            m_client = cli;
            // R448: 续播 Range 请求走的是 audioStreamOpen hook → openAudioStream（直连聚合流），
            // 把起点 seek 一并打进日志，方便确认续播真的从断点拉、且走了几路。
            info(*this, Audio::evt_info, "stream hook range \"{}\":{} seek={}", hwoe.get(), port, (unsigned long)seek);
        } else if (m_f_ssl) {
            m_client = static_cast<NetworkClientSecure*>(&clientsecure);
        } else {
            m_client = static_cast<NetworkClient*>(&client);
        }

        // 诊断用：重连时带上位置和耗时；最多试 3 次，避免一次 TLS 失败就判死。
        const uint32_t t0 = millis();
        bool connected = false;
        for (int attempt = 1; attempt <= 3; attempt++) {
            connected = m_client->connect(hwoe.get(), port);
            if (connected) {
                if (attempt > 1)
                    AUDIO_LOG_WARN("range {} connected on attempt {} ({} ms)",
                                   (unsigned long)seek, attempt, (unsigned long)(millis() - t0));
                break;
            }
            AUDIO_LOG_WARN("range {} connect attempt {}/3 failed ({} ms)",
                           (unsigned long)seek, attempt, (unsigned long)(millis() - t0));
            if (attempt < 3) {
                if (m_client->connected()) m_client->stop();
                vTaskDelay(600 / portTICK_PERIOD_MS);
            }
        }
        if (!connected) {
            AUDIO_LOG_ERROR("connection lost {} (range {} len {}, {} ms)", c_host.c_get(),
                            (unsigned long)seek, (unsigned long)length, (unsigned long)(millis() - t0));
            stopSong();
            return false;
        }
        AUDIO_LOG_WARN("range {} len {} connected {} ms", (unsigned long)seek,
                       (unsigned long)length, (unsigned long)(millis() - t0));
    } else {
        AUDIO_LOG_WARN("range {} len {} reuse TLS", (unsigned long)seek, (unsigned long)length);
    }

    m_f_connectionClose = false; // 新响应未读前按 HTTP/1.1 默认 keep-alive
    m_client->print(rqh.c_get());
    m_dataMode = HTTP_RANGE_HEADER;
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::connecttoFS(fs::FS& fs, const char* path, int32_t fileStartTime) {

    ps_ptr<char> c_path;
    ps_ptr<char> audioPath;
    bool         res = false;
    m_fileStartTime = fileStartTime;
    m_codec = CODEC_NONE;

    if (!path) {
        AUDIO_LOG_ERROR("file path is not set");
        goto exit;
    } // guard
    c_path.copy_from(path); // copy from path
    c_path.trim();
    if (!c_path.contains(".")) {
        AUDIO_LOG_ERROR("No file extension found");
        goto exit;
    } // guard
    setDefaults(); // free buffers an set defaults

    // R450: Samba 本地文件记忆播放。NetRadio 在 connecttoFS 之前把上次位置
    // （已回退 10 秒）放进 g_memSeekPos；setDefaults() 会清掉 m_resumeFilePos，
    // 所以这里重装一次，processLocalFile 再走 newInBuffStart 可靠跳转。
    // 与断流续播 g_autoReconnectByte 分开；记忆播放由 NetRadio 清掉那个标志。
    // R456: 与 connecttohost 一致，注入时捕获来源到 m_resumeIsMemory。
    m_resumeIsMemory = false;
    if (g_memSeekPos > 0) {
        m_resumeFilePos = (int32_t)g_memSeekPos;
        m_resumeIsMemory = true;    // Samba 记忆播放
        g_memSeekPos = 0;
    }

    if (c_path.ends_with_icase(".mp3")) m_codec = CODEC_MP3;
    if (c_path.ends_with_icase(".m4a")) m_codec = CODEC_M4A;
    if (c_path.ends_with_icase(".aac")) m_codec = CODEC_AAC;
    if (c_path.ends_with_icase(".wav")) m_codec = CODEC_WAV;
    if (c_path.ends_with_icase(".flac")) m_codec = CODEC_FLAC;
    if (c_path.ends_with_icase(".opus")) m_codec = CODEC_OGG;
    if (c_path.ends_with_icase(".ogg")) m_codec = CODEC_OGG;
    if (c_path.ends_with_icase(".oga")) m_codec = CODEC_OGG;

    if (m_codec == CODEC_OGG) m_f_ogg = true;
    if (m_codec == CODEC_NONE) { // guard
        int dotPos = c_path.last_index_of('.');
        AUDIO_LOG_WARN("The {} format is not supported", path + dotPos);
        goto exit;
    }

    if (!c_path.starts_with("/")) c_path.insert("/", 0);

    if (!fs.exists(c_path.get())) {
        AUDIO_LOG_WARN("file not found: {}", c_path.get());
        goto exit;
    }
    info(*this, Audio::evt_info, "Reading file: \"{}\"", c_path.get());
    m_audiofile = fs.open(c_path.get());
    m_dataMode = AUDIO_LOCALFILE;
    m_audioFileSize = m_audiofile.size();
    m_f_running = true;
    res = true;

exit:
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::connecttospeech(const char* speech, const char* lang) {

    setDefaults();
    char host[] = "translate.google.com.vn";
    char path[] = "/translate_tts";

    m_speechtxt.assign(speech);             // unique pointer takes care of the memory management
    auto urlStr = urlencode(speech, false); // percent encoding

    ps_ptr<char> req; // request header
    req.assign("GET ");
    req.append(path);
    req.append("?ie=UTF-8&tl=");
    req.append(lang);
    req.append("&client=tw-ob&q=");
    req.append(urlStr.get());
    req.append(" HTTP/1.1\r\n");
    req.append("Host: ");
    req.append(host);
    req.append("\r\n");
    req.append("User-Agent: Mozilla/5.0 \r\n");
    req.append("Accept-Encoding: identity\r\n");
    req.append("Accept: text/html\r\n");
    req.append("Connection: close\r\n\r\n");

    m_client = static_cast<NetworkClient*>(&client);
    info(*this, Audio::evt_info, "connect to \"{}\"", host);
    if (!m_client->connect(host, 80)) {
        AUDIO_LOG_ERROR("Connection failed");
        return false;
    }
    m_client->print(req.get());

    m_f_running = true;
    m_f_ssl = false;
    m_f_tts = true;
    m_dataMode = HTTP_RESPONSE_HEADER;
    m_lastHost.assign(host);
    m_currentHost.copy_from(host);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::showID3Tag(const char* tag, const char* value) {
    ps_ptr<char> id3tag;
    id3tag.set_name("id3tag");
    // V2.2
    if (!strcmp(tag, "CNT")) id3tag.assignf("Play counter: {}", value);
    if (!strcmp(tag, "COM")) id3tag.assignf("Comments: {}", value);
    if (!strcmp(tag, "CRA")) id3tag.assignf("Audio encryption: {}", value);
    if (!strcmp(tag, "CRM")) id3tag.assignf("Encrypted meta frame: {}", value);
    if (!strcmp(tag, "ETC")) id3tag.assignf("Event timing codes: {}", value);
    if (!strcmp(tag, "EQU")) id3tag.assignf("Equalization: {}", value);
    if (!strcmp(tag, "IPL")) id3tag.assignf("Involved people list: {}", value);
    if (!strcmp(tag, "PIC")) id3tag.assignf("Attached picture: {}", value);
    if (!strcmp(tag, "SLT")) id3tag.assignf("Synchronized lyric/text: {}", value);
    if (!strcmp(tag, "TAL")) id3tag.assignf("Album/Movie/Show title: {}", value);
    if (!strcmp(tag, "TBP")) id3tag.assignf("BPM (Beats Per Minute): {}", value);
    if (!strcmp(tag, "TCM")) id3tag.assignf("Composer: {}", value);
    if (!strcmp(tag, "TCO")) id3tag.assignf("Content type: {}", value);
    if (!strcmp(tag, "TCR")) id3tag.assignf("Copyright message: {}", value);
    if (!strcmp(tag, "TDA")) id3tag.assignf("Date: {}", value);
    if (!strcmp(tag, "TDY")) id3tag.assignf("Playlist delay: {}", value);
    if (!strcmp(tag, "TEN")) id3tag.assignf("Encoded by: {}", value);
    if (!strcmp(tag, "TFT")) id3tag.assignf("File type: {}", value);
    if (!strcmp(tag, "TIM")) id3tag.assignf("Time: {}", value);
    if (!strcmp(tag, "TKE")) id3tag.assignf("Initial key: {}", value);
    if (!strcmp(tag, "TLA")) id3tag.assignf("Language(s): {}", value);
    if (!strcmp(tag, "TLE")) id3tag.assignf("Length: {}", value);
    if (!strcmp(tag, "TMT")) id3tag.assignf("Media type: {}", value);
    if (!strcmp(tag, "TOA")) id3tag.assignf("Original artist(s)/performer(s): {}", value);
    if (!strcmp(tag, "TOF")) id3tag.assignf("Original filename: {}", value);
    if (!strcmp(tag, "TOL")) id3tag.assignf("Original Lyricist(s)/text writer(s): {}", value);
    if (!strcmp(tag, "TOR")) id3tag.assignf("Original release year: {}", value);
    if (!strcmp(tag, "TOT")) id3tag.assignf("Original album/Movie/Show title: {}", value);
    if (!strcmp(tag, "TP1")) id3tag.assignf("Lead artist(s)/Lead performer(s)/Soloist(s)/Performing group: {}", value);
    if (!strcmp(tag, "TP2")) id3tag.assignf("Band/Orchestra/Accompaniment: {}", value);
    if (!strcmp(tag, "TP3")) id3tag.assignf("Conductor/Performer refinement: {}", value);
    if (!strcmp(tag, "TP4")) id3tag.assignf("Interpreted, remixed, or otherwise modified by: {}", value);
    if (!strcmp(tag, "TPA")) id3tag.assignf("Part of a set: {}", value);
    if (!strcmp(tag, "TPB")) id3tag.assignf("Publisher: {}", value);
    if (!strcmp(tag, "TRC")) id3tag.assignf("ISRC (International Standard Recording Code): {}", value);
    if (!strcmp(tag, "TRD")) id3tag.assignf("Recording dates: {}", value);
    if (!strcmp(tag, "TRK")) id3tag.assignf("Track number/Position in set: {}", value);
    if (!strcmp(tag, "TSI")) id3tag.assignf("Size: {}", value);
    if (!strcmp(tag, "TSS")) id3tag.assignf("Software/hardware and settings used for encoding: {}", value);
    if (!strcmp(tag, "TT1")) id3tag.assignf("Content group description: {}", value);
    if (!strcmp(tag, "TT2")) id3tag.assignf("Title/Songname/Content description: {}", value);
    if (!strcmp(tag, "TT3")) id3tag.assignf("Subtitle/Description refinement: {}", value);
    if (!strcmp(tag, "TXT")) id3tag.assignf("Lyricist/text writer: {}", value);
    if (!strcmp(tag, "TXX")) id3tag.assignf("User defined text information frame: {}", value);
    if (!strcmp(tag, "TYE")) id3tag.assignf("Year: {}", value);
    if (!strcmp(tag, "UFI")) id3tag.assignf("Unique file identifier: {}", value);
    if (!strcmp(tag, "ULT")) id3tag.assignf("Unsychronized lyric/text transcription: {}", value);
    if (!strcmp(tag, "WAF")) id3tag.assignf("Official audio file webpage: {}", value);
    if (!strcmp(tag, "WAR")) id3tag.assignf("Official artist/performer webpage: {}", value);
    if (!strcmp(tag, "WAS")) id3tag.assignf("Official audio source webpage: {}", value);
    if (!strcmp(tag, "WCM")) id3tag.assignf("Commercial information: {}", value);
    if (!strcmp(tag, "WCP")) id3tag.assignf("Copyright/Legal information: {}", value);
    if (!strcmp(tag, "WPB")) id3tag.assignf("Publishers official webpage: {}", value);
    if (!strcmp(tag, "WXX")) id3tag.assignf("User defined URL link frame: {}", value);

    // V2.3 V2.4 tags
    if (!strcmp(tag, "COMM")) id3tag.assignf("Comment: {}", value);
    if (!strcmp(tag, "OWNE")) id3tag.assignf("Ownership: {}", value);
    if (!strcmp(tag, "PRIV")) id3tag.assignf("Private: {}", value);
    if (!strcmp(tag, "SYLT")) id3tag.assignf("SynLyrics: {}", value);
    if (!strcmp(tag, "TALB")) id3tag.assignf("Album: {}", value);
    if (!strcmp(tag, "TBPM")) id3tag.assignf("BeatsPerMinute: {}", value);
    if (!strcmp(tag, "TCAT")) id3tag.assignf("PodcastCategory: {}", value);
    if (!strcmp(tag, "TCMP")) id3tag.assignf("Compilation: {}", value);
    if (!strcmp(tag, "TCOM")) id3tag.assignf("Composer: {}", value);
    if (!strcmp(tag, "TCON")) id3tag.assignf("ContentType: {}", value);
    if (!strcmp(tag, "TCOP")) id3tag.assignf("Copyright: {}", value);
    if (!strcmp(tag, "TDAT")) id3tag.assignf("Date: {}", value);
    if (!strcmp(tag, "TDES")) id3tag.assignf("PodcastDescription: {}", value);
    if (!strcmp(tag, "TDOR")) id3tag.assignf("Original Release Year: {}", value);
    if (!strcmp(tag, "TDRC")) id3tag.assignf("Publication date: {}", value);
    if (!strcmp(tag, "TDRL")) id3tag.assignf("ReleaseTime: {}", value);
    if (!strcmp(tag, "TENC")) id3tag.assignf("Encoded by: {}", value);
    if (!strcmp(tag, "TEXT")) {} // id3tag.assignf("Lyricist: {}", value);
    if (!strcmp(tag, "TGID")) id3tag.assignf("PodcastID: {}", value);
    if (!strcmp(tag, "TIME")) id3tag.assignf("Time: {}", value);
    if (!strcmp(tag, "TIT1")) id3tag.assignf("Grouping: {}", value);
    if (!strcmp(tag, "TIT2")) id3tag.assignf("Title: {}", value);
    if (!strcmp(tag, "TIT3")) id3tag.assignf("Subtitle: {}", value);
    if (!strcmp(tag, "TLAN")) id3tag.assignf("Language: {}", value);
    if (!strcmp(tag, "TLEN")) id3tag.assignf("Length (ms): {}", value);
    if (!strcmp(tag, "TMED")) id3tag.assignf("Media: {}", value);
    if (!strcmp(tag, "TOAL")) id3tag.assignf("OriginalAlbum: {}", value);
    if (!strcmp(tag, "TOPE")) id3tag.assignf("OriginalArtist: {}", value);
    if (!strcmp(tag, "TOLY")) id3tag.assignf("OriginalLyricist: {}", value);
    if (!strcmp(tag, "TORY")) id3tag.assignf("OriginalReleaseYear: {}", value);
    if (!strcmp(tag, "TPE1")) id3tag.assignf("Artist: {}", value);
    if (!strcmp(tag, "TPE2")) id3tag.assignf("Band: {}", value);
    if (!strcmp(tag, "TPE3")) id3tag.assignf("Conductor: {}", value);
    if (!strcmp(tag, "TPE4")) id3tag.assignf("InterpretedBy: {}", value);
    if (!strcmp(tag, "TPOS")) id3tag.assignf("PartOfSet: {}", value);
    if (!strcmp(tag, "TPUB")) id3tag.assignf("Publisher: {}", value);
    if (!strcmp(tag, "TRCK")) id3tag.assignf("Track: {}", value);
    if (!strcmp(tag, "TRSN")) id3tag.assignf("InternetRadioStationName: {}", value);
    if (!strcmp(tag, "TSSE")) id3tag.assignf("SettingsForEncoding: {}", value);
    if (!strcmp(tag, "TRDA")) id3tag.assignf("RecordingDates: {}", value);
    if (!strcmp(tag, "TSO2")) id3tag.assignf("AlbumArtistSortOrder: {}", value);
    if (!strcmp(tag, "TSOA")) id3tag.assignf("AlbumSortOrder: {}", value);
    if (!strcmp(tag, "TSOP")) id3tag.assignf("PerformerSortOrder: {}", value);
    if (!strcmp(tag, "TSOC")) id3tag.assignf("ComposerSortOrder: {}", value);
    if (!strcmp(tag, "TSOT")) id3tag.assignf("TitleSortOrder: {}", value);
    if (!strcmp(tag, "TXXX")) id3tag.assignf("UserDefinedText: {}", value);
    if (!strcmp(tag, "TYER")) id3tag.assignf("Year: {}", value);
    if (!strcmp(tag, "USER")) id3tag.assignf("TermsOfUse: {}", value);
    if (!strcmp(tag, "USLT")) id3tag.assignf("Lyrics: {}", value);
    if (!strcmp(tag, "WCOM")) id3tag.assignf("Commercial URL: {}", value);
    if (!strcmp(tag, "WFED")) id3tag.assignf("Podcast URL: {}", value);
    if (!strcmp(tag, "WOAF")) id3tag.assignf("File URL: {}", value);
    if (!strcmp(tag, "WOAR")) id3tag.assignf("OfficialArtistWebpage: {}", value);
    if (!strcmp(tag, "WOAS")) id3tag.assignf("Source URL: {}", value);
    if (!strcmp(tag, "WORS")) id3tag.assignf("InternetRadioStationURL: {}", value);
    if (!strcmp(tag, "WXXX")) id3tag.assignf("User defined URL link frame: {}", value);
    if (!strcmp(tag, "XDOR")) id3tag.assignf("OriginalReleaseTime: {}", value);

    if (!id3tag.valid()) {
        AUDIO_LOG_DEBUG("unknown tag: {}", tag);
        return;
    }

    latinToUTF8(id3tag);

    if (id3tag.contains("?xml")) {
        showstreamtitle(id3tag.get());
        return;
    }

    if (id3tag.starts_with("Grouping")) {
        showstreamtitle(id3tag.get());
        return;
    }
    if (id3tag.strlen()) { info(*this, Audio::evt_id3data, "{}", id3tag.get()); }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::latinToUTF8(ps_ptr<char>& buff, bool UTF8check) {
    // most stations send  strings in UTF-8 but a few sends in latin. To standardize this, all latin strings are
    // converted to UTF-8. If UTF-8 is already present, nothing is done and true is returned.
    // A conversion to UTF-8 extends the string. Therefore it is necessary to know the buffer size. If the converted
    // string does not fit into the buffer, false is returned

    uint16_t pos = 0;
    uint16_t in = 0;
    uint16_t out = 0;
    bool     isUTF8 = true;

    // We cannot detect if a given string (or byte sequence) is a UTF-8 encoded text as for example each and every series
    // of UTF-8 octets is also a valid (if nonsensical) series of Latin-1 (or some other encoding) octets.
    // However not every series of valid Latin-1 octets are valid UTF-8 series. So you can rule out strings that do not conform
    // to the UTF-8 encoding schema:

    if (UTF8check) {
        const size_t strLen = buff.strlen();
        while (pos < strLen) {
            if ((uint8_t)buff[pos] <= 0x7F) { // 0xxxxxxx: ASCII
                pos++;
            } else if ((buff[pos] & 0xE0) == 0xC0) {
                // 110xxxxx 10xxxxxx: 2-byte
                if (pos + 1 >= strLen || (uint8_t)buff[pos] < 0xC2 || ((uint8_t)buff[pos + 1] & 0xC0) != 0x80) {
                    isUTF8 = false;
                    break;
                }
                pos += 2;
            } else if ((buff[pos] & 0xF0) == 0xE0) {
                // 1110xxxx 10xxxxxx 10xxxxxx: 3-byte
                if (pos + 2 >= strLen || ((uint8_t)buff[pos + 1] & 0xC0) != 0x80 || ((uint8_t)buff[pos + 2] & 0xC0) != 0x80) {
                    isUTF8 = false;
                    break;
                }
                if ((uint8_t)buff[pos] == 0xE0 && (uint8_t)buff[pos + 1] < 0xA0) {
                    isUTF8 = false;
                    break;
                } // Overlong
                if ((uint8_t)buff[pos] == 0xED && (uint8_t)buff[pos + 1] >= 0xA0) {
                    isUTF8 = false;
                    break;
                } // UTF-16 surrogate
                pos += 3;
            } else if ((buff[pos] & 0xF8) == 0xF0) {
                // 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx: 4-byte
                if (pos + 3 >= strLen || ((uint8_t)buff[pos + 1] & 0xC0) != 0x80 || ((uint8_t)buff[pos + 2] & 0xC0) != 0x80 || ((uint8_t)buff[pos + 3] & 0xC0) != 0x80) {
                    isUTF8 = false;
                    break;
                }
                if ((uint8_t)buff[pos] == 0xF0 && (uint8_t)buff[pos + 1] < 0x90) {
                    isUTF8 = false;
                    break;
                } // Overlong
                if ((uint8_t)buff[pos] > 0xF4 || ((uint8_t)buff[pos] == 0xF4 && (uint8_t)buff[pos + 1] > 0x8F)) {
                    isUTF8 = false;
                    break;
                } // > U+10FFFF
                pos += 4;
            } else {
                isUTF8 = false;
                break; // Invalid first byte (continuation byte or 0xF8-0xFF)
            }
        }
        if (isUTF8) return; // is UTF-8, do nothing
    }
    ps_ptr<char> iso8859_1;
    iso8859_1.assign(buff.get());

    // Worst-case: all chars are latin1 > 0x7F became 2 Bytes → max length is twice +1
    std::size_t requiredSize = strlen(iso8859_1.get()) * 2 + 1;

    if (buff.size() < requiredSize) {
        buff.realloc(requiredSize);
        if (buff.size() < requiredSize) {
            AUDIO_LOG_ERROR("latinToUTF8: realloc failed (need {} bytes, have {})", requiredSize, buff.size());
            return; // keep original string, avoid buffer overflow
        }
    }

    // coding into UTF-8
    while (iso8859_1[in] != '\0') {
        if (iso8859_1[in] < 0x80) {
            buff[out++] = iso8859_1[in++];
        } else {
            buff[out++] = (0xC0 | (iso8859_1[in] >> 6));
            buff[out++] = (0x80 | (iso8859_1[in] & 0x3F));
            in++;
        }
    }
    buff[out] = '\0';
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::htmlToUTF8(char* str) { // convert HTML to UTF-8

    typedef struct { // --- EntityMap Definition ---
        const char* name;
        uint32_t    codepoint;
    } EntityMap;

    const EntityMap entities[] = {
        {"amp", 0x0026},    // &
        {"lt", 0x003C},     // <
        {"gt", 0x003E},     // >
        {"quot", 0x0022},   // "
        {"apos", 0x0027},   // '
        {"nbsp", 0x00A0},   // non-breaking space
        {"euro", 0x20AC},   // €
        {"copy", 0x00A9},   // ©
        {"reg", 0x00AE},    // ®
        {"trade", 0x2122},  // ™
        {"hellip", 0x2026}, // …
        {"ndash", 0x2013},  // –
        {"mdash", 0x2014},  // —
        {"sect", 0x00A7},   // §
        {"para", 0x00B6}    // ¶
    };

    // --- EntityMap Lookup ---
    auto find_entity = [&](const char* p, uint32_t* codepoint, int* entity_len) {
        for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); i++) {
            const char* name = entities[i].name;
            size_t      len = strlen(name);
            if (strncmp(p + 1, name, len) == 0 && p[len + 1] == ';') {
                *codepoint = entities[i].codepoint;
                *entity_len = (int)(len + 2); // &name;
                return 1;
            }
        }
        return 0;
    };

    auto codepoint_to_utf8 = [&](uint32_t cp, char* dst) { // Convert a Codepoint (Unicode) to UTF-8, writes in DST, there is number of bytes back
        if (cp <= 0x7F) {
            dst[0] = cp;
            return 1;
        } else if (cp <= 0x7FF) {
            dst[0] = 0xC0 | (cp >> 6);
            dst[1] = 0x80 | (cp & 0x3F);
            return 2;
        } else if (cp <= 0xFFFF) {
            dst[0] = 0xE0 | (cp >> 12);
            dst[1] = 0x80 | ((cp >> 6) & 0x3F);
            dst[2] = 0x80 | (cp & 0x3F);
            return 3;
        } else if (cp <= 0x10FFFF) {
            dst[0] = 0xF0 | (cp >> 18);
            dst[1] = 0x80 | ((cp >> 12) & 0x3F);
            dst[2] = 0x80 | ((cp >> 6) & 0x3F);
            dst[3] = 0x80 | (cp & 0x3F);
            return 4;
        }
        return -1; // invalid Codepoint
    };

    char* p = str;
    while (*p != '\0') {
        if (p[0] == '&') {
            uint32_t cp;
            int      consumed;
            if (find_entity(p, &cp, &consumed)) { // looking for entity, such as &copy;
                char utf8[5] = {0};
                int  len = codepoint_to_utf8(cp, utf8);
                if (len > 0) {
                    size_t tail_len = strlen(p + consumed);
                    memmove(p + len, p + consumed, tail_len + 1);
                    memcpy(p, utf8, len);
                    p += len;
                    continue;
                }
            }
        }
        if (p[0] == '&' && p[1] == '#') {
            char*    endptr;
            uint32_t codepoint = strtol(p + 2, &endptr, 10);

            if (*endptr == ';' && codepoint <= 0x10FFFF) {
                char utf8[5] = {0};
                int  utf8_len = codepoint_to_utf8(codepoint, utf8);
                if (utf8_len > 0) {
                    //    size_t entity_len = endptr - p + 1;
                    size_t tail_len = strlen(endptr + 1);

                    // Show residual ring to the left
                    memmove(p + utf8_len, endptr + 1, tail_len + 1); // +1 because of '\0'

                    // Copy UTF-8 characters
                    memcpy(p, utf8, utf8_len);

                    // weiter bei neuem Zeichen
                    p += utf8_len;
                    continue;
                }
            }
        }
        p++;
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
size_t Audio::readAudioHeader(uint32_t bytes) {
    size_t bytesReaded = 0;

    // R476（根治兜底）：按文件真实 magic 纠 codec。有些源既没有正确后缀、
    // Content-Type 又是 audio/octet-stream 之类，光靠 URL/头字段判不全准。
    // 这里在解析头之前先看真实起始字节，认出来了就覆盖 m_codec —— 这样
    // 无论服务器报什么、后缀对不对，都按文件实际格式解码，不再复发。
    // 只在刚开始解析头（m_controlCounter==0）时嗅探一次，不打扰进行中的状态机；
    // 至少要有 12 字节（够判断 ftyp / ID3 / OggS / fLaC / RIFF..WAVE）。
    if (m_controlCounter == 0 && bytes >= 12) {
        const uint8_t* d = InBuff.getReadPtr();
        uint8_t sniff = CODEC_NONE;
        if (d[4] == 'f' && d[5] == 't' && d[6] == 'y' && d[7] == 'p') sniff = CODEC_M4A;   // MP4/M4A: size(4) + "ftyp"
        // 带 ID3 头的 M4A 也存在（m_f_m4aID3dataAreRead），别把已确认的 M4A 降级成 MP3
        else if (m_codec != CODEC_M4A && d[0] == 'I' && d[1] == 'D' && d[2] == '3') sniff = CODEC_MP3;
        // MP3 帧同步必须限定 Layer III（d[1] bit2:1 == 01），否则 AAC 的 ADTS 0xFFF1
        // 会被误判成 MP3 —— (d[1]&0xe6)==0xe2 只匹配 MPEG1/2/2.5 Layer3，排除 ADTS。
        else if (m_codec != CODEC_M4A && d[0] == 0xff && (d[1] & 0xe6) == 0xe2) sniff = CODEC_MP3;
        else if (d[0] == 'f' && d[1] == 'L' && d[2] == 'a' && d[3] == 'C') sniff = CODEC_FLAC;
        else if (d[0] == 'O' && d[1] == 'g' && d[2] == 'g' && d[3] == 'S') sniff = CODEC_OGG;
        else if (d[0] == 'R' && d[1] == 'I' && d[2] == 'F' && d[3] == 'F' &&
                 d[8] == 'W' && d[9] == 'A' && d[10] == 'V' && d[11] == 'E') sniff = CODEC_WAV;
        // R732-P5（只读取证）：真实起始字节。TS 流首字节应为 0x47；AAC ADTS=0xFF/0xF1；MP3=0xFF/0xFB；ID3='I''D''3'
        AUDIO_LOG_WARN("R732-P5 hdrBytes d0={:02X} d1={:02X} d2={:02X} d3={:02X} d4={:02X} sniff={} codec={} ctl={}",
                       d[0], d[1], d[2], d[3], d[4], (int)sniff, (int)m_codec, (int)m_controlCounter);
        if (sniff != CODEC_NONE && sniff != m_codec) {
            AUDIO_LOG_WARN("R476 magic sniff codec {} -> {} (by file header)", (int)m_codec, (int)sniff);
            m_codec = sniff;
            // M4A 需要 Range 会话才能跳尾部读 moov；嗅探出 M4A 时确保开启
            if (m_codec == CODEC_M4A) m_f_m4aRangeSession = true;
        }
    }

    if (m_codec == CODEC_WAV) {
        int res = read_WAV_Header(InBuff.getReadPtr(), bytes);
        if (res >= 0)
            bytesReaded = res;
        else { // error, skip header
            m_controlCounter = 100;
        }
    }
    if (m_codec == CODEC_MP3) {
        int res = read_ID3_Header(InBuff.getReadPtr(), bytes);
        if (res > 0 || m_controlCounter < 100)
            bytesReaded = res;
        else { // error, skip header
            m_controlCounter = 100;
        }
    }
    if (m_codec == CODEC_M4A) {
        int res = read_M4A_Header(InBuff.getReadPtr(), bytes);
        if (res >= 0)
            bytesReaded = res;
        else { // error, skip header
            m_controlCounter = 100;
        }
    }
    if (m_codec == CODEC_AAC) {
        // stream only, no header
        m_audioDataSize = m_audioFileSize;
        m_controlCounter = 100;
    }
    if (m_codec == CODEC_FLAC) {
        int res = read_FLAC_Header(InBuff.getReadPtr(), bytes);
        if (res >= 0)
            bytesReaded = res;
        else { // error
            stopSong();
        }
    }
    if (m_codec == CODEC_OPUS) { m_controlCounter = 100; }
    if (m_codec == CODEC_VORBIS) { m_controlCounter = 100; }
    if (m_codec == CODEC_OGG) { m_controlCounter = 100; }
    if (!isRunning()) {
        AUDIO_LOG_WARN("HDRFAIL invalid bytes={} pos={} size={} codec={} ctl={}",
                       (unsigned)bytes, (unsigned)m_audioFilePosition,
                       (unsigned)m_audioFileSize, (int)m_codec, (int)m_controlCounter);
        AUDIO_LOG_ERROR("Processing stopped due to invalid audio header");
        return 0;
    }
    return bytesReaded;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::read_WAV_Header(uint8_t* data, size_t len) {

    if (m_controlCounter == 0) {
        m_rwh.cs = 0;
        m_rwh.bts = 0;
        m_controlCounter++;
        if ((*data != 'R') || (*(data + 1) != 'I') || (*(data + 2) != 'F') || (*(data + 3) != 'F')) {
            AUDIO_LOG_ERROR("file has no RIFF tag");
            m_rwh.headerSize = 0;
            return -1; // false;
        } else {
            m_rwh.headerSize = 4;
            return 4; // ok
        }
    }

    if (m_controlCounter == 1) {
        m_controlCounter++;
        m_rwh.cs = (uint32_t)(*data + (*(data + 1) << 8) + (*(data + 2) << 16) + (*(data + 3) << 24) - 8);
        m_rwh.headerSize += 4;
        return 4; // ok
    }

    if (m_controlCounter == 2) {
        m_controlCounter++;
        if ((*data != 'W') || (*(data + 1) != 'A') || (*(data + 2) != 'V') || (*(data + 3) != 'E')) {
            AUDIO_LOG_ERROR("format tag is not WAVE");
            return -1; // false;
        } else {
            m_rwh.headerSize += 4;
            return 4;
        }
    }

    if (m_controlCounter == 3) {
        if ((*data == 'f') && (*(data + 1) == 'm') && (*(data + 2) == 't')) {
            m_controlCounter++;
            m_rwh.headerSize += 4;
            return 4;
        } else {
            m_rwh.headerSize += 4;
            return 4;
        }
    }

    if (m_controlCounter == 4) {
        m_controlCounter++;
        m_rwh.cs = (uint32_t)(*data + (*(data + 1) << 8));
        if (m_rwh.cs > 40) return -1; // false, something going wrong
        m_rwh.bts = m_rwh.cs - 16;    // bytes to skip if fmt chunk is >16
        m_rwh.headerSize += 4;
        return 4;
    }

    if (m_controlCounter == 5) {
        m_controlCounter++;
        uint16_t fc = (uint16_t)(*(data + 0) + (*(data + 1) << 8));                                               // Format code
        uint16_t ch = (uint16_t)(*(data + 2) + (*(data + 3) << 8));                                               // Number of interleaved channels
        uint32_t sr = (uint32_t)(*(data + 4) + (*(data + 5) << 8) + (*(data + 6) << 16) + (*(data + 7) << 24));   // Samplerate
        uint32_t dr = (uint32_t)(*(data + 8) + (*(data + 9) << 8) + (*(data + 10) << 16) + (*(data + 11) << 24)); // Datarate
        uint16_t dbs = (uint16_t)(*(data + 12) + (*(data + 13) << 8));                                            // Data block size
        uint16_t bps = (uint16_t)(*(data + 14) + (*(data + 15) << 8));                                            // Bits per sample

        m_rwh.channels = ch;
        m_rwh.sampleRate = sr;
        m_rwh.bitsPerSample = bps;

        info(*this, Audio::evt_info, "FormatCode: {}", fc);
        // info(*this, Audio::evt_info, "Channel: {}", nic);
        // info(*this, Audio::evt_info, "SampleRate (Hz): {}", sr);
        info(*this, Audio::evt_info, "DataRate: {}", dr);
        info(*this, Audio::evt_info, "DataBlockSize: {}", dbs);

        if ((bps != 8) && (bps != 16) && (bps != 24) && (bps != 32)) {
            info(*this, Audio::evt_info, "BitsPerSample is {},  must be 8, 16, 24 or 32", bps);
            stopSong();
            return -1;
        }
        if ((ch != 1) && (ch != 2)) {
            info(*this, Audio::evt_info, "num channels is {},  must be 1 or 2", ch);
            stopSong();
            return -1;
        }
        if (fc != 1) {
            AUDIO_LOG_ERROR("format code is not 1 (PCM)");
            stopSong();
            return -1; // false;
        }
        m_decoder->setRawBlockParams(ch, sr, bps, 0, 0);
        m_nominal_bitrate = ch * sr * bps;
        m_rwh.headerSize += 16;
        return 16; // ok
    }

    if (m_controlCounter == 6) {
        m_controlCounter++;
        m_rwh.headerSize += m_rwh.bts;
        return m_rwh.bts; // skip to data
    }

    if (m_controlCounter == 7) {
        if ((*(data + 0) == 'd') && (*(data + 1) == 'a') && (*(data + 2) == 't') && (*(data + 3) == 'a')) {
            m_controlCounter++;
            //    vTaskDelay(30);
            m_rwh.headerSize += 4;
            return 4;
        } else {
            m_rwh.headerSize++;
            return 1;
        }
    }

    if (m_controlCounter == 8) {
        m_controlCounter++;
        size_t cs = *(data + 0) + (*(data + 1) << 8) + (*(data + 2) << 16) + (*(data + 3) << 24); // read chunkSize
        m_rwh.headerSize += 4;
        if (cs) {
            m_audioDataSize = cs - 44;
        } else { // sometimes there is nothing here
            m_audioDataSize = m_audioFileSize - m_rwh.headerSize;
        }

        m_audio_file_duration = m_audioDataSize / (m_rwh.sampleRate * m_rwh.channels);
        if (m_rwh.bitsPerSample == 16) m_audio_file_duration /= 2;
        // 24bit 漏了：不除 3 的话时长会是实际的 3 倍（133s 的文件显示成 401s）。
        if (m_rwh.bitsPerSample == 24) m_audio_file_duration /= 3;
        if (m_rwh.bitsPerSample == 32) m_audio_file_duration /= 4;
        return 4;
    }
    m_controlCounter = 100; // header succesfully read
    m_audioDataStart = m_rwh.headerSize;
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::read_FLAC_Header(uint8_t* data, size_t len) {

    if (m_rflh.retvalue && m_controlCounter != 0) {
        if (m_rflh.retvalue > len) { // if returnvalue > bufferfillsize
            if (len > InBuff.getMaxBlockSize()) len = InBuff.getMaxBlockSize();
            m_rflh.retvalue -= len; // and wait for more bufferdata
            return len;
        } else {
            size_t tmp = m_rflh.retvalue;
            m_rflh.retvalue = 0;
            return tmp;
        }
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_BEGIN) { // init
        m_rflh.reset();
        m_controlCounter = FLAC_MAGIC;
        m_rflh.picVec.clear();
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_MAGIC) {            /* check MAGIC STRING */
        if (specialIndexOf(data, "OggS", 10) == 0) { // is ogg
            m_rflh.headerSize = 0;
            m_rflh.retvalue = 0;
            m_controlCounter = FLAC_OKAY;
            return 0;
        }
        if (specialIndexOf(data, "fLaC", 10) != 0) {
            if (specialIndexOf(data, "ID3", 10) == 0) { // has ID3 before fLaC
                // Synchsafe-Size
                uint32_t size = (data[6] << 21) | (data[7] << 14) | (data[8] << 7) | data[9];
                size += 10;             // header + body
                m_rflh.retvalue = size; // skip ID3 header + body
                return 0;
            }
            AUDIO_LOG_ERROR("Magic String 'fLaC' not found in header");
            stopSong();
            return -1;
        }

        m_controlCounter = FLAC_MBH; // METADATA_BLOCK_HEADER
        m_rflh.headerSize = 4;
        m_rflh.retvalue = 4;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_MBH) { /* METADATA_BLOCK_HEADER */
        uint8_t blockType = *data;

        if (!m_rflh.f_lastMetaBlock) {
            if ((blockType & 127) == 0) m_controlCounter = FLAC_SINFO;
            if ((blockType & 127) == 1) m_controlCounter = FLAC_PADDING;
            if ((blockType & 127) == 2) m_controlCounter = FLAC_APP;
            if ((blockType & 127) == 3) m_controlCounter = FLAC_SEEK;
            if ((blockType & 127) == 4) m_controlCounter = FLAC_VORBIS;
            if ((blockType & 127) == 5) m_controlCounter = FLAC_CUESHEET;
            if ((blockType & 127) == 6) m_controlCounter = FLAC_PICTURE;
            if ((blockType & 128)) { m_rflh.f_lastMetaBlock = true; }
            m_rflh.headerSize += 1;
            m_rflh.retvalue = 1;
            return 0;
        }

        m_controlCounter = FLAC_OKAY;

        m_audioDataStart = m_rflh.headerSize;
        m_audioDataSize = m_audioFileSize - m_audioDataStart;
        m_decoder->setRawBlockParams(m_rflh.numChannels, m_rflh.sampleRate, m_rflh.bitsPerSample, m_rflh.totalSamplesInStream, (uint32_t)m_audioDataSize);
        if (m_rflh.picLen) {
            size_t pos = m_audioDataStart;
            info(*this, Audio::evt_image, m_rflh.picVec);
        }

        if (m_rflh.duration) {
            m_rflh.nominalBitrate = (m_audioDataSize * 8) / m_rflh.duration;
            m_nominal_bitrate = m_rflh.nominalBitrate;
            m_audio_file_duration = m_rflh.duration;
        }
        m_rflh.retvalue = 0;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_SINFO) { /* Stream info block */
        size_t l = bigEndian(data, 3);
        vTaskDelay(2);
        m_rflh.maxBlockSize = bigEndian(data + 5, 2);
        info(*this, Audio::evt_info, "FLAC maxBlockSize: {}", m_rflh.maxBlockSize);
        vTaskDelay(2);
        m_rflh.maxFrameSize = bigEndian(data + 10, 3);
        if (m_rflh.maxFrameSize) {
            info(*this, Audio::evt_info, "FLAC maxFrameSize: {}", m_rflh.maxFrameSize);
        } else {
            info(*this, Audio::evt_info, "FLAC maxFrameSize: N/A");
        }
        if (m_rflh.maxFrameSize > InBuff.getMaxBlockSize()) {
            AUDIO_LOG_ERROR("FLAC maxFrameSize too large!");
            stopSong();
            return -1;
        }
        vTaskDelay(2);
        uint32_t nextval = bigEndian(data + 13, 3);
        m_rflh.sampleRate = nextval >> 4;
        info(*this, Audio::evt_info, "FLAC sampleRate (Hz): {}", m_rflh.sampleRate);
        vTaskDelay(2);
        m_rflh.numChannels = ((nextval & 0x06) >> 1) + 1;
        info(*this, Audio::evt_info, "FLAC numChannels: {}", m_rflh.numChannels);
        vTaskDelay(2);
        uint8_t bps = (nextval & 0x01) << 4;
        bps += (*(data + 16) >> 4) + 1;
        m_rflh.bitsPerSample = bps;
        if ((bps != 8) && (bps != 16) && (bps != 24)) {
            AUDIO_LOG_ERROR("bits per sample must be 8, 16 or 24, is {}", bps);
            stopSong();
            return -1;
        }
        info(*this, Audio::evt_info, "FLAC bitsPerSample: {}", m_rflh.bitsPerSample);
        m_rflh.totalSamplesInStream = bigEndian(data + 17, 4);
        if (m_rflh.totalSamplesInStream) {
            // info(*this, Audio::evt_info, "total samples in stream: {}", m_rflh.totalSamplesInStream);
            m_total_samples_in_file = m_rflh.totalSamplesInStream;
        } else {
            // info(*this, Audio::evt_info, "total samples in stream: N/A");
        }
        if (bps != 0 && m_rflh.totalSamplesInStream && m_rflh.sampleRate) { m_rflh.duration = m_rflh.totalSamplesInStream / m_rflh.sampleRate; }
        m_controlCounter = FLAC_MBH; // METADATA_BLOCK_HEADER
        m_rflh.retvalue = l + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_PADDING) { /* PADDING */
        size_t l = bigEndian(data, 3);
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = l + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_APP) { /* APPLICATION */
        size_t l = bigEndian(data, 3);
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = l + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_SEEK) { /* SEEKTABLE */
        size_t l = bigEndian(data, 3);
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = l + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_VORBIS) { /* VORBIS COMMENT */ // field names

        auto parse_flac_timestamp = [&](const char* s) {
            if (!s || *s != '[') return -1;
            int mm = 0, ss = 0, hh = 0;
            if (sscanf(s, "[%d:%d.%d]", &mm, &ss, &hh) == 3) { return mm * 60000 + ss * 1000 + hh * 10; }
            return -1;
        };

        ps_ptr<char> vendorString;
        ps_ptr<char> commentString;
        ps_ptr<char> lyricsBuffer;
        size_t       vendorLength = bigEndian(data, 3);
        size_t       idx = 0;
        data += 3;
        idx += 3;
        size_t vendorStringLength = data[0] + (data[1] << 8) + (data[2] << 16) + (data[3] << 24);
        if (vendorStringLength) {
            data += 4;
            idx += 4;
        }
        if (vendorStringLength > 495) vendorStringLength = 495; // guard
        vendorString.assign((const char*)data, vendorStringLength);
        vendorString.insert("VENDOR_STRING: ", 0);
        info(*this, Audio::evt_id3data, "{}", vendorString.get());
        data += vendorStringLength;
        idx += vendorStringLength;
        size_t commentListLength = data[0] + (data[1] << 8) + (data[2] << 16) + (data[3] << 24);
        data += 4;
        idx += 4;

        for (int i = 0; i < commentListLength; i++) {
            (void)i;
            size_t commentLength = data[0] + (data[1] << 8) + (data[2] << 16) + (data[3] << 24);
            data += 4;
            idx += 4;
            if (commentLength) { // guard
                commentString.assign((const char*)data, commentLength);
                if (commentString.starts_with("LYRICS="))
                    lyricsBuffer.clone_from(commentString);
                else
                    info(*this, Audio::evt_id3data, "{}", commentString.get());
            }
            data += commentLength;
            idx += commentLength;
            if (idx > vendorLength + 3) { AUDIO_LOG_ERROR("VORBIS COMMENT section is too long"); }
        }
        ps_ptr<char> tmp;
        ps_ptr<char> timestamp;
        timestamp.alloc(12, "timestamp");
        if (lyricsBuffer.valid()) {
            lyricsBuffer.remove_prefix("LYRICS=");
            idx = 0;
            while (idx < lyricsBuffer.size()) {
                int pos = lyricsBuffer.index_of('\n', idx);
                if (pos == -1) break;
                int len = pos - idx + 1;
                tmp.copy_from(lyricsBuffer.get() + idx, len);
                idx += len;
                if (tmp.ends_with("\n")) tmp.truncate_at('\n');
                // tmp content e.g.: [00:27.07]Jetzt kommt die Zeit
                //                   [00:28.84]Auf die ihr euch freut
                timestamp.copy_from(tmp.get(), 10);

                int ms = parse_flac_timestamp(timestamp.c_get());

                // timestamp.remove_chars("[]:.");
                // timestamp.append("0"); // to ms 0028840
                tmp.remove_before(10, true);
                if (tmp.strlen() > 0) {
                    m_syltLines.push_back(std::move(tmp));
                    m_syltTimeStamp.push_back(ms);
                }
            }
            info(*this, Audio::evt_info, "audiofile contains synchronized lyrics");
            // for(int i = 0; i < m_syltLines.size(); i++){
            //     info(*this, evt_lyrics, "{:07} ms,   {}", m_syltTimeStamp[i], m_syltLines[i].c_get());
            // }
        }
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = vendorLength + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_CUESHEET) { /* CUESHEET */
        size_t l = bigEndian(data, 3);
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = l + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == FLAC_PICTURE) { /* PICTURE */
        m_rflh.picLen = bigEndian(data, 3);
        m_rflh.picPos = m_rflh.headerSize + 3;
        m_rflh.picVec.push_back(m_rflh.picPos);
        m_rflh.picVec.push_back(m_rflh.picLen);
        AUDIO_LOG_DEBUG("FLAC PICTURE, pos {}, size {}", m_rflh.picPos, m_rflh.picLen);
        m_controlCounter = FLAC_MBH;
        m_rflh.retvalue = m_rflh.picLen + 3;
        m_rflh.headerSize += m_rflh.retvalue;
        return 0;
    }
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————

int Audio::read_ID3_Header(uint8_t* data, size_t len) {
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_BEGIN) { /* read ID3 tag and ID3 header size */
        m_controlCounter = MP3_ID3HEADER;
        m_ID3Hdr.reset(); // reset all
        m_ID3Hdr.iBuffSize = 4096;
        m_ID3Hdr.iBuff.alloc(m_ID3Hdr.iBuffSize + 10, "m_ID3Hdr.iBuff");
        memset(m_ID3Hdr.tag, 0, sizeof(m_ID3Hdr.tag));
        return 0;
    }
    if (m_controlCounter == MP3_NEXTID3) {
        m_controlCounter = MP3_ID3HEADER;
        // reset specific
        m_ID3Hdr.id3Size = 0;
        //    m_ID3Hdr.totalId3Size = 0; // if we have more header, id3_1_size + id3_2_size + ....
        m_ID3Hdr.remainingHeaderBytes = 0;
        m_ID3Hdr.v22_tag_length = 0;
        m_ID3Hdr.ID3version = 0;
        m_ID3Hdr.ehsz = 0;
        m_ID3Hdr.framesize = 0;
        m_ID3Hdr.compressed = false;
        m_ID3Hdr.SYLT.size = 0;
        m_ID3Hdr.SYLT.pos = 0;
        m_ID3Hdr.iBuffSize = 4096;
        m_ID3Hdr.iBuff.alloc(m_ID3Hdr.iBuffSize + 10, "m_ID3Hdr.iBuff");
        memset(m_ID3Hdr.tag, 0, sizeof(m_ID3Hdr.tag));
        return 0;
    }

    if (m_controlCounter == MP3_ID3HEADER) {
        m_controlCounter = MP3_EXTHEADER;
        int retval = 0;
        if (!m_f_m3u8data) info(*this, Audio::evt_info, "File-Size: {}", m_audioFileSize);

        m_ID3Hdr.remainingHeaderBytes = 0;
        m_ID3Hdr.ehsz = 0;
        if (specialIndexOf(data, "ID3", 4) != 0) { // ID3 not found
            if (!m_f_m3u8data) { info(*this, Audio::evt_info, "file has no ID3 tag, skip metadata"); }
            m_audioDataSize = m_audioFileSize;
            // if(!m_f_m3u8data) info(*this, Audio::evt_info, "Audio-Length: {}", m_audioDataSize);
            m_controlCounter = MP3_XING; // have xing?
            return 0;                    // error, no ID3 signature found
        }
        m_ID3Hdr.ID3version = *(data + 3);
        switch (m_ID3Hdr.ID3version) {
            case 2:
                m_f_unsync = (*(data + 5) & 0x80);
                m_f_exthdr = false;
                break;
            case 3:
            case 4:
                m_f_unsync = (*(data + 5) & 0x80); // bit7
                m_f_exthdr = (*(data + 5) & 0x40); // bit6 extended header
                break;
        };
        m_ID3Hdr.id3Size = bigEndian(data + 6, 4, 7); //  ID3v2 size  4 * %0xxxxxxx (shift left seven times!!)
        m_ID3Hdr.id3Size += 10;

        retval = 10;

        // Every read from now may be unsync'd
        if (!m_f_m3u8data) info(*this, Audio::evt_info, "ID3 framesSize: {}", m_ID3Hdr.id3Size);
        if (!m_f_m3u8data) info(*this, Audio::evt_info, "ID3 version: 2.{}", m_ID3Hdr.ID3version);

        if (m_ID3Hdr.ID3version == 2) { m_controlCounter = MP3_ID3V22; }
        m_ID3Hdr.remainingHeaderBytes = m_ID3Hdr.id3Size;
        m_ID3Size = m_ID3Hdr.id3Size;
        m_ID3Hdr.remainingHeaderBytes -= 10;

        if (m_f_exthdr) {
            m_ID3Hdr.ehsz = bigEndian(data + 10, 4, 7); // syncSave
            info(*this, Audio::evt_info, "ID3 extended header, size: {}", m_ID3Hdr.ehsz);
            m_ID3Hdr.ehsz -= 4;
            m_ID3Hdr.remainingHeaderBytes -= 4;
            m_ID3Hdr.id3Size += 4;
            retval += 4;
        }
        // B计划 (R165 治本, R420 取消阈值, R433 播客移出): 本地文件(SMB/SD)
        // = AUDIO_LOCALFILE 带 ID3 标签时直接 seek 跳过整个标签,避免状态机逐帧
        // 解析时每步都等一次慢速 SMB 读。R420 实测 "舒缓小雨声助眠入睡.mp3"
        // 的 ID3 仅 173B 但要逐帧走 17 步(ahCalls=17),首声被拖到 19s。
        // R433: 播客(ST_WEBFILE)移出本捷径——日志 captures/lane-bug-20261207-213703
        // 证实 audioFileSeek 对播客走 httpRange 会断掉整条连接重建:首声 45s、
        // newInBuffStart 因 m_controlCounter!=100 返回 -1(timeOffset not possible)、
        // 续播位置丢失→断流重连5次失败→IDLE不能播。播客恢复原来的"读掉不解析"
        // 路径:ID3/封面数据顺序读过但不发 evt_image,ats-mini 不消费该事件,
        // 封面照样不显示(规则29满足),且不重建流、不破坏续播。
        // 镜像 read_M4A_Header 已验证的 audioFileSeek + InBuff.reset + return 0 模式;
        // m_controlCounter 交给 MP3_XING 段累加 m_audioDataStart 并找同步字,状态与正常流程一致。
        if (m_dataMode == AUDIO_LOCALFILE && m_ID3Hdr.id3Size > 10) {
            AUDIO_LOG_WARN("ID3 skip seek {}B -> audio start (mode={} stream={})",
                           (unsigned)m_ID3Hdr.id3Size, m_dataMode, (int)m_streamType);
            if (audioFileSeek(m_ID3Hdr.id3Size) >= 0) {
                InBuff.reset();
                m_ID3Hdr.remainingHeaderBytes = 0;
                m_controlCounter = MP3_XING;
                return 0;
            }
        }
        return retval;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_EXTHEADER) { // skip extended header if exists
        if (m_ID3Hdr.ehsz > len) {
            m_ID3Hdr.ehsz -= len;
            m_ID3Hdr.remainingHeaderBytes -= len;
            return len;
        } // Throw it away
        else {
            m_controlCounter = MP3_ID3FRAME;
            m_ID3Hdr.remainingHeaderBytes -= m_ID3Hdr.ehsz;
            return m_ID3Hdr.ehsz;
        } // Throw it away
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_ID3FRAME) { // read a ID3 frame, get the tag
        if (m_ID3Hdr.remainingHeaderBytes == 0) {
            m_controlCounter = MP3_XING;
            return 0;
        }
        m_controlCounter = MP3_FRAMESIZE;
        m_ID3Hdr.frameid[0] = *(data + 0);
        m_ID3Hdr.frameid[1] = *(data + 1);
        m_ID3Hdr.frameid[2] = *(data + 2);
        m_ID3Hdr.frameid[3] = *(data + 3);
        m_ID3Hdr.frameid[4] = 0;
        for (uint8_t i = 0; i < 4; i++) m_ID3Hdr.tag[i] = m_ID3Hdr.frameid[i]; // tag = frameid
        if (m_ID3Hdr.frameid[0] == 0 && m_ID3Hdr.frameid[1] == 0 && m_ID3Hdr.frameid[2] == 0 && m_ID3Hdr.frameid[3] == 0) {
            // We're in padding
            m_controlCounter = MP3_LASTFRAMES; // all ID3 metadata processed
        }
        m_ID3Hdr.remainingHeaderBytes -= 4;
        return 4;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_FRAMESIZE) { // get the frame size
        m_controlCounter = MP3_TAG;

        if (m_ID3Hdr.ID3version == 4) {
            m_ID3Hdr.framesize = bigEndian(data, 4, 7); // << 7
        } else {
            m_ID3Hdr.framesize = bigEndian(data, 4); // << 8
        }

        uint8_t frameFlag_0 = *(data + 4);
        uint8_t frameFlag_1 = *(data + 5);
        (void)frameFlag_0;
        m_ID3Hdr.compressed = frameFlag_1 & 0x80; // Frame is compressed using [#ZLIB zlib] with 4 bytes for 'decompressed
        uint32_t decompsize = 0;
        if (m_ID3Hdr.compressed) {
            // AUDIO_LOG_INFO("iscompressed");
            decompsize = bigEndian(data + 6, 4);
            (void)decompsize;
            // AUDIO_LOG_INFO("decompsize={}", decompsize);
            m_ID3Hdr.remainingHeaderBytes -= 6 + 4;
            return 6 + 4;
        }
        m_ID3Hdr.remainingHeaderBytes -= 6;
        return 6;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_SKIP) { // If the frame is larger than m_ID3Hdr.framesize, skip the rest
        if (m_ID3Hdr.framesize > len) {
            m_ID3Hdr.framesize -= len;
            m_ID3Hdr.remainingHeaderBytes -= len;
            return len;
        } else {
            m_controlCounter = MP3_ID3FRAME; // check next frame
            m_ID3Hdr.remainingHeaderBytes -= m_ID3Hdr.framesize;
            return m_ID3Hdr.framesize;
        }
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_TAG) { // Read the value
        m_controlCounter = MP3_SKIP;   // only read 256 bytes

        uint8_t textEncodingByte = *(data + 0); // ID3v2 Text-Encoding-Byte
        // $00 – ISO-8859-1 (LATIN-1, Identical to ASCII for values smaller than 0x80).
        // $01 – UCS-2 encoded Unicode with BOM (Byte Order Mark), in ID3v2.2 and ID3v2.3.
        // $02 – UTF-16BE encoded Unicode without BOM (Byte Order Mark) , in ID3v2.4.
        // $03 – UTF-8 encoded Unicode, in ID3v2.4.

        if (startsWith(m_ID3Hdr.tag, "APIC")) { // a image embedded in file, passing it to external function
            m_ID3Hdr.APIC_vec.push_back(m_ID3Hdr.totalId3Size + m_ID3Hdr.id3Size - m_ID3Hdr.remainingHeaderBytes);
            m_ID3Hdr.APIC_vec.push_back(m_ID3Hdr.framesize);
            AUDIO_LOG_DEBUG("APIC_pos {}, APIC_size {}", m_ID3Hdr.APIC_vec[2 * m_ID3Hdr.numID3Header], m_ID3Hdr.APIC_vec[2 * m_ID3Hdr.numID3Header + 1]);
            return 0;
        }

        if (startsWith(m_ID3Hdr.tag, "SYLT") || startsWith(m_ID3Hdr.tag, "USLT")) { // any lyrics embedded in file, passing it to external function
            m_controlCounter = MP3_SYLT;
            return 0;
        }

        if ( // proprietary not standard information
            startsWith(m_ID3Hdr.tag, "PRIV")) {
            ; // AUDIO_LOG_ERROR("PRIV");
            return 0;
        }
        if (startsWith(m_ID3Hdr.tag, "TSIZ") || startsWith(m_ID3Hdr.tag, "XTRA")) { // tag with invalid length, skip everything and find the first sync word
            m_ID3Hdr.framesize = 0;
            size_t tmp = m_ID3Hdr.remainingHeaderBytes;
            m_ID3Hdr.remainingHeaderBytes = 0;
            return tmp;
        }

        if (m_ID3Hdr.framesize == 0) return 0;

        ps_ptr<char> tmp;
        tmp.set_name("tmp");
        ps_ptr<char> content_descriptor;
        content_descriptor.set_name("content_descriptor");
        size_t   fs = m_ID3Hdr.framesize; // fs = size of the frame data field as read from header
        size_t   bytesToCopy = fs;
        size_t   textDataLength = 0;
        uint16_t idx = 0;

        if (bytesToCopy >= m_ID3Hdr.iBuffSize) { bytesToCopy = m_ID3Hdr.iBuffSize - 1; } // make sure a zero terminator fits
        if (bytesToCopy > 0) { textDataLength = bytesToCopy - 1; }                       // Only if there are data that we can shorten
        for (int i = 0; i < textDataLength; i++) {
            m_ID3Hdr.iBuff[i] = *(data + i + 1); // Skipped the first byte (Encoding)
        }

        if (textEncodingByte == 1 || textEncodingByte == 2) { // is UTF-16LE or UTF-16BE
            m_ID3Hdr.iBuff[textDataLength] = 0;               // UTF-16: set double zero terminator
            m_ID3Hdr.iBuff[textDataLength + 1] = 0;           // second '\0' for UTF-16
        } else {
            m_ID3Hdr.iBuff[textDataLength] = 0; // only one '\0' for ISO-8859-1 or UTF-8
        }

        m_ID3Hdr.framesize -= fs;

        uint16_t dataLength = fs - 1;
        bool     isBigEndian = (textEncodingByte == 2);

        char encodingTab[4][12] = {"ISO-8859-1", "UTF-16", "UTF-16BE", "UTF-8"};

        if (startsWith(m_ID3Hdr.tag, "COMM")) { // language code
            m_ID3Hdr.lang[0] = m_ID3Hdr.iBuff[0];
            m_ID3Hdr.lang[1] = m_ID3Hdr.iBuff[1];
            m_ID3Hdr.lang[2] = m_ID3Hdr.iBuff[2];
            m_ID3Hdr.lang[3] = '\0';

            idx = 4;
            if (textEncodingByte == 1 || textEncodingByte == 2) idx++;

            uint16_t cd_len = 0;
            if (textEncodingByte == 0)
                cd_len = 1 + content_descriptor.copy_from_iso8859_1(m_ID3Hdr.iBuff.get() + idx); // iso8859_1
            else if (textEncodingByte == 3)
                cd_len = 1 + content_descriptor.copy_from(m_ID3Hdr.iBuff.get() + idx); // utf-8
            else
                cd_len = 2 + content_descriptor.copy_from_utf16(m_ID3Hdr.iBuff.get() + idx, isBigEndian); // utf-16
            if (cd_len > 2) info(*this, Audio::evt_info, "Comment: text encoding; {}, language {}, content_descriptor: {}", encodingTab[textEncodingByte], m_ID3Hdr.lang, content_descriptor.c_get());

            idx += cd_len;
            // AUDIO_LOG_INFO("Tag: {}, Length: {}, Format: {}", m_ID3Hdr.tag, textDataLength, encodingTab[textEncodingByte]);
        } else {
            if (textEncodingByte == 0) {
                tmp.copy_from_iso8859_1(m_ID3Hdr.iBuff.get() + idx);
            } // ISO-8859-1
            else if (textEncodingByte == 1 || textEncodingByte == 2) {
                tmp.copy_from_utf16(m_ID3Hdr.iBuff.get() + idx, isBigEndian);
            } // UTF-16LE oder UTF-16BE
            else if (textEncodingByte == 3) {
                tmp.copy_from(m_ID3Hdr.iBuff.get() + idx);
            } // UTF-8 copy directly because no conversion is necessary
        }
        showID3Tag(m_ID3Hdr.tag, tmp.c_get());
        m_ID3Hdr.remainingHeaderBytes -= fs;
        return fs;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_SYLT) { // SYLT
        m_controlCounter = MP3_SKIP;
        if (m_dataMode == AUDIO_LOCALFILE || (m_streamType == ST_WEBFILE)) {
            ps_ptr<char> tmp;
            ps_ptr<char> content_descriptor;
            ps_ptr<char> syltBuff;
            bool         isBigEndian = true;
            int          idx = 0;
            m_ID3Hdr.SYLT.pos = m_ID3Hdr.id3Size - m_ID3Hdr.remainingHeaderBytes;
            m_ID3Hdr.SYLT.size = m_ID3Hdr.framesize;
            if (m_ID3Hdr.SYLT.size > len) return 0; // not enough data buffered yet, wait for more
            syltBuff.copy_from(data, m_ID3Hdr.SYLT.size);
            m_ID3Hdr.SYLT.text_encoding = syltBuff[0]; // 0=ISO-8859-1, 1=UTF-16, 2=UTF-16BE, 3=UTF-8
            if (m_ID3Hdr.SYLT.text_encoding == 1) isBigEndian = false;
            if (m_ID3Hdr.SYLT.text_encoding > 3) {
                AUDIO_LOG_ERROR("unknown text encoding: {}", m_ID3Hdr.SYLT.text_encoding);
                m_ID3Hdr.SYLT.text_encoding = 0;
            }
            char encodingTab[4][12] = {"ISO-8859-1", "UTF-16", "UTF-16BE", "UTF-8"};
            memcpy(m_ID3Hdr.SYLT.lang, syltBuff.get() + 1, 3);
            m_ID3Hdr.SYLT.lang[3] = '\0';
            info(*this, Audio::evt_info, "Lyrics: text_encoding: {}, language: {}, size {}", encodingTab[m_ID3Hdr.SYLT.text_encoding], m_ID3Hdr.SYLT.lang, m_ID3Hdr.SYLT.size);
            m_ID3Hdr.SYLT.time_stamp_format = syltBuff[4];
            m_ID3Hdr.SYLT.content_type = syltBuff[5];
            idx = 6;
            uint16_t cd_len = 0;
            if (m_ID3Hdr.SYLT.text_encoding == 0)
                cd_len = 1 + content_descriptor.copy_from_iso8859_1(syltBuff.get() + idx); // iso8859_1
            else if (m_ID3Hdr.SYLT.text_encoding == 3)
                cd_len = 1 + content_descriptor.copy_from(syltBuff.get() + idx); // utf-8
            else
                cd_len = 2 + content_descriptor.copy_from_utf16(syltBuff.get() + idx, isBigEndian); // utf-16
            if (cd_len > 2) info(*this, Audio::evt_info, "Lyrics: content_descriptor: {}", content_descriptor.c_get());

            idx += cd_len;
            while (idx < m_ID3Hdr.SYLT.size) {
                if (m_ID3Hdr.SYLT.text_encoding == 0)
                    idx += 1 + tmp.copy_from_iso8859_1(syltBuff.get() + idx); // ISO8859_1
                else if (m_ID3Hdr.SYLT.text_encoding == 3)
                    idx += 1 + tmp.copy_from(syltBuff.get() + idx); // UTF-8
                else
                    idx += 2 + tmp.copy_from_utf16(syltBuff.get() + idx, isBigEndian); // UTF-16LE, UTF-16BE

                if (idx + 4 <= m_ID3Hdr.SYLT.size) {
                    if (tmp.starts_with("\n")) { tmp.remove_before(1); }
                    uint32_t timestamp = bigEndian((uint8_t*)syltBuff.get() + idx, 4);
                    m_syltLines.push_back(std::move(tmp));
                    m_syltTimeStamp.push_back(timestamp);
                }
                idx += 4;
            }
            info(*this, Audio::evt_info, "audiofile contains synchronized lyrics");
            // for(int i = 0; i < m_syltLines.size(); i++){
            //     info(*this, evt_lyrics, "{:07} ms,   {}", m_syltTimeStamp[i], m_syltLines[i].c_get());
            // }
        }
        return 0;
    }

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

    // --- section V2.2 only , higher Vers above ----
    // see https://mutagen-specs.readthedocs.io/en/latest/id3/id3v2.2.html
    if (m_controlCounter == MP3_ID3V22) { // frames in V2.2, 3bytes identifier, 3bytes size descriptor

        if (m_ID3Hdr.v22_tag_length > 0) {
            if (m_ID3Hdr.v22_tag_length > len) {
                m_ID3Hdr.v22_tag_length -= len;
                return len;
            } // Throw it away
            else {
                uint32_t t = m_ID3Hdr.v22_tag_length;
                m_ID3Hdr.v22_tag_length = 0;
                return t;
            } // Throw it away
        }

        if (m_ID3Hdr.remainingHeaderBytes == 0) {
            m_controlCounter = MP3_LASTFRAMES;
            return 0;
        }

        ps_ptr<char> tag;
        tag.set_name("tag");
        ps_ptr<char> value;
        value.set_name("value");
        if (data[0] == 0) { // we are in padding
            m_controlCounter = MP3_LASTFRAMES;
            uint16_t padding = m_ID3Hdr.remainingHeaderBytes;
            m_ID3Hdr.remainingHeaderBytes = 0;
            return padding;
        }
        tag.copy_from(data, 3);
        m_ID3Hdr.v22_tag_length = bigEndian(data + 3, 3) + 6;
        value.copy_from(data + 7, min(m_ID3Hdr.v22_tag_length - 7, (size_t)1024));

        if (tag.starts_with("PIC")) { // image embedded in header
            size_t   pic_len = bigEndian(data + 3, 3);
            uint32_t pic_start = m_ID3Hdr.totalId3Size + m_ID3Hdr.id3Size - m_ID3Hdr.remainingHeaderBytes;

            m_ID3Hdr.APIC_vec.push_back(pic_start + 6);
            m_ID3Hdr.APIC_vec.push_back(pic_len);
        } else if (startsWith(m_ID3Hdr.tag, "SLT")) { // lyrics embedded in header
            if (m_dataMode == AUDIO_LOCALFILE) {

                ps_ptr<char> tmp;
                ps_ptr<char> content_descriptor;
                ps_ptr<char> syltBuff;
                bool         isBigEndian = true;
                int          idx = 0;

                m_ID3Hdr.SYLT.pos = m_ID3Hdr.id3Size - m_ID3Hdr.remainingHeaderBytes;
                m_ID3Hdr.SYLT.size = m_ID3Hdr.v22_tag_length;
                if (m_ID3Hdr.SYLT.size > len) return 0; // not enough data buffered yet, wait for more
                syltBuff.copy_from(data, m_ID3Hdr.SYLT.size);
                m_ID3Hdr.SYLT.text_encoding = syltBuff[0];
                memcpy(m_ID3Hdr.SYLT.lang, syltBuff.get() + 1, 3);
                m_ID3Hdr.SYLT.lang[3] = '\0';
                info(*this, Audio::evt_info, "Lyrics: text_encoding: {}, language: {}, size {}",
                     m_ID3Hdr.SYLT.text_encoding == 0   ? "ASCII"
                     : m_ID3Hdr.SYLT.text_encoding == 3 ? "UTF-8"
                                                        : "?",
                     m_ID3Hdr.SYLT.lang, m_ID3Hdr.SYLT.size);
                m_ID3Hdr.SYLT.time_stamp_format = syltBuff[4];
                m_ID3Hdr.SYLT.content_type = syltBuff[5];

                idx = 6;

                size_t descLen = 0;
                if (m_ID3Hdr.SYLT.text_encoding == 0 || m_ID3Hdr.SYLT.text_encoding == 3) { // utf-8
                    descLen = content_descriptor.copy_from(syltBuff.get() + idx);
                } else { // utf-16
                    descLen = content_descriptor.copy_from_utf16(syltBuff.get() + idx, isBigEndian);
                }
                if (descLen > 2) info(*this, Audio::evt_info, "Lyrics: content_descriptor: {}", content_descriptor.c_get());
                idx += descLen;

                while (idx < m_ID3Hdr.SYLT.size) {
                    // UTF-16LE, UTF-16BE
                    if (m_ID3Hdr.SYLT.text_encoding == 1 || m_ID3Hdr.SYLT.text_encoding == 2) {
                        idx += tmp.copy_from_utf16(syltBuff.get() + idx, isBigEndian);
                    } else {
                        // ISO-8859-1 / UTF-8
                        idx += tmp.copy_from(syltBuff.get() + idx);
                    }
                    if (idx + 4 <= m_ID3Hdr.SYLT.size) {
                        if (tmp.starts_with("\n")) tmp.remove_before(1);
                        uint32_t timestamp = bigEndian((uint8_t*)syltBuff.get() + idx, 4);
                        m_syltLines.push_back(std::move(tmp));
                        m_syltTimeStamp.push_back(timestamp);
                    }

                    idx += 4;
                }
                info(*this, Audio::evt_info, "audiofile contains synchronized lyrics");
                // for(int i = 0; i < m_syltLines.size(); i++){
                //     info(*this, evt_lyrics, "{:07} ms,   {}", m_syltTimeStamp[i], m_syltLines[i].c_get());
                // }
            }
        } else {
            showID3Tag(tag.c_get(), value.c_get());
        }

        m_ID3Hdr.remainingHeaderBytes -= m_ID3Hdr.v22_tag_length;

        return 0;
    }
    // -- end section V2.2 -----------

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_LASTFRAMES) { // skip all ID3 metadata (mostly spaces)
        if (m_ID3Hdr.remainingHeaderBytes > len) {
            m_ID3Hdr.remainingHeaderBytes -= len;
            return len;
        } // Throw it away
        else {
            m_controlCounter = MP3_XING;
            return m_ID3Hdr.remainingHeaderBytes;
        } // Throw it away
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == MP3_XING) { //  exist another ID3tag?

        static const int samplerate_table[4][3] = {
            {11025, 12000, 8000},  // MPEG 2.5
            {0, 0, 0},             // reserved
            {22050, 24000, 16000}, // MPEG 2
            {44100, 48000, 32000}  // MPEG 1
        };

        static const int samples_per_frame[4][4] = {// layer:   0    1      2      3
                                                    /* V2.5 */ {0, 576, 1152, 384},
                                                    /* res. */ {0, 0, 0, 0},
                                                    /* V2   */ {0, 576, 1152, 384},
                                                    /* V1   */ {0, 1152, 1152, 384}};

        m_audioDataStart += m_ID3Hdr.id3Size;
        m_ID3Hdr.totalId3Size += m_ID3Hdr.id3Size;
        m_ID3Hdr.id3Size = 0;

        if ((*(data + 0) == 'I') && (*(data + 1) == 'D') && (*(data + 2) == '3')) {
            m_controlCounter = MP3_NEXTID3;
            m_ID3Hdr.numID3Header++;
            return 0;
        } else {
            // padding after ID3 body?
            size_t padding_counter = 0;
            while (padding_counter < len && data[padding_counter] == 0) { // big padding can have more rounds
                padding_counter++;
                m_audioDataStart++;
                m_audioDataSize--;
            }
            if (padding_counter) return padding_counter;

            m_controlCounter = MP3_OKAY; // 100 -> ok
            m_audioDataSize = m_audioFileSize - m_audioDataStart;

            uint32_t hdr = bigEndian(data, 4);
            if ((hdr & 0xFFE00000) != 0xFFE00000) AUDIO_LOG_ERROR("Syncword not found"); // check sync
            int versionID = (hdr >> 19) & 0x3;                                           // 0=MPEG2.5, 2=MPEG2, 3=MPEG1
            int layerIndex = (hdr >> 17) & 0x3;                                          // 1=Layer3
            int bitrateIdx = (hdr >> 12) & 0xF;
            int samplerateIdx = (hdr >> 10) & 0x3;
            int mode = (hdr >> 6) & 0x3; // 0=stereo,3=mono
            int samplerate = samplerate_table[versionID][samplerateIdx];
            int spf = samples_per_frame[versionID][layerIndex];
            AUDIO_LOG_DEBUG("spf {}, versionID {}, layerIndex {}", spf, versionID, layerIndex);

            // Xing or Info Header present?
            int8_t mp3_xing = specialIndexOf(data, "Xing", 50); // VBR
            int8_t mp3_info = specialIndexOf(data, "Info", 50); // CBR

            uint8_t xingPos = 0;
            if (mp3_xing > 0) xingPos = mp3_xing;
            if (mp3_info > 0) xingPos = mp3_info;

            if (xingPos > 0 && layerIndex == 1) { // layer III only
                uint32_t frames = bigEndian(data + xingPos + 8, 4);
                AUDIO_LOG_DEBUG("frames {}", frames);
                uint32_t bytes = bigEndian(data + xingPos + 12, 4);
                AUDIO_LOG_DEBUG("bytes {}", bytes);
                m_audio_file_duration = (static_cast<uint64_t>(frames) * spf) / samplerate; // may be 0 (if duration < 1s)
                if (m_audio_file_duration) m_nominal_bitrate = (static_cast<uint64_t>(bytes) * 8) / m_audio_file_duration;
                m_total_samples_in_file = m_audio_file_duration * samplerate;
            }

            if (m_nominal_bitrate == 0 && layerIndex == 1) { // no Xing/Info, Layer III
                uint64_t totalBytes = 0;
                uint64_t totalSamples = 0;
                size_t   pos = 0;
                int      frameCount = 0;

                while (pos + 4 <= len) {
                    uint32_t h = bigEndian(data + pos, 4);

                    if ((h & 0xFFE00000) != 0xFFE00000) break; // check sync

                    int ver = (h >> 19) & 0x3;
                    int layer = (h >> 17) & 0x3;
                    int brIdx = (h >> 12) & 0xF;
                    int srIdx = (h >> 10) & 0x3;
                    int padding = (h >> 9) & 0x1;

                    if (layer != 1 || brIdx == 0 || brIdx == 15 || srIdx == 3) break;

                    int sr = samplerate_table[ver][srIdx];
                    int samples = samples_per_frame[ver][layer];

                    uint32_t bitrate;

                    if (ver == 3) { // MPEG1
                        static constexpr uint16_t brTable[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
                        bitrate = brTable[brIdx];
                    } else { // MPEG2 / MPEG2.5
                        static constexpr uint16_t brTable[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
                        bitrate = brTable[brIdx];
                    }

                    uint32_t frameSize; // Frame size in bytes

                    if (ver == 3) { // MPEG1 Layer III
                        frameSize = (144000ULL * bitrate) / sr + padding;
                    } else { // MPEG2/2.5 Layer III
                        frameSize = (72000ULL * bitrate) / sr + padding;
                    }

                    if (frameSize < 4 || pos + frameSize > len) break;

                    totalBytes += frameSize;
                    totalSamples += samples;
                    frameCount++;
                    pos += frameSize;
                }

                if (frameCount > 0 && totalSamples > 0) {
                    if (totalSamples) m_nominal_bitrate = (totalBytes * 8ULL * samplerate) / totalSamples;
                    if (m_nominal_bitrate) m_audio_file_duration = (static_cast<uint64_t>(m_audioDataSize) * 8ULL) / (static_cast<uint64_t>(m_nominal_bitrate));
                    m_total_samples_in_file = m_audio_file_duration * samplerate;
                    AUDIO_LOG_DEBUG("MP3 frame analysis: {} frames, {} bytes, bitrate {} bit/s, duration {} s", frameCount, totalBytes, m_nominal_bitrate, m_audio_file_duration);
                }
            }

            if (m_ID3Hdr.APIC_vec.size()) { // if we have a APIC
                info(*this, Audio::evt_image, m_ID3Hdr.APIC_vec);
                m_ID3Hdr.APIC_vec.clear();
                AUDIO_LOG_DEBUG("m_ID3Hdr.totalId3Size {}, m_audioDataStart {}", m_ID3Hdr.totalId3Size, m_audioDataStart);
                if (m_ID3Hdr.totalId3Size != m_audioDataStart) audioFileSeek(m_audioDataStart);
            }
            m_ID3Hdr.numID3Header = 0;
            m_ID3Hdr.totalId3Size = 0;
            m_ID3Hdr.iBuff.reset();
            return 0;
        }
    }
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// HE-AAC detection from the AudioSpecificConfig (esds DecoderSpecificInfo):
// an explicit SBR/PS object type, or the later 0x2B7 sync extension that
// announces SBR/PS. Those streams keep an AAC-LC core at half the sample rate,
// which the helix decoder cannot turn into audio.
static bool ascHasSbr(const uint8_t* asc, int len) {
    if (!asc || len < 2) return false;
    int bitPos = 0;
    auto bits = [&](int n) -> uint32_t {
        uint32_t v = 0;
        for (int i = 0; i < n; i++) {
            int b = bitPos >> 3;
            v = (v << 1) | (b < len ? ((asc[b] >> (7 - (bitPos & 7))) & 1) : 0);
            bitPos++;
        }
        return v;
    };
    int aot = bits(5);
    if (aot == 31) bits(6);                  // escape object type
    if (bits(4) == 0xF) bits(24);            // explicit sample rate
    bits(4);                                 // channel configuration
    if (aot == 5 || aot == 29) return true;  // explicit SBR / PS
    bits(3);                                 // GASpecificConfig flags
    if (bitPos + 16 <= len * 8 && bits(11) == 0x2B7) {
        int ext = bits(5);
        // A sync extension alone is not proof: encoders also announce SBR with
        // sbrPresentFlag = 0 for a plain AAC-LC stream.
        if (ext == 5) return bits(1) != 0;   // sbrPresentFlag
        if (ext == 29) return bits(1) != 0;  // psPresentFlag
    }
    return false;
}

// R209: ISO/IEC 14496-1 descriptors use an "expandable" size: a tag byte
// followed by 1..4 bytes, bit7 = 1 means "more size bytes follow". The old
// esds parser only matched the 4-byte extended form (\x80\x80\x80) and then
// assumed the payload started at tag+5, so perfectly legal short-form
// descriptors such as `05 05 13 90 56 E5 A0` lost their ASC and HE-AAC
// streams were decoded as plain AAC-LC.
// Returns the payload offset (after tag+size) and writes the payload byte
// count to *dataLen. Returns -1 when the descriptor is absent/truncated.
static int32_t findMp4Desc(const uint8_t* buf, int32_t len, uint8_t tag,
                           int32_t* dataLen)
{
    if (!buf || !dataLen || len < 2) return -1;
    *dataLen = 0;
    for (int32_t i = 0; i < len - 1; ++i) {
        if (buf[i] != tag) continue;
        int32_t p = i + 1;
        uint32_t size = 0;
        int bytes = 0;
        bool more = false;
        while (p < len && bytes < 4) {
            const uint8_t b = buf[p++];
            ++bytes;
            size = (size << 7) | (uint32_t)(b & 0x7Fu);
            if ((b & 0x80u) == 0) { more = false; break; }
            more = true;
        }
        if (more || bytes == 0) continue;              // truncated / malformed
        if (size == 0 || size > (uint32_t)(len - p)) continue; // empty / overrun
        *dataLen = (int32_t)size;
        return p;                                      // payload starts here
    }
    return -1;
}

int Audio::read_M4A_Header(uint8_t* data, size_t len) {
    bool         atom_struct = false;
    ps_ptr<char> atom_name;
    ps_ptr<char> atom_size;
    uint32_t     idx = 0;

    /*
         ftyp
           | - moov  -> trak -> ... -> mp4a contains raw block parameters
           |    L... -> ilst  contains artist, composer ....
         free (optional) // jump to another atoms at the end of mdat
           |
         mdat contains the audio data                                                      */

    if (m_m4aHdr.retvalue) {
        // R477（根治）：大 jump 只对「非渐进 M4A（moov 在尾）」安全——它跳过
        // 前面的 mdat 去尾部读 moov，跳完回 mdat 起播，位置由 mdat_startPos 管。
        // 渐进式 M4A（moov 在前）没有这个回跳机制：它靠 headerSize 逐 atom 累加
        // 走到 mdat。若这里也 jump（实测蜻蜓源 stsz 分帧表 154KB > 64KB 触发），
        // 会把文件指针直接甩到 stco（155487），headerSize 却没同步累加中间 atom，
        // 状态机错位 → 后面读到的 mdat 被当成 stbl 子 atom 跳过 → 永远到不了
        // M4A_OKAY → ASC/时长都对但零采样 → 30s 无音频判失败（b455 现场）。
        // 渐进式改为走下面的逐块跳过（retvalue > len），状态机连续、不错位。
        if (m_m4aHdr.progressive && m_m4aHdr.retvalue > UINT16_MAX) {
            AUDIO_LOG_WARN("R477 progressive big atom ret={} ctrl={} -> step skip (no jump)",
                           (unsigned)m_m4aHdr.retvalue, (int)m_controlCounter);
        }
        if (!m_m4aHdr.progressive && m_m4aHdr.retvalue > UINT16_MAX) {
            const uint32_t tailPos = m_m4aHdr.headerSize;
            const size_t tailLen = m_audioFileSize > tailPos ? m_audioFileSize - tailPos : 0;
            int res = audioFileSeek(tailPos, tailLen); // 有界尾部响应，读完可复用 TLS 连接
            AUDIO_LOG_WARN("m4a jump to {} -> {} ranges {}", m_m4aHdr.headerSize, res, (int)m_f_acceptRanges);
            if (res < 0 && m_f_acceptRanges) {
                AUDIO_LOG_ERROR("m4a seek failed target {} state {}", m_m4aHdr.headerSize, m_controlCounter);
                stopSong();
                return -1;
            }
            if (res >= 0) {
                AUDIO_LOG_INFO("skip {} bytes", m_m4aHdr.retvalue);
                InBuff.reset();
                m_f_allDataReceived = false;
                m_pwf.ctime = millis();
                m_m4aHdr.retvalue = 0;
                return 0;
            }
        }
        if (m_m4aHdr.retvalue > len) {
            m_m4aHdr.retvalue -= len;
            m_m4aHdr.cnt += len;
            return len;
        } else {
            size_t tmp = m_m4aHdr.retvalue;
            m_m4aHdr.retvalue = 0;
            m_m4aHdr.cnt += tmp;
            return tmp;
        }
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_BEGIN) { // init
        memset(&m_m4aHdr, 0, sizeof(audiolib::m4aHdr_t));
        m4aHdrStallSince = 0; // R215：新连接，头部停摆计时清零

        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);

        if (atom_name.equals("ftyp")) {
            if (atom_struct) {
                AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, (uint32_t)atom_size.to_uint32(16), m_m4aHdr.headerSize + (size_t)atom_size.to_uint32(16));
                m_m4aHdr.sizeof_ftyp = atom_size.to_uint32(16);
            }
            m_controlCounter = M4A_FTYP;
        } else {
            // R169 失败诊断：打印前 16 字节 hex，判断是否读到错位/空数据
            char hx[33]; int hn = (int)len < 16 ? (int)len : 16;
            for (int i = 0; i < hn; i++) snprintf(hx + i * 2, 3, "%02x", data[i]);
            hx[hn * 2] = 0;
            AUDIO_LOG_WARN("M4A ftyp-nf len={} pos={} size={} head={}",
                           (int)len, (int)m_audioFilePosition, (int)m_audioFileSize, hx);
            AUDIO_LOG_ERROR("begin: ftyp not found");
            stopSong();
            return -1;
        }
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_FTYP) { /* check_m4a_file */

        int m4a = specialIndexOf(data, "M4A ", 20);
        int isom = specialIndexOf(data, "isom", 20);
        int mp42 = specialIndexOf(data, "mp42", 20);

        if ((m4a != 8) && (isom != 8) && (mp42 != 8)) {
            AUDIO_LOG_ERROR("subtype 'MA4 ', 'isom' or 'mp42' expected, but found '{} '", (data + 8));
            stopSong();
            return -1;
        }

        m_m4aHdr.retvalue += m_m4aHdr.sizeof_ftyp;
        m_m4aHdr.headerSize += m_m4aHdr.sizeof_ftyp;
        m_controlCounter = M4A_CHK;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_CHK) { /* check  Tag */
        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);

        if (atom_name.equals("moov")) {
            if (!m_m4aHdr.mdat_seen) m_m4aHdr.progressive = true; // moov before mdat
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_moov = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MOOV;
            return 0;
        }

        if (atom_name.equals("mdat")) {
            m_m4aHdr.mdat_seen = true;
            if (!m_m4aHdr.progressive) {
                m_m4aHdr.mdat_startPos = m_m4aHdr.headerSize + 8;
                m_m4aHdr.sizeof_mdat = atom_size.to_uint32(16);
                if (atom_struct) {
                    AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.mdat_startPos, m_m4aHdr.sizeof_mdat, m_m4aHdr.mdat_startPos + m_m4aHdr.sizeof_mdat);
                }
                info(*this, Audio::evt_info, "Audiofile is non progressive");
                AUDIO_LOG_WARN("m4a non-progressive mdat {} size {} filepos {}", m_m4aHdr.mdat_startPos, m_m4aHdr.sizeof_mdat, m_audioFilePosition);
                m_m4aHdr.retvalue += m_m4aHdr.sizeof_mdat;
                m_m4aHdr.headerSize += m_m4aHdr.sizeof_mdat;
                return 0;
                stopSong();
                return -1;
            }
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_mdat = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MDAT;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        m_m4aHdr.sizeof_moov -= atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_MOOV) { // moov
        if (atom_struct) { AUDIO_LOG_WARN("moov size remain {}", m_m4aHdr.sizeof_moov); }
        if (m_m4aHdr.sizeof_moov == 0) {
            if (m_m4aHdr.progressive) {
                m_controlCounter = M4A_CHK;
                AUDIO_LOG_DEBUG("goto CHK");
            } else {
                int sk = audioFileSeek(0); // non progressive, back to mdat
                if (sk < 0) {
                    AUDIO_LOG_ERROR("m4a return to mdat failed, target {}", m_m4aHdr.mdat_startPos);
                    stopSong();
                    return -1;
                }
                InBuff.reset();
                m_f_allDataReceived = false;
                m_pwf.ctime = millis();
                m_m4aHdr.headerSize = m_m4aHdr.mdat_startPos;
                m_m4aHdr.retvalue = m_m4aHdr.mdat_startPos; // set InBuff.getReadPtr to audiodatastart
                AUDIO_LOG_WARN("m4a goto mdat {} seek0 {} ranges {}", m_m4aHdr.mdat_startPos, sk, (int)m_f_acceptRanges);
                if (atom_struct) AUDIO_LOG_WARN("goto MDAT at {}", m_m4aHdr.mdat_startPos + 8);
                m_controlCounter = M4A_MDAT;
            }
            return 0;
        } // go back

        atom_name.copy_from(data + 4, 4);
        atom_size.big_endian(data, 4);
        m_m4aHdr.sizeof_moov -= atom_size.to_uint32(16);

        if (atom_name.equals("trak")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_trak = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_TRAK;
            return 0;
        }

        if (atom_name.equals("udta")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_udta = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_UDTA;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_TRAK) { // trak
        if (atom_struct) { AUDIO_LOG_WARN("trak size remain {}", m_m4aHdr.sizeof_trak); }
        if (m_m4aHdr.sizeof_trak == 0) {
            m_controlCounter = M4A_MOOV;
            return 0;
        } // go back

        atom_name.copy_from(data + 4, 4);
        atom_size.big_endian(data, 4);
        m_m4aHdr.sizeof_trak -= atom_size.to_uint32(16);

        if (atom_name.equals("mdia")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_mdia = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MDIA;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_MDIA) { // mdia
        if (atom_struct) { AUDIO_LOG_WARN("mdia size remain {}", m_m4aHdr.sizeof_mdia); }
        if (m_m4aHdr.sizeof_mdia == 0) {
            m_controlCounter = M4A_TRAK;
            return 0;
        } // go back

        atom_name.copy_from(data + 4, 4);
        atom_size.big_endian(data, 4);
        m_m4aHdr.sizeof_mdia -= atom_size.to_uint32(16);

        if (atom_name.equals("mdhd")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_mdhd = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MDHD;
            return 0;
        }

        if (atom_name.equals("minf")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_minf = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MINF;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_MINF) { // minf
        if (atom_struct) { AUDIO_LOG_WARN("minf size remain {}", m_m4aHdr.sizeof_minf); }
        if (m_m4aHdr.sizeof_minf == 0) {
            m_controlCounter = M4A_MDIA;
            return 0;
        } // go back

        atom_name.copy_from(data + 4, 4);
        atom_size.big_endian(data, 4);
        m_m4aHdr.sizeof_minf -= atom_size.to_uint32(16);

        if (atom_name.equals("stbl")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_stbl = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_STBL;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_MDHD) { // mdhd
        if (atom_struct) { AUDIO_LOG_WARN("mdhd size remain {}", m_m4aHdr.sizeof_mdhd); }
        if (m_m4aHdr.sizeof_mdhd == 0) {
            m_controlCounter = M4A_MDIA;
            return 0;
        } // go back

        ps_ptr<char> mdhd_buffer;                          // read ESDS content in a buffer
        mdhd_buffer.copy_from(data, m_m4aHdr.sizeof_mdhd); // read MDHD content (without header)
                                                           //    mdhd_buffer.hex_dump(m_m4aHdr.sizeof_mdhd);
                                                           /* version;           1 Byte  offset 0   0 -> 32 bit, 1 -> 64 bit
                                                              flags[3];          3 Bytes offset 1
                                                              creation_time;     4 Bytes offset 4
                                                              modification_time; 4 Bytes offset 8
                                                              timescale;         4 Bytes offset 12
                                                              duration;          4 Bytes offset 16
                                                              language;          2 Bytes offset 20
                                                              pre_defined;       2 Bytes offset 22 */
        m_m4aHdr.timescale = bigEndian((uint8_t*)mdhd_buffer.get() + 12, 4);
        m_m4aHdr.duration = bigEndian((uint8_t*)mdhd_buffer.get() + 16, 4);
        if (m_m4aHdr.timescale) { m_audio_file_duration = m_m4aHdr.duration / m_m4aHdr.timescale; }
        m_m4aHdr.retvalue += m_m4aHdr.sizeof_mdhd;
        m_m4aHdr.headerSize += m_m4aHdr.sizeof_mdhd;
        m_controlCounter = M4A_MDIA;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_STBL) { // minf
        if (atom_struct) { AUDIO_LOG_WARN("stbl size remain {}", m_m4aHdr.sizeof_stbl); }
        if (m_m4aHdr.sizeof_stbl == 0) {
            m_controlCounter = M4A_MINF;
            return 0;
        } // go back

        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);
        m_m4aHdr.sizeof_stbl -= atom_size.to_uint32(16);

        if (atom_name.equals("stsd")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            uint8_t header_size = 8;
            m_m4aHdr.sizeof_stsd = atom_size.to_uint32(16) - 8 - header_size;
            m_m4aHdr.retvalue += 8 + header_size;
            m_m4aHdr.headerSize += 8 + header_size;
            m_controlCounter = M4A_STSD;
            return 0;
        }

        if (atom_name.equals("stsz")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            uint8_t header_size = 8;
            m_m4aHdr.sizeof_stsz = atom_size.to_uint32(16) - 8 - header_size;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_STSZ;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_STSD) {
        if (atom_struct) { AUDIO_LOG_WARN("stsd size remain {}", m_m4aHdr.sizeof_stsd); }
        if (m_m4aHdr.sizeof_stsd == 0) {
            m_controlCounter = M4A_STBL;
            return 0;
        } // go back

        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);
        m_m4aHdr.sizeof_stsd -= atom_size.to_uint32(16);

        if (atom_name.equals("mp4a")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_mp4a = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_MP4A;
            return 0;
        }

        if (atom_name.equals("alac")) {
            AUDIO_LOG_ERROR("Apple loseless audio codec (ALAC) not supported");
            stopSong();
            return 0;
        }

        if (atom_name.equals("ac-3")) {
            AUDIO_LOG_ERROR("Dolby Digital not supported");
            stopSong();
            return 0;
        }

        if (atom_name.equals("ec-3")) {
            AUDIO_LOG_ERROR("Dolby Digital Plud not supported");
            stopSong();
            return 0;
        }

        if (atom_name.equals("Opus")) {
            // todo
            stopSong();
            return 0;
        }

        if (atom_name.equals("mp3 ")) {
            // todo
            stopSong();
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_CHPL) {
        if (atom_struct) { AUDIO_LOG_WARN("chpl size remain {}", m_m4aHdr.sizeof_chpl); }
        if (m_m4aHdr.sizeof_chpl == 0) {
            m_controlCounter = M4A_UDTA;
            return 0;
        } // go back

        ps_ptr<char> title_name;
        // data[0] version
        // data[1] 4 flags
        uint32_t nr_of_chapters = bigEndian(data + 5, 4); // Number of chapters
        // data[9] uint64 timestamp
        uint8_t title_length = data[17];
        title_name.copy_from(data + 18, title_length);

        info(*this, Audio::evt_info, "Number of chapters: {}", nr_of_chapters);
        info(*this, Audio::evt_info, "Chapter name: {}", title_name.c_get());

        m_m4aHdr.retvalue += m_m4aHdr.sizeof_chpl;
        m_m4aHdr.headerSize += m_m4aHdr.sizeof_chpl;
        m_m4aHdr.sizeof_chpl = 0; // there are no subatoms
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_MP4A) {
        if (atom_struct) { AUDIO_LOG_WARN("mp4a size remain {}", m_m4aHdr.sizeof_mp4a); }
        if (m_m4aHdr.sizeof_mp4a == 0) {
            m_controlCounter = M4A_STSD;
            return 0;
        } // go back

        if (!m_m4aHdr.sample_rate) { // read the header first
            // data[0]...[5] reserved
            // data[6] & [7] Data reference buffer_index
            // data[8]...[15] reserved
            m_m4aHdr.channel_count = data[16] * 256 + data[17];
            AUDIO_LOG_DEBUG("channels {}", m_m4aHdr.channel_count);
            m_m4aHdr.sample_size = data[18] * 256 + data[19];
            AUDIO_LOG_DEBUG("bit per sample {}", m_m4aHdr.sample_size);
            // data[20]...data[23] reserved
            m_m4aHdr.sample_rate = data[24] * 256 + data[25];
            AUDIO_LOG_DEBUG("sample rate {}", m_m4aHdr.sample_rate);
            // data[26]...data[27] sample rate fixed point is 0x00, 0x00
            m_m4aHdr.offset = 28;
            m_m4aHdr.retvalue += m_m4aHdr.offset;
            m_m4aHdr.headerSize += m_m4aHdr.offset;
            m_m4aHdr.sizeof_mp4a -= m_m4aHdr.offset;
            return 0;
        }
        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);
        m_m4aHdr.sizeof_mp4a -= atom_size.to_uint32(16);

        if (atom_name.equals("esds")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_esds = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_ESDS;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_UDTA) { // udta
        if (atom_struct) { AUDIO_LOG_WARN("udta size remain {}", m_m4aHdr.sizeof_udta); }
        if (m_m4aHdr.sizeof_udta == 0) {
            m_controlCounter = M4A_MOOV;
            return 0;
        } // go back

        atom_size.big_endian(data, 4);
        atom_name.copy_from(data + 4, 4);
        m_m4aHdr.sizeof_udta -= atom_size.to_uint32(16);

        if (atom_name.equals("meta")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_meta = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_META;
            return 0;
        }

        if (atom_name.equals("chpl")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_chpl = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_CHPL;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_META) { // meta
        if (atom_struct) { AUDIO_LOG_WARN("meta size remain {}", m_m4aHdr.sizeof_meta); }
        if (m_m4aHdr.sizeof_meta == 0) {
            m_controlCounter = M4A_UDTA;
            return 0;
        } // go back,  4bytes typ + 4 bytes size

        if (!m_m4aHdr.version_flags) {
            // 0x00, 0x00, 0x00, 0x94, 0x6D, 0x65, 0x74, 0x61, 0x00, 0x00, 0x00, 0x00,
            //  size                 |   m    e     t     a  |     flags
            m_m4aHdr.version_flags = true;
            m_m4aHdr.sizeof_meta -= 4;
            m_m4aHdr.retvalue += 4;
            m_m4aHdr.headerSize += 4;
            idx += 4;
        }
        atom_size.big_endian(data + idx, 4);
        atom_name.copy_from(data + 4 + idx, 4);
        m_m4aHdr.sizeof_meta -= atom_size.to_uint32(16);

        if (atom_name.equals("ilst")) {
            if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
            m_m4aHdr.sizeof_ilst = atom_size.to_uint32(16) - 8;
            m_m4aHdr.retvalue += 8;
            m_m4aHdr.headerSize += 8;
            m_controlCounter = M4A_ILST;
            return 0;
        }

        if (atom_struct) { AUDIO_LOG_WARN("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), m_m4aHdr.headerSize, atom_size.to_uint32(16), m_m4aHdr.headerSize + atom_size.to_uint32(16)); }
        m_m4aHdr.retvalue += atom_size.to_uint32(16);
        m_m4aHdr.headerSize += atom_size.to_uint32(16);
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_ESDS) {                    // Elementary Stream Descriptor
        ps_ptr<char> esds_buffer;                          // read ESDS content in a buffer
        const size_t esdsLen = min(m_m4aHdr.sizeof_esds, len);
        esds_buffer.copy_from(data, esdsLen);             // read ESDS content (without header)
        const uint8_t* esds = (const uint8_t*)esds_buffer.get();
        const int32_t esdsSize = (int32_t)esdsLen;
        // esds_buffer.hex_dump(esdsLen);

        // R209: tag 0x04 DecoderConfigDescriptor. Payload offset/length now
        // come from the generic expandable-size parser (short + extended).
        int32_t decConfigLen = 0;
        int32_t decConfigOff = findMp4Desc(esds, esdsSize, 0x04, &decConfigLen);
        if (decConfigOff >= 0 && decConfigLen >= 13) {
            m_m4aHdr.objectTypeIndicator = esds[decConfigOff + 0];      // 0x40 (AAC)
            m_m4aHdr.streamType          = esds[decConfigOff + 1];      // 0x05 (Audio)
            m_m4aHdr.bufferSizeDB        = bigEndian((uint8_t*)esds + decConfigOff + 2, 3);  // 24 bit
            m_m4aHdr.maxBitrate          = bigEndian((uint8_t*)esds + decConfigOff + 5, 4);  // 32 bit
            m_m4aHdr.nomBitrate          = bigEndian((uint8_t*)esds + decConfigOff + 9, 4);  // 32 bit
            AUDIO_LOG_DEBUG("DecoderConfigDescriptor @{} len={} objectType=0x{:02X}",
                            decConfigOff - 1, decConfigLen, m_m4aHdr.objectTypeIndicator);
        } else {
            AUDIO_LOG_WARN("No valid DecoderConfigDescriptor found in esds (len={})", esdsSize);
        }

        // R209: tag 0x05 DecoderSpecificInfo is nested inside 0x04; search
        // there first so a random 0x05 in bitrate bytes cannot be mistaken
        // for ASC. Global fallback keeps odd/external descriptors working.
        int32_t ascLen = 0;
        int32_t ascOff = -1;
        // DecoderConfigDescriptor payload = 13 fixed bytes (objectType,
        // streamType, bufferSizeDB[3], maxBitrate[4], avgBitrate[4]); nested
        // descriptors begin after them. Starting there avoids treating a
        // random 0x05 inside a bitrate field as ASC.
        if (decConfigOff >= 0 && decConfigLen > 13) {
            ascOff = findMp4Desc(esds + decConfigOff + 13, decConfigLen - 13,
                                 0x05, &ascLen);
            if (ascOff >= 0) ascOff += decConfigOff + 13;
        }
        if (ascOff < 0) {
            // Global fallback: keep scanning if a hit turns out to be the
            // streamType byte (0x05) inside the 13-byte DecoderConfig header.
            int32_t base = 0;
            while (base < esdsSize) {
                int32_t n = 0;
                int32_t rel = findMp4Desc(esds + base, esdsSize - base, 0x05, &n);
                if (rel < 0) break;
                int32_t abs = base + rel;
                if (decConfigOff >= 0 && abs > decConfigOff &&
                    abs < decConfigOff + 13) {
                    base = abs + 1;
                    continue;
                }
                ascOff = abs;
                ascLen = n;
                break;
            }
        }
        if (ascOff >= 0 && ascLen >= 2) {                              // decoderSpecificInfo found
            AUDIO_LOG_DEBUG("DecoderSpecificInfo found at offset {}, length: {}", ascOff, ascLen);

            // extract decoderSpecificInfo-data
            ps_ptr<char> dec_specific_data;
            dec_specific_data.alloc((size_t)ascLen, "dec_specific_data");
            memcpy(dec_specific_data.get(), esds + ascOff, (size_t)ascLen);
            m_m4aHdr.aac_profile = (uint8_t)dec_specific_data.get()[0] >> 3;
            if (m_m4aHdr.aac_profile > 4) {
                AUDIO_LOG_ERROR("unsupported AAC Profile {}", m_m4aHdr.aac_profile);
                stopSong();
                return 0;
            }
            char profile[5][33] = {"unknown", "AAC Main", "AAC LC (Low Complexity)", "AAC SSR (Scalable Sample Rate)", "AAC LTP (Long Term Prediction)"};
            info(*this, Audio::evt_info, "AAC Profile: {}", profile[m_m4aHdr.aac_profile]);
            info(*this, Audio::evt_info, "AAC Channels; {}", m_m4aHdr.channel_count);
            info(*this, Audio::evt_info, "AAC Sample Rate: {}", m_m4aHdr.sample_rate);
            info(*this, Audio::evt_info, "AAC Bits Per Sample: {}", m_m4aHdr.sample_size);
            m_M4A_chConfig = m_m4aHdr.channel_count;
            m_M4A_sampleRate = m_m4aHdr.sample_rate;
            m_M4A_objectType = m_m4aHdr.aac_profile;
            m_M4A_sbr = ascHasSbr((const uint8_t*)dec_specific_data.get(),
                                  ascLen);
            // R178: 升为 WARN 以便 /log 直接读到 ASC 前两字节算 AOT（aot = byte0>>3，
            // 5=SBR/HE-AAC v1，29=PS/HE-AAC v2），验证核心层解码是否命中。
            AUDIO_LOG_WARN("DecoderSpecificInfo ASC: 0x{:02X} 0x{:02X} aot={} sbr={}",
                           (uint8_t)dec_specific_data.get()[0], (uint8_t)dec_specific_data.get()[1],
                           (unsigned)((uint8_t)dec_specific_data.get()[0] >> 3),
                           m_M4A_sbr ? 1 : 0);
            // Keep the real AudioSpecificConfig (with the SBR/PS extension):
            // the decoder needs it verbatim, a synthesised 2-byte LC config
            // cannot enable SBR and leaves HE-AAC episodes silent.
            m_M4A_ascLen = (uint8_t)min((size_t)ascLen, sizeof(m_M4A_asc));
            memcpy(m_M4A_asc, dec_specific_data.get(), m_M4A_ascLen);
            if (m_M4A_sbr)
                info(*this, Audio::evt_info, "HE-AAC (SBR/PS) detected");
            // 只解核心层模式：把 ASC 换成 2 字节 AAC-LC（采样率取核心层），
            // 帧里的 fill 元素（SBR/PS 数据）会被解码器忽略——输出半采样率
            // （44.1k→22.05k）的声音，高频略闷，但不会像 SBR 初始化失败那样
            // 整段无声。
            if (m_M4A_sbr && m_forceAacLcCore && ascLen >= 2)
            {
                const uint8_t *a = (const uint8_t *)dec_specific_data.get();
                const uint8_t sfIdx = (uint8_t)(((a[0] & 0x07) << 1) | (a[1] >> 7));
                const uint8_t chCfg = (a[1] >> 3) & 0x0F;
                // 显式分层（aot=5/29）时前一个采样率索引就是核心层；隐式
                // 信令的 LC 基础层同样如此。
                static const uint32_t rateTab[13] = {
                    96000, 88200, 64000, 48000, 44100, 32000, 24000,
                    22050, 16000, 12000, 11025, 8000, 7350};
                if (sfIdx < 13 && chCfg > 0 && chCfg <= 7)
                {
                    const uint16_t lcAsc = (uint16_t)((2u << 11) |
                                            ((uint32_t)sfIdx << 7) |
                                            ((uint32_t)chCfg << 3));
                    m_M4A_asc[0] = (uint8_t)(lcAsc >> 8);
                    m_M4A_asc[1] = (uint8_t)(lcAsc & 0xFF);
                    m_M4A_ascLen = 2;
                    m_M4A_objectType = 2;
                    m_M4A_sampleRate = rateTab[sfIdx];
                    // R182A(方案 A)：升 WARN，release 下 /log 可见（INFO 会被 CORE_DEBUG_LEVEL 过滤）。
                    // 剥掉 SBR sync extension 只留 2 字节 LC 核心，libfaad 不启用 SBR → 不触发
                    // Channel coupling/PCE 错误风暴 → 不再 panic。代价 44.1k→22.05k 高频略闷。
                    AUDIO_LOG_WARN("R182A strip SBR -> AAC-LC core: fullLen={} core={:02X}{:02X} sfIdx={} {}Hz ch={}",
                                   ascLen, m_M4A_asc[0], m_M4A_asc[1],
                                   sfIdx, rateTab[sfIdx], chCfg);
                }
            }
        } else {
            AUDIO_LOG_WARN("No valid DecoderSpecificInfo found in esds (len={})", esdsSize);
        }
        m_m4aHdr.retvalue += m_m4aHdr.sizeof_esds;
        m_m4aHdr.headerSize += m_m4aHdr.sizeof_esds;
        m_controlCounter = M4A_MP4A;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_ILST) {

        auto parse_m4a_timestamp = [&](const char* s) {
            if (!s || *s != '[') return -1;
            int mm = 0, ss = 0, hh = 0;
            if (sscanf(s, "[%d:%d.%d]", &mm, &ss, &hh) == 3) { return mm * 60000 + ss * 1000 + hh * 10; }
            return -1;
        };

        struct TagInfo { // Definition of the Taginfo structure for iTunes-style metadata
            const uint8_t tag[4];
            const char*   name;
            const char*   descr;
        };
        const TagInfo tags[] = {
            // List of all usual tags
            {{0xA9, 0x6E, 0x61, 0x6D}, "©nam", "Title"},      {{0xA9, 0x41, 0x52, 0x54}, "©ART", "Artist"},           {{0xA9, 0x61, 0x72, 0x74}, "©art", "Artist"},
            {{0xA9, 0x61, 0x6C, 0x62}, "©alb", "Album"},      {{0xA9, 0x74, 0x6F, 0x6F}, "©too", "Encoder"},          {{0xA9, 0x63, 0x6D, 0x74}, "©cmt", "Comment"},
            {{0xA9, 0x77, 0x72, 0x74}, "©wrt", "Composer"},   {{0x74, 0x6D, 0x70, 0x6F}, "tmpo", "Tempo (BPM)"},      {{0x74, 0x72, 0x6B, 0x6E}, "trkn", "Track-Number"},
            {{0xA9, 0x64, 0x61, 0x79}, "©day", "Year"},       {{0x63, 0x70, 0x69, 0x6C}, "cpil", "Compilation-Flag"}, {{0x61, 0x41, 0x52, 0x54}, "aART", "Album Artist"},
            {{0xA9, 0x67, 0x65, 0x6E}, "©gen", "Genre"},      {{0x63, 0x6F, 0x76, 0x72}, "covr", "Cover Art"},        {{0x64, 0x69, 0x73, 0x6B}, "disk", "Disk-Nummer"},
            {{0xA9, 0x6C, 0x79, 0x72}, "©lyr", "Songtext"},   {{0xA9, 0x70, 0x72, 0x74}, "cprt", "Copyright"},        {{0x67, 0x6E, 0x72, 0x65}, "gnre", "Genre-ID"},
            {{0x72, 0x74, 0x6E, 0x67}, "rtng", "Evaluation"}, {{0x70, 0x67, 0x61, 0x70}, "pgap", "Gapless Playback"},
        };
        const size_t tags_count = sizeof(tags) / sizeof(tags[0]); // Number of tags

        ps_ptr<char> id3tag;
        ps_ptr<char> lyricsBuffer;
        uint32_t     pos = m_m4aHdr.headerSize;
        uint32_t     consumed = 0;
        while (true) {
            atom_size.big_endian(data + consumed, 4);
            atom_name.copy_from(data + 4 + consumed, 4);
            uint32_t as = atom_size.to_uint32(16);
            AUDIO_LOG_DEBUG("atom {} @ {}, size: {}, ends @ {}", atom_name.c_get(), pos, as, pos + as);
            m_m4aHdr.ilst_pos += as;
            pos += as;
            consumed += as;

            // 0x00, 0x00, 0x00, 0x1C, 0xA9, 0x64, 0x61, 0x79, 0x00, 0x00, 0x00, 0x14, 0x64, 0x61, 0x74, 0x61, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x32, 0x30, 0x32, 0x32,
            //     sub atom length   |   ©    d     a     y  |  sub sub atom length  |  d     a     t     a  | data type   1->UTF-8  |   reserved            |  2     0     2     2

            ps_ptr<char> sa; // sub atom
            sa.copy_from(data + consumed - as, min(as, (uint32_t)1024));

            char san[5] = {0};  // sub atom name
            char ssan[5] = {0}; // sub sub atom name (should be 'data')
            strncpy(san, &sa[4], 4);
            strncpy(ssan, &sa[12], 4);
            uint32_t ssal = bigEndian((uint8_t*)&sa[8], 4); // sub sub atom length
            uint32_t dty = bigEndian((uint8_t*)&sa[16], 4); // data type 1-UTF8
            if (strncmp(ssan, "data", 4) == 0) {
                for (int i = 0; i < tags_count; i++) {
                    if (memcmp(san, tags[i].tag, 4) == 0) {
                        id3tag.reset();
                        if (dty == 0 && strlen(&sa[24]) > 0) {
                            if (strcmp(san, "covr") == 0) {
                                m_m4aHdr.picLen = as - 24;
                                m_m4aHdr.picPos = pos + 24 - as;
                                AUDIO_LOG_DEBUG("cover jpeg start: {}, len {}", m_m4aHdr.picPos, m_m4aHdr.picLen);
                            }
                            id3tag.assignf("{}: {}", tags[i].descr, &sa[24]); // binary
                        } else if (dty == 1 && strlen(&sa[24]) > 0)
                            id3tag.assignf("{}: {}", tags[i].descr, &sa[24]); // UTF-8 Text
                        else if (dty == 0x0D) {
                            m_m4aHdr.picLen = as - 24;
                            m_m4aHdr.picPos = pos + 24 - as;
                            AUDIO_LOG_DEBUG("cover jpeg start: {}, len {}", m_m4aHdr.picPos, m_m4aHdr.picLen);
                        } // jpeg
                        else if (dty == 0x0E) {
                            m_m4aHdr.picLen = as - 24;
                            m_m4aHdr.picPos = pos + 24 - as;
                            AUDIO_LOG_WARN("cover png start: {}, len {}", m_m4aHdr.picPos, m_m4aHdr.picLen);
                        } // png
                        else if (dty == 21) {
                            if (memcmp(tags[i].tag, "cpil", 4) == 0) { break; } // Compilation Flag
                            if (memcmp(tags[i].tag, "pgap", 4) == 0) { break; } // Gapless Playback
                            if (memcmp(tags[i].tag, "rtng", 4) == 0) { break; } // Evaluation
                        }
                        if (id3tag.valid()) { info(*this, Audio::evt_id3data, "{}", id3tag.get()); }
                        if (strcmp(tags[i].descr, "Songtext") == 0) { lyricsBuffer.copy_from(&sa[24]); }
                        break;
                    }
                }
            } else
                AUDIO_LOG_DEBUG("{} tag not supported", san);

            if (consumed > len + m_m4aHdr.ilst_already_consumed) { // ILST > len can happen
                m_m4aHdr.ilst_already_consumed += len;
                m_m4aHdr.retvalue = consumed;
                m_m4aHdr.headerSize += consumed;
                m_controlCounter = M4A_ILST;
                return 0;
            }

            if (m_m4aHdr.sizeof_ilst <= m_m4aHdr.ilst_pos) {

                ps_ptr<char> tmp; // last todo if we have lyrics
                ps_ptr<char> timestamp;
                timestamp.alloc(12, "timestamp");
                if (lyricsBuffer.valid()) {
                    lyricsBuffer.remove_prefix("LYRICS=");
                    idx = 0;
                    while (idx < lyricsBuffer.size()) {
                        int pos = lyricsBuffer.index_of('\n', idx);
                        if (pos == -1) break;
                        int len = pos - idx + 1;
                        tmp.copy_from(lyricsBuffer.get() + idx, len);
                        idx += len;
                        if (tmp.ends_with("\n")) tmp.truncate_at('\n');
                        // tmp content e.g.: [00:27.07]Jetzt kommt die Zeit
                        //                   [00:28.84]Auf die ihr euch freut
                        timestamp.copy_from(tmp.get(), 10);

                        int ms = parse_m4a_timestamp(timestamp.c_get());

                        // timestamp.remove_chars("[]:.");
                        // timestamp.append("0"); // to ms 0028840
                        tmp.remove_before(10, true);
                        if (tmp.strlen() > 0) {
                            m_syltLines.push_back(std::move(tmp));
                            m_syltTimeStamp.push_back(ms);
                        }
                    }
                    info(*this, Audio::evt_info, "audiofile contains synchronized lyrics");
                    // for(int i = 0; i < m_syltLines.size(); i++){
                    //     info(*this, evt_lyrics, "{:07} ms,   {}", m_syltTimeStamp[i], m_syltLines[i].c_get());
                    // }
                }
                m_m4aHdr.retvalue = consumed;
                m_m4aHdr.headerSize += consumed;
                m_controlCounter = M4A_META;
                break;
            }
        }
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_controlCounter == M4A_STSZ) {
        uint8_t version = data[0];
        (void)version;
        uint32_t flags = bigEndian(data + 1, 3);
        (void)flags;
        uint32_t sample_size = bigEndian(data + 4, 4);
        (void)sample_size;
        m_m4aHdr.stsz_num_entries = bigEndian(data + 8, 4);
        m_m4aHdr.stsz_table_pos = m_m4aHdr.headerSize + 12;
        m_m4aHdr.retvalue += m_m4aHdr.sizeof_stsz + 8;
        m_m4aHdr.headerSize += m_m4aHdr.sizeof_stsz + 8;
        m_controlCounter = M4A_STBL;
        return 0;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    uint8_t extLen = 0;
    if (m_controlCounter == M4A_MDAT) { // mdat
        // ps_ptr<char> hd;
        // hd.copy_from(data, 30);
        // hd.hex_dump(30);
        m_audioDataSize = m_m4aHdr.sizeof_mdat; // length of this atom

        // Extended Size
        // 00 00 00 01 6D 64 61 74 00 00 00 00 00 00 16 64
        //        0001  m  d  a  t                    5732

        if (m_audioDataSize == 1) { // Extended Size
            m_audioDataSize = bigEndian(data + 8, 8);
            m_audioDataSize -= 16;
            extLen = 8;
        } else {
            m_audioDataSize -= 8;
        }
        m_m4aHdr.retvalue = extLen;
        m_m4aHdr.headerSize += extLen;
        m_controlCounter = M4A_AMRDY; // last step before starting the audio
        return 0;
    }

    if (m_controlCounter == M4A_AMRDY) { // almost ready
        m_audioDataStart = m_m4aHdr.headerSize;
        if (m_m4aHdr.picLen) {
            size_t                pos = m_audioFilePosition;
            std::vector<uint32_t> vec;
            vec.push_back(m_m4aHdr.picPos);
            vec.push_back(m_m4aHdr.picLen);
            info(*this, Audio::evt_image, vec);
            vec.clear();
            audioFileSeek(pos); // the filepointer could have been changed by the user, set it back
        }
        m_stsz_numEntries = m_m4aHdr.stsz_num_entries;
        m_stsz_position = m_m4aHdr.stsz_table_pos;
        if (m_audio_file_duration) { m_nominal_bitrate = (m_audioDataSize * 8) / m_audio_file_duration; }

        m_controlCounter = M4A_OKAY; // that's all
        AUDIO_LOG_WARN("m4a header ready start {} size {}", m_audioDataStart, m_audioDataSize);
        return 0;
    }
    // this section should never be reached
    AUDIO_LOG_ERROR("error");
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
size_t Audio::process_m3u8_ID3_Header(uint8_t* packet) {
    uint8_t  ID3version;
    size_t   id3Size;
    bool     m_f_unsync = false, m_f_exthdr = false;
    uint64_t current_timestamp = 0;

    (void)m_f_unsync;        // suppress -Wunused-variable
    (void)current_timestamp; // suppress -Wunused-variable

    if (specialIndexOf(packet, "ID3", 4) != 0) { // ID3 not found
        // AUDIO_LOG_INFO("m3u8 file has no mp3 tag");
        return 0; // error, no ID3 signature found
    }
    ID3version = *(packet + 3);
    switch (ID3version) {
        case 2:
            m_f_unsync = (*(packet + 5) & 0x80);
            m_f_exthdr = false;
            break;
        case 3:
        case 4:
            m_f_unsync = (*(packet + 5) & 0x80); // bit7
            m_f_exthdr = (*(packet + 5) & 0x40); // bit6 extended header
            break;
    };
    id3Size = bigEndian(&packet[6], 4, 7); //  ID3v2 size  4 * %0xxxxxxx (shift left seven times!!)
    id3Size += 10;
    // AUDIO_LOG_INFO("ID3 framesSize: {}", id3Size);
    // AUDIO_LOG_INFO("ID3 version: 2.{}", ID3version);

    if (m_f_exthdr) {
        AUDIO_LOG_ERROR("ID3 extended header in m3u8 files not supported");
        return 0;
    }
    // AUDIO_LOG_INFO("ID3 normal frames");

    if (specialIndexOf(&packet[10], "PRIV", 5) != 0) { // tag PRIV not found
        AUDIO_LOG_ERROR("tag PRIV in m3u8 Id3 Header not found");
        return 0;
    }
    // if tag PRIV exists assume content is "com.apple.streaming.transportStreamTimestamp"
    // a time stamp is expected in the header.

    current_timestamp = (double)bigEndian(&packet[69], 4) / 90000; // seconds

    return id3Size;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::stopSong(bool skipNetwork) {
    m_f_lockInBuffer = true; // wait for the decoding to finish, prevent new decoding
    // R744: 重置探针。R743 实测音悦台会话反复死亡（connection lost/断流重连），
    // 每次 stopSong 全量重置（含 m_f_stream=false）——看谁在重置、重置时 fill。
    // 5 秒限频。
    {
        static uint32_t r744sLogMs = 0;
        const uint32_t r744sNow = millis();
        if ((uint32_t)(r744sNow - r744sLogMs) >= 5000) {
            r744sLogMs = r744sNow;
            AUDIO_LOG_WARN("R744 stopSong reset fill={} dataMode={} codec={} running={}",
                           (int)InBuff.bufferFilledNonBlocking(), (int)m_dataMode, (int)m_codec, (int)m_f_running);
        }
    }
    uint8_t  maxWait = 0;
    uint32_t currTime = getAudioCurrentTime();
    bool     ownMutex = (xTaskGetCurrentTaskHandle() == m_audioTaskHandle); // called from audioTask? yes --> ignore the semaphore

    if (ownMutex || xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(1000)) == pdTRUE) {

        if (m_f_running) {
            // R191y: 外部喂数据模式（网络电视）没有自己的网络客户端；stopSong 里
            // 访问 m_client->connected() 会在换台时 panic（实测 PC 落在 Audio.cpp:3217）。
            // 这里按 skipNetwork 跳过所有 m_client 操作，并把 mute 交回调用方管理。
            if (!skipNetwork) m_audio_items.mute = true;
            m_f_running = false;

            if (!skipNetwork && m_client && m_client->connected()) {
                if (isStream()) { info(*this, Audio::evt_info, "Closing web stream \"{}\"", m_lastHost.c_get()); }
                if (isFile()) { info(*this, Audio::evt_info, "Closing web file \"{}\"", m_lastHost.c_get()); }
                m_client->stop();
            }
            if (m_audiofile) {
                info(*this, Audio::evt_info, "Closing audio file \"{}\"", m_audiofile.name());
                m_audiofile.close();
            }
        }
        if (!skipNetwork) releaseStreamClient(); // R394: 停流即回收连接，避免空闲占用

        m_dataMode = AUDIO_NONE;
        m_streamType = ST_NONE;
        m_playlistFormat = FORMAT_NONE;
        // R733（改动二）：切台/停播必须清掉上一台残留的 HLS 封装与 codec 猜测标志。
        // m_f_ts 原本只在分片以 .ts 结尾时才置 true、从不复位 → 播过 TS 台（中国之声）
        // 后再播裸 MP3 台（hndt 音悦台）仍被当 TS 解 → 播不了。
        // m_m3u8Codec 原本只在 redirection 时改 → 上一台设成 MP3 后，切回无 redirection
        // 的 AAC 台会被 4556/6600 带成 MP3 → 卡哑。这里统一复位，下一台按分片物理格式重判。
        m_f_ts = false;
        m_m3u8Codec = CODEC_AAC;
        destroy_decoder();

        if (!ownMutex) { xSemaphoreGive(mutex_audioTaskIsDecoding); }
    } else {
        AUDIO_LOG_WARN("was unable to obtain the semaphore");
        // R647 审查修复（H1c）：等锁超时不能只回收连接——原来本分支跳过
        // m_f_running=false，长持锁窗口（原 newInBuffStart 15s 网络预读）内的
        // 停播/切台会「停播丢失」（旧流继续跑、解码器成孤儿）。运行标志是
        // 单字节写（原子），拉下来让 feed 侧立即停喂数据；解码器销毁留给
        // 下一次正常拿锁的调用/换台路径补齐（M3/H1b 已把长持锁窗口消掉）。
        m_f_running = false;
        // R410(b414): 停播必回收连接。原实现把 releaseStreamClient() 放在拿锁成功
        // 的分支里，audioTask 正解 18000 字节大块时持锁约 1s，停播撞上就 1000ms
        // 超时 → 整块跳过 → 5 条 TLS 连接 + PSRAM 重组缓冲全留着（实测停播后
        // state=IDLE 但 heap 15KB/最大块 7KB，再点播弹「内存不足」）。
        // 连接回收不依赖这把解码锁：feed(m_client->read) 在 NetRadio 播放任务、
        // 与 stopSong 同一任务串行；decode(audioTask) 只读写 InBuff/SamplesBuff，
        // 从不访问 LaneStream；关闭层有 portMUX retired
        // 槽保护跨任务关闭。故超时分支无条件补释放，lock 内那次保持原样（幂等）。
        if (!skipNetwork) releaseStreamClient();
    }
    m_f_lockInBuffer = false;
    return currTime;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::pauseResume() {
    // R647 审查修复（H1d）：原来 take 不检查返回值——超时照样翻转 m_f_running
    // 并清缓冲，退出时无条件 Give 的是可能不属于自己的锁（同 H1a）。超时直接
    // 返回失败，绝不裸闯。
    if (xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ) != pdTRUE) {
        AUDIO_LOG_WARN("pauseResume: audio mutex busy");
        return false;
    }
    bool retVal = false;
    if (isFile() || isStream()) {
        m_f_running = !m_f_running;
        retVal = true;
        if (!m_f_running) {
            m_outBuff.clear();
            memset(m_resamplesBuff.get(), 0, m_resamplesBuffSize * sizeof(int16_t)); // Clear SamplesBuffer
            m_validSamples = 0;
            // R734: 暂停立即静音——清掉 SamplesBuff 里已解码的积压 PCM。原来只清 m_outBuff/
            // m_resamplesBuff，SamplesBuff 残余被 playChunk()(主循环9864/decode7261)继续喂进
            // I2S DMA，表现"点暂停要等缓存播完才停"。reset()=queue.clear() 零新分配；同步清
            // cacheSamples 半途状态(m_caSa/m_validSamples)防恢复后状态错乱。恢复播放从暂停点重新解码继续。
            // 连接/InBuff/解码器一概不动——暂停只是停喂 PCM，不是停流/切台。
            SamplesBuff.reset();
            m_caSa.sourceWordsConsumed = 0;
            m_caSa.resampled = false;
            m_f_firstCacheSamplesCall = true;
        }
    }
    xSemaphoreGive(mutex_audioTask);
    return retVal;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
audiolib::BiquadCoeffs Audio::makeButterworthLPF_Q31(float fs) { // Calculation of the biquad coefficients for the resampler

    float fc = 0.45f * fs;
    if (fc > 20000.0f) fc = 20000.0f; // absolute upper limit (security)
    if (fc < 3000.0f) fc = 3000.0f;   // absolute lower limit (prevents “thin” sound)

    constexpr float Q = 0.70710678f;

    float w0 = 2.0f * M_PI * fc / fs;
    float cw = cosf(w0);
    float sw = sinf(w0);
    float alpha = sw / (2.0f * Q);

    float b0 = (1.0f - cw) * 0.5f;
    float b1 = 1.0f - cw;
    float b2 = (1.0f - cw) * 0.5f;
    float a0 = 1.0f + alpha;
    float a1 = -2.0f * cw;
    float a2 = 1.0f - alpha;

    // normalize
    b0 /= a0;
    b1 /= a0;
    b2 /= a0;
    a1 /= a0;
    a2 /= a0;

    // convert to Q31
    constexpr float Q31 = 2147483648.0f; // 2^31

    audiolib::BiquadCoeffs c;
    c.b0 = (int32_t)lrintf(b0 * Q31);
    c.b1 = (int32_t)lrintf(b1 * Q31);
    c.b2 = (int32_t)lrintf(b2 * Q31);
    c.a1 = (int32_t)lrintf(a1 * Q31);
    c.a2 = (int32_t)lrintf(a2 * Q31);

    return c;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::resampleI2Soutput(audiolib::resampler_t& rs, int32_t* input, uint32_t inputSamples, int32_t* output) {

    auto lerp_q32 = [&](int32_t a, int32_t b, uint32_t frac) -> int32_t { return a + (int32_t)(((int64_t)(b - a) * frac) >> 32); };
    auto biquadProcess = [&](audiolib::Biquad& s, const audiolib::BiquadCoeffs& c, int32_t x) -> int32_t {
        // Q31 signal, Q31 coeffs → Q62 acc
        int64_t acc = (int64_t)c.b0 * x + s.z1;
        s.z1 = (int64_t)c.b1 * x - (int64_t)c.a1 * (acc >> 31) + s.z2;
        s.z2 = (int64_t)c.b2 * x - (int64_t)c.a2 * (acc >> 31);
        int64_t y = acc >> 31;
        if (y > INT32_MAX) return INT32_MAX;
        if (y < INT32_MIN) return INT32_MIN;
        return (int32_t)y;
    };

    uint32_t outFrames = 0;
    uint32_t i = 0;

    // If we have a "last" from the previous frame, start with that
    if (rs.hasLast && inputSamples > 0) {
        int32_t l0 = rs.lastL;
        int32_t r0 = rs.lastR;
        int32_t l1 = input[0];
        int32_t r1 = input[1];

        // Continue processing with the old phase value
        while ((rs.phase >> 32) == 0) {
            uint32_t frac = (uint32_t)rs.phase;
            int32_t  l = lerp_q32(l0, l1, frac);
            int32_t  r = lerp_q32(r0, r1, frac);

            l = biquadProcess(rs.lpLeft, rs.g_lpCoeffs, l);
            r = biquadProcess(rs.lpRight, rs.g_lpCoeffs, r);

            output[outFrames * 2] = l;
            output[outFrames * 2 + 1] = r;
            ++outFrames;

            rs.phase += rs.phaseStep;
        }
        rs.phase -= (1ULL << 32);
        // i remains 0, we haven't used input[0] as "l0" yet!
    }

    // Rest of the frame as usual
    for (; i + 1 < inputSamples; ++i) {
        int32_t l0 = input[i * 2];
        int32_t r0 = input[i * 2 + 1];
        int32_t l1 = input[(i + 1) * 2];
        int32_t r1 = input[(i + 1) * 2 + 1];

        while ((rs.phase >> 32) == 0) {
            uint32_t frac = (uint32_t)rs.phase;
            int32_t  l = lerp_q32(l0, l1, frac);
            int32_t  r = lerp_q32(r0, r1, frac);

            l = biquadProcess(rs.lpLeft, rs.g_lpCoeffs, l);
            r = biquadProcess(rs.lpRight, rs.g_lpCoeffs, r);

            output[outFrames * 2] = l;
            output[outFrames * 2 + 1] = r;
            ++outFrames;

            rs.phase += rs.phaseStep;
        }
        rs.phase -= (1ULL << 32);
    }

    // Save last sample for next frame
    if (inputSamples > 0) {
        rs.lastL = input[(inputSamples - 1) * 2];
        rs.lastR = input[(inputSamples - 1) * 2 + 1];
        rs.hasLast = true;
    }

    return outFrames;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::cacheSamples() {

    if (m_f_firstCacheSamplesCall) {
        m_f_firstCacheSamplesCall = false;
        m_caSa.sourceWordsConsumed = 0;
        m_caSa.resampled = false;
    }
    bool     continueI2S = true;
    int32_t* sourceBuff = nullptr;
    size_t   sourceWords = 0;
    size_t   written = 0;

    //------------------------------------------------------------------------------------------------------------------------------------------------
    if (m_caSa.sourceWordsConsumed == 0 && !m_caSa.resampled) {
        if (m_output_sr && m_output_sr != m_i2s_items.sampleRate) {
            m_validSamples = resampleI2Soutput(m_resampler, m_outBuff.get(), m_validSamples, m_resamplesBuff.get()); // have new amount of samples
            m_caSa.resampled = true;
            sourceBuff = m_resamplesBuff.get();
        } else {
            sourceBuff = m_outBuff.get();
        }
    }
    //------------------------------------------------------------------------------------------------------------------------------------------------
    if (!sourceBuff) { sourceBuff = (m_output_sr && m_output_sr != m_i2s_items.sampleRate) ? m_resamplesBuff.get() : m_outBuff.get(); }
    sourceWords = (size_t)m_validSamples * 2; // always 2 channels

    //------------------------------------------------------------------------------------------------------
    // Decoder -> RingBuffer
    //------------------------------------------------------------------------------------------------------

    written = SamplesBuff.write(sourceBuff + m_caSa.sourceWordsConsumed, sourceWords - m_caSa.sourceWordsConsumed);
    m_caSa.sourceWordsConsumed += written;

    if (m_caSa.sourceWordsConsumed >= sourceWords) {
        m_caSa.sourceWordsConsumed = 0;
        m_validSamples = 0;
        m_caSa.resampled = false;
    }
    return;
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::playChunk() {
    // R734: 暂停立即静音——一处挡全链。playChunk 共有 6 处调用(playAudioData/eof×3/decode/主循环9864)，
    // R680 只在 playAudioData()(5932) 一处加了 !m_f_running guard，其余 5 处暂停后仍把 SamplesBuff
    // 积压 PCM 喂进 I2S DMA，表现就是"点暂停要等缓存播完才停"。pauseResume() 持 mutex_audioTask
    // 翻 m_f_running=false，performAudioTask 也在同一把锁内调 playAudioData→playChunk，无跨任务可见性问题。
    // eof 收尾那 3 处(4959/5076/5598) m_f_running 仍为 true，正常播完残样不受影响。零新分配。
    if (!m_f_running) return;
    // R720 A层探针：每次进 playChunk 记录环形缓冲水位，间隔>100ms/水位见底时即时打印
    r720Tick((uint32_t)SamplesBuff.bufferFilled(), (uint32_t)m_work_words);
    if (SamplesBuff.bufferFilled() == 0) return; // nothing to do

    if (m_f_firstChunkCall) {
        m_f_firstChunkCall = false;
        m_dmaFreeDesc = 0;
        m_audio_items.mute = m_f_mute;
    }

    // --------------------------------- prepare Bluetooth -----------------------------------------
    if (settings.BT_SOURCE && settings.BT_DEV_NANE.valid() && settings.BT_DEV_NANE.strlen()) { // BT_SOURCE is true and has been named
        if (!bt_source.is_init()) {
            bool res = bt_source.init(settings.BT_DEV_NANE);
            if (res) {
                AUDIO_LOG_DEBUG("initialisize Bluetooth source, dev name: {}", settings.BT_DEV_NANE);
                setOutputSampleRate(Audio::SR_44100);
            } else {
                AUDIO_LOG_DEBUG("initialisize Bluetooth source failed");
                settings.BT_SOURCE = false;
                setOutputSampleRate(Audio::SR_ORIGIN);
            }
        }
    } else {
        if (!settings.BT_SOURCE && bt_source.is_init()) {
            bt_source.reset();
            AUDIO_LOG_DEBUG("deactivate Bluetooth source");
        }
    }
    // ----------------------------------------------------------------------------------------------

    bool continueI2S = true;
    m_plCh.err = ESP_OK;

    if (SamplesBuff.bufferFilled()) {
        // R721: GAP(喂流断档>100ms)恢复补喂兜底。audioTask 被 core0 偶发抢占后，
        // DMA 发送完成回调持续 fetch_add 使本计数超过描述符上限；原逻辑直接清零
        // (=empty run)会让恢复后整整一轮不喂流，把「哑一下」再拖一个 DMA 周期。
        // 改为钳制到上限：恢复瞬间立即把 SamplesBuff 积压 PCM 补喂进 DMA。
        // 下方 while 自带 readWords==0 / wordsConsumed==0 双 break，不会越过现有
        // PCM 或 DMA 实际空位；i2s_channel_write 带超时兜底。零新增内存。
        if (m_dmaFreeDesc.load(std::memory_order_acquire) > settings.DMA_DESC_NUM) m_dmaFreeDesc.store(settings.DMA_DESC_NUM, std::memory_order_release);

        while (m_dmaFreeDesc.load(std::memory_order_acquire) > 0) { // m_dmaFreeDesc is atomic!

            //------------------------------------------------------------------------------------------------------
            // RingBuffer -> m_i2sWorkBuff
            //------------------------------------------------------------------------------------------------------
            size_t readWords = std::min(SamplesBuff.bufferFilled(), m_work_words);
            readWords &= ~static_cast<size_t>(1);
            if (readWords == 0) break;
            SamplesBuff.peek_words(m_i2sWorkBuff.get(), readWords);
            //-------------------------------------------------------------------------------------------------------
            // samples manipulation
            //-------------------------------------------------------------------------------------------------------
            audio_process_raw_samples(m_i2sWorkBuff.get(), readWords);

            if (settings.VU_LEVEL) calculateVUlevel(m_i2sWorkBuff.get(), readWords);
            if (settings.SPECTRUM) calculateSpectrum(m_i2sWorkBuff.get(), readWords);
            if (settings.IIR_FILTER) IIR_filter(m_i2sWorkBuff.get(), readWords);
            if (m_f_forceMono) stereo2mono(m_i2sWorkBuff.get(), readWords);
            if (settings.VOLUME_CONTROL) Gain(m_i2sWorkBuff.get(), readWords);
            if (settings.ANTI_AUTOMUTE) antiAutoMute(m_i2sWorkBuff.get(), readWords);
            if (bt_source.connected()) bt_source.getChunk(m_i2sWorkBuff.get(), readWords);

            audio_process_i2s(m_i2sWorkBuff.get(), (int32_t)readWords, &continueI2S);
            //--------------------------------------------------------------------------------------------------------
            // m_i2sWorkBuff -> I2S
            //--------------------------------------------------------------------------------------------------------

            size_t bytesConsumed = 0, wordsConsumed = 0;
            if (continueI2S) {
                size_t validBytes = readWords * sizeof(int32_t);
                m_plCh.err = i2s_channel_write(m_i2s_tx_handle, m_i2sWorkBuff.get(), validBytes, &bytesConsumed, 10);
                wordsConsumed = bytesConsumed / sizeof(int32_t); // `bytesConsumed` is a multiple of 4, given that there are 4 bytes per sample
            } else {
                wordsConsumed = readWords;
            }
            // R720 B层探针：DMA 余量/写失败/部分写/超时，异常才打印(限频1秒)，正常静默
            if (m_plCh.err != ESP_OK || wordsConsumed != readWords) {
                r720DmaWarn((int)m_plCh.err, m_dmaFreeDesc.load(std::memory_order_acquire),
                            (uint32_t)wordsConsumed, (uint32_t)readWords, millis());
            }

            if (wordsConsumed == 0) {
                AUDIO_LOG_DEBUG("i2s write err={:X} consumed={} freeDesc={}", m_plCh.err, bytesConsumed, m_dmaFreeDesc.load());
                m_dmaFreeDesc.fetch_sub(1, std::memory_order_release);
                break;
            }

            if (wordsConsumed != readWords) { AUDIO_LOG_WARN("partial write: {} / {}", bytesConsumed, readWords * sizeof(int32_t)); }

            SamplesBuff.wordsConsumed(wordsConsumed);
            m_dmaFreeDesc.fetch_sub(1, std::memory_order_release);
        }
    }

    //------------------------------------------------------------------------------------------------------------------------------------------------

    if (m_plCh.err == ESP_ERR_INVALID_ARG) AUDIO_LOG_ERROR("NULL pointer or this handle is not tx handle");
    if (m_plCh.err == ESP_ERR_INVALID_STATE) AUDIO_LOG_ERROR("I2S is not ready to write");
    if (m_plCh.err == ESP_ERR_TIMEOUT) AUDIO_LOG_ERROR("Writing timeout, no writing event received from ISR within ticks_to_wait");

    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::loop() {

    get_info();
    if (!m_f_running) return;

    if (m_f_firstLoop) {
        m_f_firstLoop = false;
        memset(&m_lVar, 0, sizeof(m_lVar));
    }

    if (m_playlistFormat != FORMAT_M3U8) { // normal process
        switch (m_dataMode) {
            case AUDIO_LOCALFILE: processLocalFile(); break;
            case HTTP_RESPONSE_HEADER:
                if (!parseHttpResponseHeader()) {
                    if (m_f_timeout && m_lVar.count < 3) {
                        const char* retryHost = m_currentHost.valid() ? m_currentHost.get() : m_lastHost.get();
                        m_f_timeout = false;
                        m_lVar.count++;
                        m_f_running = true; // keep running
                        httpPrint(retryHost);
                    }
                } else {
                    m_lVar.count = 0;
                }
                break;
            case AUDIO_PLAYLISTINIT:
                if (!readPlayListData()) stopSong();
                break;
            case AUDIO_PLAYLISTDATA:
                if (m_playlistFormat == FORMAT_M3U) httpPrint(parsePlaylist_M3U().c_get());
                if (m_playlistFormat == FORMAT_PLS) httpPrint(parsePlaylist_PLS().c_get());
                if (m_playlistFormat == FORMAT_ASX) httpPrint(parsePlaylist_ASX().c_get());
                break;
            case AUDIO_DATA:
                if (isFile()) processWebFile();
                if (isStream()) processWebStream();
                break;
        }
    } else { // m3u8 datastream only
        // R723: 按 RFC 8216 §6.3.4 原文修正 R705/R722 的全局门控。
        // RFC: 首次加载、或重载发现清单有变化 → 至少等 1×T 再重取；
        //      重载发现清单未变化 → 等 0.5×T 再重试（不是 2×T）。
        // 该等待只约束"重取清单"，不约束读响应/取分片/音频输出。
        // 因此 timer 检查只放 AUDIO_PLAYLISTDATA 空窗口分支（局部 break），
        // 不再 switch 前全局 return，避免把已发出的请求响应和分片下载搁置。
        // T = 清单 #EXT-X-TARGETDURATION（R722 解析，默认 5s、clamp 2~20s）。
        static uint8_t m3u8IdlePolls = 0;
        ps_ptr<char> host;
        switch (m_dataMode) {
            case HTTP_RESPONSE_HEADER:
                if (!parseHttpResponseHeader()) {
                    if (m_lVar.count < 3) {
                        m_lVar.count++;
                        m_f_running = true; // keep running
                        httpPrint(m_lastHost.get());
                    } else {
                        stopSong();
                    }
                } else {
                    m_lVar.count = 0;
                    m_f_firstCall = true; // read ID3 header in processWebStreamHLS/TS()
                }
                break;
            case AUDIO_PLAYLISTINIT:
                if (readPlayListData())
                    break;
                else { // readPlayListData == false means connect to m3u8 URL
                    httpPrint(m_m3u8_host.get());
                    m_dataMode = HTTP_RESPONSE_HEADER; // we have a new playlist now
                    break;
                }
            case AUDIO_PLAYLISTDATA:
                host = parsePlaylist_M3U8();
                if (host.valid()) { // host contains the next playlist URL
                    m3u8IdlePolls = 0;
                    m_lVar.no_host_timer = 0;
                    httpPrint(host.get());
                    m_dataMode = HTTP_RESPONSE_HEADER;
                } else { // host == NULL means connect to m3u8 URL
                    // R723: 局部门控——只延迟"重取清单"，绝不暂停读响应/取分片。
                    // 未到期仅 break；已发出的清单请求下一轮立即进入 HTTP_RESPONSE_HEADER。
                    if ((int32_t)(m_lVar.no_host_timer - millis()) > 0) break;
                    // R727(2026-12-17): 修正 R723 把 RFC 8216 §6.3.4 用反的问题——
                    // 规范的"至少等 1×T"是约束【清单未变化时】不要比 target duration
                    // 更频繁地重载；首次加载/清单变化后应立即取下一片，不该先等 1×T。
                    // R723 实现成"首次/变化等 1×T(中国之声 10s)、未变化等 0.5×T"，
                    // 起播实测 1482s 点播→1494s 首分片→1496s 出声=12~14s，其中
                    // 首片前的 1×T 等待是人为拖慢。改为：首次/清单变化(m3u8IdlePolls==0)
                    // 立即重取(waitMs=0)；只有连续空窗口(idle>0)才 0.5×T 退避。
                    // 取到新片的上一个分支已把 m3u8IdlePolls 清零，故"变化后立即取"成立。
                    // 只动这个等待值；分片下载/解码/变频/WiFi/InBuff/连接一概不碰。
                    uint32_t targetMs = (uint32_t)m_m3u8TargetDurationSec * 1000U;
                    uint32_t waitMs = (m3u8IdlePolls > 0) ? (targetMs / 2) : 0;  // R727: 首次立即取，仅连续空窗退避
                    m_lVar.no_host_timer = millis() + waitMs;
                    if (m3u8IdlePolls < 200) m3u8IdlePolls++;
                    httpPrint(m_m3u8_host.get()); // 同一 keep-alive 连接重取清单
                    m_dataMode = HTTP_RESPONSE_HEADER; // we have a new playlist now
                }
                break;
            case AUDIO_DATA:
                if (m_f_ts) {
                    processWebStreamTS(); // aac, mp3 or aacp with ts packets
                } else {
                    processWebStreamHLS(); // aac, mp3 or aacp normal stream
                }
                if (m_f_continue) { // at this point m_f_continue is true, means processWebStream() needs more data
                    m_dataMode = AUDIO_PLAYLISTDATA;
                    m_f_continue = false;
                }
                break;
        }
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::readPlayListData() {

    int32_t      chunkLen = 0;
    uint16_t     readedBytes = 0;
    uint16_t     count = 0;
    ps_ptr<char> pl;
    uint32_t     ctl = 0;
    size_t       plSize = 0;
    uint32_t     t = millis();

    auto detectTimeout = [&](uint32_t t, ps_ptr<char> l) -> bool {
        if (t + 2000 < millis()) {
            AUDIO_LOG_WARN("Timeout while readPlayListData, {}", l);
            if (m_f_chunked) getChunkSize(0, true);
            return true;
        }
        return false;
    };

    if (m_dataMode != AUDIO_PLAYLISTINIT) {
        AUDIO_LOG_ERROR("wrong datamode {}", dataModeStr[m_dataMode]);
        goto exit;
    }

    t = millis();
    while (!m_client->available()) {
        vTaskDelay(2);
        if (detectTimeout(t, "!m_client->available")) goto exit;
    }

    if (m_f_chunked) {
        getChunkSize(0, true);
        chunkLen = getChunkSize(&readedBytes);
        if (chunkLen <= 0) {
            AUDIO_LOG_ERROR("chunked datatransfer but chunkLen is invalid");
            goto exit;
        }
        plSize = chunkLen; // chunkSize is known
    } else if (m_audioFileSize) {
        plSize = m_audioFileSize; // fileSize is known
    } else {
        plSize = m_client->available(); // only avBytes is known
    }

    pl.alloc(2048, "pl");
    // delete all memory in m_playlistContent
    m_playlistContent.clear();

    t = millis();
    while (true) { // outer while
        if (detectTimeout(t, "outer while")) goto exit;
        pl.clear(); // playlistLine

        while (true) { // inner while
            if (detectTimeout(t, "inner while")) goto exit;
            uint16_t pos = 0;
            while (true) { // super inner while :-))
                if (detectTimeout(t, "super inner while")) goto exit;

                if (ctl == plSize) break;
                if (plSize == 0 && client.available() == 0) { // have no contentlength and no chunklen
                    pl[pos] = '\0';
                    break;
                }
                pl[pos] = audioFileRead();
                ctl++;
                if (pl[pos] == '\n') {
                    pl[pos] = '\0';
                    pos++;
                    break;
                }
                if (pl[pos] == '\r') {
                    pl[pos] = '\0';
                    pos++;
                    continue;
                }
                pos++;
                if (pos == 2044) {
                    pos--;
                    continue;
                }
                if (ctl == plSize) {
                    pl[pos] = '\0';
                    break;
                }
            }
            if (pos) {
                pl[pos] = '\0';
                break;
            }
            if (ctl == plSize) break;
        } // inner while
        AUDIO_LOG_DEBUG("PL: {}", pl.c_get());
        if (pl.starts_with_icase("<!DOCTYPE")) {
            AUDIO_LOG_WARN("url is a webpage!");
            goto exit;
        }
        if (pl.starts_with_icase("<html")) {
            AUDIO_LOG_WARN("url is a webpage!");
            goto exit;
        }

        //--------------------------------------------------------------------------------------------------------------
        if (pl.starts_with_icase("#EXT-X-SERVER-CONTROL")) {
            /* The parameter "?_HLS_skip=YES" is an HLS delivery directive that allows a client to request a playlist delta update from the server in order to optimise data transmission.
               Functionality: The server replaces outdated media segments that lie beyond the "skip boundary" with an #EXT-X-SKIP tag, rather than resending the entire playlist content.
               Prerequisites: The playlist must contain an #EXT-X-SERVER-CONTROL tag with the CAN-SKIP-UNTIL attribute and must not be an #EXT-X-ENDLIST tag (i.e. a live stream).
               Effect: This drastically reduces the size of the playlist file and speeds up parsing, which is particularly critical for low-latency HLS with short segments and large DVR windows
               in order to save bandwidth and avoid playback disruptions.
            */
            if (m_playlistFormat == FORMAT_M3U8) {
                if (!m_m3u8_host.ends_with("HLS_skip=YES")) {
                    AUDIO_LOG_DEBUG("#EXT-X-SERVER-CONTROL found");
                    m_m3u8_host.append("?_HLS_skip=YES");
                    m_client->stop();
                    httpPrint(m_m3u8_host.c_get());
                    return true;
                }
            }
        }
        //--------------------------------------------------------------------------------------------------------------

        // AUDIO_LOG_INFO("current playlist line: {}", pl.get());
        if (pl.size() > 0) m_playlistContent.emplace_back(pl);

        // termination conditions
        // 1. The http response header returns a value for contentLength -> read chars until contentLength is reached
        // 2. no contentLength, but Transfer-Encoding:chunked -> compute chunksize and read until chunksize is reached
        // 3. no chunksize and no contentlengt, but Connection: close -> read all available chars
        if (ctl == plSize) {
            if (m_f_chunked) {
                chunkLen = getChunkSize(&readedBytes); // expected: "\r\n\0\r\n\r\n" if ready
                if (chunkLen > 0) {
                    plSize += chunkLen;
                    continue; // next round
                }
            }
            break;
        }
    } // outer while

    m_dataMode = AUDIO_PLAYLISTDATA;
    return true;

exit:
    m_playlistContent.clear();
    m_playlistContent.shrink_to_fit();
    getChunkSize(0, true);
    return false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
ps_ptr<char> Audio::parsePlaylist_M3U() {

    /*
        #EXTM3U
        #EXTINF:-1,DONAU 3 FM
        https://edge64.streamonkey.net/donau3fm-live/stream/aacp?aggregator=smk-m3u-aac
    or
        #EXTM3U
        #EXTINF:0,antenne 1
        https://streams.antenne1.de/a1stg/mp3-128/m3u/
    or
        https://dispatcher.rndfnk.com/br/br1/franken/mp3/mid
    or
        http://user:password@server.com:8080/live/stream1.ts

    */

    bool         isM3U = false;
    ps_ptr<char> host = {};

    size_t lines = m_playlistContent.size();

    // for (size_t i = 0; i < lines; i++) { AUDIO_LOG_INFO("M3U Line {}; {}", i, m_playlistContent[i]); }

    for (size_t i = 0; i < lines; i++) {
        if (m_playlistContent[i].contains("#EXTM3U")) {
            isM3U = true;
            continue;
        }
        if (isM3U) {
            if (m_playlistContent[i].contains("#EXTINF:")) {
                int16_t pos = m_playlistContent[i].index_of(","); // Comma in this line?
                if (pos > 0) {
                    // Show artist and title if present in metadata
                    info(*this, Audio::evt_id3data, "{}", m_playlistContent[i].substr(pos + 1));
                }
            }
            if (m_playlistContent[i].starts_with("#")) { // Commentline?
                continue;
            }
        }
        if (m_playlistContent[i].index_of("http") >= 0) {
            host = m_playlistContent[i];
            host.trim();
            return host;
        }
    }
    return {};
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
ps_ptr<char> Audio::parsePlaylist_PLS() {
    /*
        [playlist]
        NumberOfEntries=2
        Version=2

        File1=D:\Eigene Musik\album.flac
        Title1=Local Album
        Length1=3487

        File2=http://streamexample.com:80
        Title2=My Favorite Online Radio
        Length1=-1
    */

    struct ASXEntry {
        ps_ptr<char> title;
        ps_ptr<char> file;
        ps_ptr<char> length;
        uint16_t     sequenceNr;
    };
    std::deque<ASXEntry> entries;
    bool                 isPLS = false;

    uint16_t lines = m_playlistContent.size();

    for (int i = 0; i < lines; i++) { AUDIO_LOG_DEBUG("PLS Line {}: {}", i, m_playlistContent[i]); }

    auto sequenceNr_to_entryNr = [&](uint16_t sequenceNr) -> uint16_t {
        for (uint16_t i = 0; i < entries.size(); i++) {
            if (sequenceNr == entries[i].sequenceNr) return i;
        }
        entries.emplace_back();
        uint16_t s = entries.size() - 1;
        entries[s].sequenceNr = sequenceNr;
        return s;
    };

    for (int i = 0; i < lines; i++) {
        ps_ptr<char> seq_str = {};
        ps_ptr<char> seqPart = {};
        int32_t      seqNr = -1;
        int16_t      pos = -1;
        int16_t      entryNr = -1;

        if (m_playlistContent[i].contains("[playlist]")) {
            isPLS = true;
            continue;
        }
        if (isPLS) {
            if (m_playlistContent[i].starts_with_icase("File")) {
                pos = m_playlistContent[i].index_of("=");
                if (pos < 4) continue; // no '=' found, or line too short — skip this line safely
                seq_str = m_playlistContent[i].substr(4, pos - 4);
                seqNr = m_playlistContent[i].substr(4, pos - 4).to_int32();
                entryNr = sequenceNr_to_entryNr(seqNr);
                seqPart = m_playlistContent[i].substr(pos + 1);
                entries[entryNr].file = m_playlistContent[i].substr(pos + 1);
                continue;
            }
            if (m_playlistContent[i].starts_with_icase("Title")) {
                pos = m_playlistContent[i].index_of("=");
                seq_str = m_playlistContent[i].substr(5, pos - 5);
                seqNr = m_playlistContent[i].substr(5, pos - 5).to_int32();
                entryNr = sequenceNr_to_entryNr(seqNr);
                seqPart = m_playlistContent[i].substr(pos + 1);
                entries[entryNr].title = m_playlistContent[i].substr(pos + 1);
                continue;
            }
        }
    }

    for (int i = 0; i < entries.size(); i++) {
        ps_ptr<char> title = entries[i].title;
        ps_ptr<char> file = entries[i].file;

        if (file.valid()) {
            if (entries[i].title.valid()) info(*this, Audio::evt_name, "{}", entries[i].title);
            return entries[i].file;
        }
    }
    return {};
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
ps_ptr<char> Audio::parsePlaylist_ASX() { // Advanced Stream Redirector
    /*
        <asx version="3.0">
            <title>Meine Wiedergabeliste</title>
            <entry>
                <title>Lied 1</title>
                <author>Künstler 1</author>
                <ref href="http://example.com/stream1.wma" />
            </entry>
            <entry>
                <title>Lied 2</title>
                <author>Künstler 2</author>
                <ref href="http://example.com/stream2.wmv" />
            </entry>
        </asx>
    */

    struct ASXEntry {
        ps_ptr<char> title;
        ps_ptr<char> author;
        ps_ptr<char> url;
    };
    std::deque<ASXEntry> entries;
    bool                 inASX = false;
    bool                 inEntry = false;
    uint16_t             lines = m_playlistContent.size();

    for (int i = 0; i < lines; i++) {
        auto& line = m_playlistContent[i];
        if (line.index_of_icase("<asx") >= 0) {
            inASX = true;
            continue;
        }

        if (line.index_of_icase("</asx") >= 0) {
            inASX = false;
            break;
        }

        if (!inASX) continue;

        if (line.index_of_icase("<entry") >= 0) {
            entries.emplace_back();
            inEntry = true;
            continue;
        }

        if (line.index_of_icase("</entry") >= 0) {
            inEntry = false;
            continue;
        }

        if (!inEntry) continue;

        if (line.index_of_icase("<title") >= 0) {
            int begin = line.index_of(">") + 1;
            int len = line.last_index_of("<") - begin;
            if (len > 0) entries.back().title = line.substr(begin, len);
        }

        if (line.index_of_icase("<author") >= 0) {
            int begin = line.index_of_icase("<author") + 8;
            int len = line.index_of_icase("</author") - begin;
            if (len > 0) entries.back().author = line.substr(begin, len);
        }

        if (line.index_of_icase("<ref") >= 0) {
            int begin = line.index_of("\"") + 1;
            int len = line.last_index_of("\"") - begin;
            if (len > 0) entries.back().url = line.substr(begin, len);
        }
    }

    for (int i = 0; i < entries.size(); i++) {
        AUDIO_LOG_INFO("title: {}", entries[i].title);
        AUDIO_LOG_INFO("author: {}", entries[i].author);
        AUDIO_LOG_INFO("url: {}", entries[i].url);
    }

    for (int i = 0; i < entries.size(); i++) {
        if (entries[i].url.valid()) {
            info(*this, Audio::evt_name, "{}", entries[i].title);
            return entries[i].url;
        }
    }
    return {};
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
uint16_t Audio::accomplish_m3u8_url() {

    for (uint16_t i = 0; i < m_linesWithURL.size(); i++) {

        ps_ptr<char> tmp;

        if (!m_linesWithURL[i].starts_with("http")) { //  playlist:   http://station.com/aaa/bbb/xxx.m3u8
                                                      //  chunklist:  http://station.com/aaa/bbb/ddd.aac
                                                      //  result:     http://station.com/aaa/bbb/ddd.aac
            tmp = m_m3u8_host;
            if (m_linesWithURL[i][0] != '/') { //  playlist:   http://station.com/aaa/bbb/xxx.m3u8  // tmp
                                               //  chunklist:  ddd.aac                              // m_linesWithURL[i]
                                               //  result:     http://station.com/aaa/bbb/ddd.aac   // m_linesWithURL[i]
                int idx = tmp.last_index_of('/');
                tmp[idx + 1] = '\0';
                tmp.append(m_linesWithURL[i].get());
                m_linesWithURL[i].clone_from(tmp);
                continue;
            } else { //  playlist:   http://station.com/aaa/bbb/xxx.m3u8
                     //  chunklist:  /aaa/bbb/ddd.aac
                     //  result:     http://station.com/aaa/bbb/ddd.aac
                int idx = tmp.index_of('/', 8);
                tmp[idx] = '\0';
                tmp.append(m_linesWithURL[i].get());
                m_linesWithURL[i].clone_from(tmp);
                continue;
            }
        } else { /* nothing todo*/
            continue;
        }
    }
    // for(uint16_t i = 0; i < m_linesWithURL.size(); i++) m_linesWithURL[i].println();
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int16_t Audio::prepare_first_m3u8_url(ps_ptr<char>& playlistBuff) {
    // in m_lineswithURL, searches for the first new URL through the recent URL.
    // URLs that have already been used are removed from the DEQUE
    // If all URLs are new, there is nothing to do and 0 is returned.
    // no new URL is found -1 returned
    int idx = -1;
    for (int i = 0; i < m_linesWithURL.size(); i++) {
        if (playlistBuff.equals(m_linesWithURL[i].get())) idx = i;
    }
    if (idx == -1) {
        AUDIO_LOG_DEBUG("nothing found, all entries are new");
        return 0;
    }
    if (idx == m_linesWithURL.size()) {
        AUDIO_LOG_DEBUG("only last entry found, nothing is new");
        return -1;
    }
    for (int j = 0; j < idx + 1; j++) { m_linesWithURL.pop_front(); }
    AUDIO_LOG_DEBUG("{} entries are known and removed", idx + 1);
    return idx + 1;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
ps_ptr<char> Audio::parsePlaylist_M3U8() {
    // example: audio chunks
    // #EXTM3U
    // #EXT-X-TARGETDURATION:10
    // #EXT-X-MEDIA-SEQUENCE:163374040
    // #EXT-X-DISCONTINUITY
    // #EXTINF:10,title="text=\"Spot Block End\" amgTrackId=\"9876543\"",artist=" ",url="length=\"00:00:00\""
    // http://n3fa-e2.revma.ihrhls.com/zc7729/63_sdtszizjcjbz02/main/163374038.aac
    // #EXTINF:10,title="text=\"Spot Block End\" amgTrackId=\"9876543\"",artist=" ",url="length=\"00:00:00\""
    // http://n3fa-e2.revma.ihrhls.com/zc7729/63_sdtszizjcjbz02/main/163374039.aac

    // #EXTM3U
    // #EXT-X-VERSION:3
    // #EXT-X-MEDIA-SEQUENCE:0
    // #EXT-X-TARGETDURATION:4
    // #EXTINF:3.997,90s90s - Rock
    // #EXT-X-PROGRAM-DATE-TIME:2025-08-17T14:08:21.088877044Z
    // https://hz71.streamabc.net/hls/d2gu4l4peavc72tgotd0/regc-90s90srock1436287-mp3-192-2191420/0.mp3
    // #EXTINF:3.997,90s90s - Rock
    // #EXT-X-PROGRAM-DATE-TIME:2025-08-17T14:08:24.088877044Z
    // https://hz71.streamabc.net/hls/d2gu4l4peavc72tgotd0/regc-90s90srock1436287-mp3-192-2191420/1.mp3
    // #EXTINF:3.997,90s90s - Rock
    // #EXT-X-PROGRAM-DATE-TIME:2025-08-17T14:08:28.088877044Z
    // https://hz71.streamabc.net/hls/d2gu4l4peavc72tgotd0/regc-90s90srock1436287-mp3-192-2191420/2.mp3
    // #EXTINF:3.997,90s90s - Rock
    // #EXT-X-PROGRAM-DATE-TIME:2025-08-17T14:08:32.088877044Z
    // https://hz71.streamabc.net/hls/d2gu4l4peavc72tgotd0/regc-90s90srock1436287-mp3-192-2191420/3.mp3

    if (!m_lastHost.valid()) {
        AUDIO_LOG_ERROR("m_lastHost is NULL");
        return {};
    } // guard

    uint32_t lines = m_playlistContent.size();
    bool     f_haveRedirection = false;

    if (lines) {
        bool addNextLine = false;
        m_linesWithURL.clear();
        m_linesWithEXTINF.clear();
        for (uint32_t i = 0; i < lines; i++) {
            // AUDIO_LOG_INFO("pl{} = {}", i, m_playlistContent[i].get());
            if (m_playlistContent[i].starts_with("#EXT-X-TARGETDURATION:")) { // R722: RFC 8216 target duration
                int td = 0;
                if (sscanf(m_playlistContent[i].get() + strlen("#EXT-X-TARGETDURATION:"), "%d", &td) == 1 && td >= 2 && td <= 20) {
                    m_m3u8TargetDurationSec = (uint8_t)td; // clamp 2~20s，异常/缺失保持默认或上次有效值
                }
            }
            if (m_playlistContent[i].starts_with("#EXT-X-STREAM-INF:")) { f_haveRedirection = true; /*AUDIO_LOG_ERROR("we have a redirection");*/ }
            if (addNextLine) {
                if (m_playlistContent[i].starts_with("#EXT-X-PROGRAM-DATE-TIME:")) continue; // skip this line
                addNextLine = false;
                // size_t len = strlen(linesWithSeqNr[idx].get()) + strlen(m_playlistContent[i].get()) + 1;
                m_linesWithURL.emplace_back(m_playlistContent[i]);
            }
            if (m_playlistContent[i].starts_with("#EXTINF:")) {
                m_linesWithEXTINF.emplace_back(m_playlistContent[i]);
                addNextLine = true;
            }
        }
        if (!f_haveRedirection) {
            accomplish_m3u8_url();
            prepare_first_m3u8_url(m_playlistBuff);
            m_playlistContent.clear();
        }
    }

    for (int i = 0; i < m_linesWithURL.size(); i++) { /*AUDIO_LOG_INFO("{}", m_linesWithURL[i].get())*/
        ;
    }
    for (int i = 0; i < m_linesWithEXTINF.size(); i++) { /*AUDIO_LOG_INFO("{}", m_linesWithEXTINF[i].get());*/
        showstreamtitle(m_linesWithEXTINF[i].get());
    }

    if (f_haveRedirection) {
        m_m3u8_host = m3u8redirection(&m_m3u8Codec);
        m_playlistContent.clear();
        return {};
    }

    if (m_codec == CODEC_NONE) {
        m_codec = CODEC_AAC;
        if (m_m3u8Codec == CODEC_MP3) m_codec = CODEC_MP3;
    } // if we have no redirection
      //----------------------------------------------------------------------------------------------------------------------------------------------------

    if (m_linesWithURL.size() > 0) {
        ps_ptr<char> playlistBuff;
        if (m_linesWithURL[0].valid()) {
            playlistBuff = m_linesWithURL[0];
            m_linesWithURL.pop_front();
            m_linesWithURL.shrink_to_fit();
        }
        AUDIO_LOG_DEBUG("now playing {}", playlistBuff.get());
        // R733（改动一）：按分片 URL 的物理后缀自动判封装与 codec，不再只靠 m3u8 文本/Content-Type 猜。
        // 依据（抓真实流坐实）：hndt 音悦台分片是 media-*.mp3（物理头 ID3...=裸 MP3），
        // 中国之声分片是 *.ts（物理头 0x47=TS 封装，内部 AAC 由 PMT streamType 定）。
        // 每次取分片先清 m_f_ts，避免上一台 TS 标志残留（改动二 stopSong 也清，双保险）。
        m_f_ts = false;
        if (playlistBuff.ends_with("ts") || playlistBuff.contains(".ts?") > 0) {
            m_f_ts = true;   // TS 封装：交给 ts_parsePacket 的 PMT streamType 判 AAC/MP3
        } else if (playlistBuff.ends_with("mp3") || playlistBuff.contains(".mp3?") > 0) {
            m_codec = CODEC_MP3;  // 裸 MP3 分片
        } else if (playlistBuff.ends_with("aac") || playlistBuff.contains(".aac?") > 0) {
            m_codec = CODEC_AAC;  // 裸 AAC 分片
        } else if (playlistBuff.ends_with("m4a") || playlistBuff.contains(".m4a?") > 0) {
            m_codec = CODEC_M4A;  // M4A 分片
        }
        AUDIO_LOG_WARN("R733 seg fmt: m_f_ts={} m_codec={} url={}",
                       (int)m_f_ts, (int)m_codec, playlistBuff.get());
        m_playlistBuff = playlistBuff;
        return playlistBuff;
    }
    return {};
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————

ps_ptr<char> Audio::m3u8redirection(uint8_t* codec) {
    // example: redirection
    // #EXTM3U
    // #EXT-X-STREAM-INF:BANDWIDTH=117500,AVERAGE-BANDWIDTH=117000,CODECS="mp4a.40.2"
    // 112/playlist.m3u8?hlssid=7562d0e101b84aeea0fa35f8b963a174
    // #EXT-X-STREAM-INF:BANDWIDTH=69500,AVERAGE-BANDWIDTH=69000,CODECS="mp4a.40.5"
    // 64/playlist.m3u8?hlssid=7562d0e101b84aeea0fa35f8b963a174
    // #EXT-X-STREAM-INF:BANDWIDTH=37500,AVERAGE-BANDWIDTH=37000,CODECS="mp4a.40.29"
    // 32/playlist.m3u8?hlssid=7562d0e101b84aeea0fa35f8b963a174

    if (!m_lastHost.valid()) {
        AUDIO_LOG_ERROR("m_lastHost is empty");
        return {};
    } // guard
    const char codecString[9][11] = {
        "mp4a.40.34", // mp3 stream
        "mp4a.40.01", // AAC Main
        "mp4a.40.2",  // MPEG-4 AAC LC
        "mp4a.40.02", // MPEG-4 AAC LC, leading 0 for Aud-OTI compatibility
        "mp4a.40.29", // MPEG-4 HE-AAC v2 (AAC LC + SBR + PS)
        "mp4a.40.42", // xHE-AAC
        "mp4a.40.5",  // MPEG-4 HE-AAC v1 (AAC LC + SBR)
        "mp4a.40.05", // MPEG-4 HE-AAC v1 (AAC LC + SBR), leading 0 for Aud-OTI compatibility
        "mp4a.67",    // MPEG-2 AAC LC
    };

    uint16_t choosenLine = 0;
    uint16_t plcSize = m_playlistContent.size();
    int8_t   cS = 100;

    for (uint16_t i = 0; i < plcSize; i++) { // looking for lowest codeString
        if (m_playlistContent[i].contains("CODECS=\"mp4a")) {
            for (uint8_t j = 0; j < 9; j++) {
                if (m_playlistContent[i].contains(codecString[j])) {
                    if (j < cS) {
                        cS = j;
                        choosenLine = i;
                    }
                }
            }
        }
    }
    if (cS == 0)
        *codec = CODEC_MP3;
    else if (cS < 100)
        *codec = CODEC_AAC;

    if (cS == 100) {                             // "mp4a.xx.xx" not found
        *codec = CODEC_AAC;                      // assume AAC
        for (uint16_t i = 0; i < plcSize; i++) { // we have no codeString, looking for "http"
            if (m_playlistContent[i].contains("#EXT-X-STREAM-INF")) { choosenLine = i; }
        }
    }
    // R732-P1（只读取证）：M3U8 主列表 CODECS 文本判出的 codec。cS=0→MP3,<100→AAC,100→无CODECS字段默认AAC
    AUDIO_LOG_WARN("R732-P1 m3u8Redir cS={} -> codec={} (0=MP3 other=AAC 100=assumeAAC) plcLines={}",
                   (int)cS, (int)*codec, (int)plcSize);

    choosenLine++; // next line is the redirection url

    ps_ptr<char> result;
    ps_ptr<char> line;
    line.clone_from(m_playlistContent[choosenLine]);

    if (line.starts_with("../")) {
        // ../../2093120-b/RISMI/stream01/streamPlaylist.m3u8
        while (line.starts_with("../")) { line.remove_prefix("../"); }
        result.clone_from(m_currentHost);
        int idx = result.last_index_of('/');
        if (idx > 0 && (size_t)idx != result.strlen() - 1) result.truncate_at((size_t)idx + 1);
        result.append(line.get());
    } else if (!line.starts_with_icase("http")) {

        // http://arcast.com.ar:1935/radio/radionar.stream/playlist.m3u8               m_lastHost
        // chunklist_w789468022.m3u8                                                   line
        // http://arcast.com.ar:1935/radio/radionar.stream/chunklist_w789468022.m3u8   --> result

        result.clone_from(m_currentHost);
        int pos = m_currentHost.last_index_of('/');
        if (pos > 0) {
            result.truncate_at((size_t)pos + 1);
            result.append(line.get());
        }
    } else {
        result.clone_from(line);
    }

    return result; // it's a redirection, a new m3u8 playlist
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
/*

                              m_audioFilePosition
                                      |
    |-------------------------------- ▼ -----------------------------------------------------------------------------------|
    |                                                                                                                      |
    |<------------------------------------------------- m_audioFileSize -------------------------------------------------->|
    |        m_audioDataStart                                                                                              |
    |               |                                                                                                      |
    |               ▼                                                                                                      |
    |               |<--------------------------------- m_audioDataSize ------------------------------------->|            |
    ▼               ▼                                                                                         ▼            ▼
    +——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————+
    | audio header  |                           audio data block                                              | other data |
    +——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————+
                    ▲                                                                                         ▲
                    |--------------------------------------- ▲ -----------------------------------------------|
                                                             |
                                                      m_audioDataReadPtr


    m_audioFilePosition is the position of the read/write pointer within the entire file
    m_audioFileSize contains the total length of the file
    m_audioDataStart is the start of the audio block; it is also the size of the audio header
    m_audioDataSize contains the length of the audio block
    m_audioDataReadPtr is the read pointer within the audio block
*/
// R165 临时诊断：插曲/换曲起播后 5 秒内的 underrun（缓冲空）次数与首声耗时，
// 写进 /log。判定：under>0 = 缓冲露底（把起播门槛抬到 32KB 有效）；
//       under=0 且 first 约 2 秒 = 取流慢（预缓冲只把等待前移）。确认后删除。
// （声明置于 processLocalFile 之前：processLocalFile 与 processWebFile 都要用，C++ 须先声明。）
static uint32_t r165StartMs = 0;
static uint32_t r165FirstMs = 0;
static uint16_t r165Under = 0;
static bool r165FirstSeen = false;
static bool r165Active = false;
static bool r165Done = false;

// R588 稳态取流/水位诊断探针（只加日志，不改任何播放逻辑）。
// 每 2 秒打一行：水位数、本窗口取流字节、解码门槛、音频位置。
// bufferFilledNonBlocking() 是 R409 专为「主循环别被 audioTask 持锁卡住」做的非阻塞只读版。
static uint32_t r588LastLogMs = 0;
static uint32_t r588WinBytes = 0;   // 本 2 秒窗口累计取流字节
// R675 令牌桶限速：严格 ≤360k/s。令牌按真实经过时间以 368640 B/s 补充，
// 桶顶=1 秒额度；取流后按实际取到的字节扣减。R674 的「窗口用尽后保底 16384」
// 会在同秒后续调用中继续放数据、突破 360k 上限，这里去掉保底。
static uint32_t r675Tokens = 0;         // 当前可用令牌(字节)
static uint32_t r675LastMs = 0;         // 上次补充令牌时间戳
static uint32_t r681LastRate = 0;       // R681：本轮流速档位(字节/秒)，只供 R588 日志显示

void Audio::processLocalFile() {
    if (!(m_audiofile && m_f_running && m_dataMode == AUDIO_LOCALFILE)) return; // guard

    m_prlf.availableBytes = 0;
    m_prlf.bytesAddedToBuffer = 0;

    // R169 diag: header-phase read/parse accounting (reset per file)
    static uint32_t dbgHdrReads, dbgHdrReadUs, dbgHdrBytes;
    static uint32_t dbgAhCalls, dbgAhUs;

    if (m_f_firstCall) { // runs only one time per connection, prepare for start
        m_f_firstCall = false;
        m_f_stream = false;
        m_prlf.audioHeaderFound = false;
        m_prlf.newFilePos = 0;
        m_prlf.ctime = millis();
        m_audioFilePosition = 0;
        m_audioDataSize = 0;
        m_audioDataStart = 0;
        m_f_allDataReceived = false;
        // R249: 本地/SMB 路径的头部超时跟播客 processWebFile 对齐——90 秒「无进展」
        // 才判死，读到数据就重新计时。原 40 秒「绝对超时」从打开文件起算、中途
        // 读到数据也不重置：gdg.m4a 这类内嵌歌词/大封面的文件，SMB 读 2MB ID3 +
        // 两次 74773 回跳就吃掉大半时间，40 秒一到直接判「无法解码」，但其实音频
        // 还没读到。播客那条路径本来就是 90s + 读到数据重置，所以同一个文件在
        // 播客能播、在本地不能播。这里只改本地路径，不碰播客 m_pwf.timeout。
        m_prlf.timeout = 90000; // ms (R249: no-progress timeout; reset on every read)
        dbgHdrReads = dbgHdrReadUs = dbgHdrBytes = 0;
        dbgAhCalls = dbgAhUs = 0;
        // R165：本地/SMB 路径也起算首声耗时与起播 5 秒内 underrun（镜像 processWebFile）。
        r165StartMs = millis();
        r165FirstMs = 0;
        r165Under = 0;
        r165FirstSeen = false;
        r165Active = true;
        r165Done = false;
    }

    // R490: 本地/SMB 文件播放中(m_f_stream=true)快进/快退的真跳转消费点，
    // 与 processWebFile 镜像。setTimeOffset 只写位置，旧的消费关在下方
    // if(!m_f_stream) 分支里，播放中永远进不去。这里在取流前消费：
    // newInBuffStart 内部拿 mutex + 置 m_f_lockInBuffer 挡住 audioTask 解码，
    // 完成文件 seek / InBuff.reset() / 解码器 clear / M4A stsz 对齐 / 进度还原。
    // 本地文件失败回退音频起点重读（softFail=true，不切集）。
    if (m_f_stream && m_f_seekPending) {
        m_f_seekPending = false;
        const uint32_t seekTarget = (uint32_t)m_resumeFilePos;
        m_resumeIsMemory = true;                   // 本地失败回退起点，不 stopSong
        int32_t newPos = -1;
        const bool jumped = applyResumeAfterHeader(&newPos, true);
        if (jumped) {
            AUDIO_LOG_WARN("R490 local mid-play seek OK target={} landed={}",
                           (unsigned long)seekTarget, (unsigned long)newPos);
        } else {
            AUDIO_LOG_WARN("R490 local mid-play seek FAIL target={} -> restart",
                           (unsigned long)seekTarget);
        }
        return;   // 本轮暂停取流，下一轮从新位置继续
    }

    // R450: 记忆播放/断流续播的跳转挪到音频头解析完成之后（见下方
    // applyResumeAfterHeader）。连接阶段 controlCounter 还没到 100，此时调
    // newInBuffStart 必被守卫挡回，正是记忆播放一直从头播的根因。

    m_prlf.availableBytes = min(InBuff.writeSpace(), (size_t)(m_audioFileSize - m_audioFilePosition));
    uint32_t _dbgT0 = micros();
    m_prlf.bytesAddedToBuffer = audioFileRead(InBuff.getWritePtr(), min(m_prlf.availableBytes, (uint32_t)UINT16_MAX));
    uint32_t _dbgT1 = micros();
    if (m_prlf.bytesAddedToBuffer > 0) {
        InBuff.bytesWritten(m_prlf.bytesAddedToBuffer);
        // R249: 有数据在流动就不算卡死，重置无进展计时（镜像播客 m_pwf.ctime 的处理）。
        // 慢但正常的 SMB 大文件能等得起；真坏文件（一直读不到数据）90 秒照样判死。
        m_prlf.ctime = millis();
    }
    if (!m_f_stream) { dbgHdrReads++; dbgHdrReadUs += _dbgT1 - _dbgT0; dbgHdrBytes += m_prlf.bytesAddedToBuffer; }
    if (m_audioDataSize && m_audioFilePosition >= m_audioDataSize) {
        if (!m_f_allDataReceived) m_f_allDataReceived = true;
    }
    if (!m_audioDataSize && m_audioFilePosition == m_audioFileSize) {
        if (!m_f_allDataReceived) m_f_allDataReceived = true;
    }
    // AUDIO_LOG_DEBUG("m_audioFilePosition {} >= m_audioDataSize {}, m_f_allDataReceived {}", m_audioFilePosition, m_audioDataSize, m_f_allDataReceived);

    if (!m_decoder && InBuff.bufferFilled() > 127) {
        if (!initializeDecoder()) return;
        m_prlf.maxFrameSize = InBuff.getMaxBlockSize();
    }

    if (!m_f_stream) {
        if (m_controlCounter != 100) {
            if (m_f_ogg) { m_controlCounter = 100; }
            if ((millis() - m_prlf.ctime) > m_prlf.timeout) {
                AUDIO_LOG_ERROR("audioHeader reading timeout");
                m_f_running = false;
                goto exit;
            }
            if (InBuff.bufferFilled() > m_prlf.maxFrameSize || (InBuff.bufferFilled() == m_audioFileSize) || m_f_allDataReceived) { // at least one complete frame or the file is smaller
                uint32_t _dbgA0 = micros();
                InBuff.bytesWasRead(readAudioHeader(InBuff.readSpace()));
                dbgAhCalls++; dbgAhUs += micros() - _dbgA0;
            }
            // R249 / 规则 29：本地/SMB 路径也掐封面。镜像播客 processWebFile 的
            // R213/R215——非渐进 M4A 只要 ASC + mdat 位置 + stsz 分帧表齐全，
            // 就直接 seek 回 mdat 起播，不再把尾部 moov 里的 udta/meta/ilst/covr
            // 封面读进 InBuff（封面只记位置、不消费，播放用不上）。此前本地路径
            // 完全没有这套逻辑，gdg.m4a 这类内嵌封面文件只能逐字节读完整头部，
            // 40 秒绝对超时一到就误判「无法解码」。只改本地路径，m_prlf.ctime；
            // stsz 10 秒不来就放弃 seek 表直接起播（牺牲断点精度保住能听），
            // audioFileSeek 失败则回退原状态机，绝不破坏播放。
            if (m_codec == CODEC_M4A && !m_m4aHdr.progressive && m_controlCounter != 100) {
                const bool hdrInfoReady = m_M4A_ascLen > 0 && m_m4aHdr.objectTypeIndicator &&
                                          m_m4aHdr.mdat_startPos > 0 && m_m4aHdr.sizeof_mdat > 8;
                const bool stszReady = m_m4aHdr.stsz_num_entries > 0 && m_m4aHdr.stsz_table_pos > 0;
                if (!hdrInfoReady || stszReady || m_controlCounter == 100) {
                    m4aHdrStallSince = 0;
                } else if (!m4aHdrStallSince) {
                    m4aHdrStallSince = millis();
                }
                const bool stszLate = hdrInfoReady && !stszReady && m4aHdrStallSince &&
                                      (uint32_t)(millis() - m4aHdrStallSince) >= 10000;
                if (hdrInfoReady && (stszReady || stszLate)) {
                    AUDIO_LOG_WARN("R249 local skipCover stszLate={} -> mdat {}",
                                   (int)stszLate, (unsigned long)m_m4aHdr.mdat_startPos);
                    if (audioFileSeek(m_m4aHdr.mdat_startPos) >= 0) {
                        InBuff.reset();
                        m_f_allDataReceived = false;
                        m_prlf.ctime = millis();
                        m_audioDataStart = m_m4aHdr.mdat_startPos;
                        m_audioDataSize = m_m4aHdr.sizeof_mdat - 8;
                        if (stszReady) {
                            m_stsz_numEntries = m_m4aHdr.stsz_num_entries;
                            m_stsz_position = m_m4aHdr.stsz_table_pos;
                        } else {
                            m_stsz_numEntries = 0;
                            m_stsz_position = 0;
                            AUDIO_LOG_WARN("R249 local no stsz table, resume/seek degraded");
                        }
                        if (m_audio_file_duration)
                            m_nominal_bitrate = (m_audioDataSize * 8) / m_audio_file_duration;
                        m_controlCounter = M4A_OKAY;
                        return;
                    }
                    AUDIO_LOG_ERROR("R249 local back-to-mdat failed at {}",
                                    (unsigned long)m_m4aHdr.mdat_startPos);
                }
            }
            if (m_controlCounter == 100) {
                if (m_audioDataStart > 0) { m_prlf.audioHeaderFound = true; }
                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
            }
            return;
        } else {
            // R450: 头已解析完成（controlCounter==100），现在执行记忆播放/断流
            // 续播跳转。失败时 softFail 回退到音频起点重读、不 stopSong，不会
            // 被 NetRadio 误判为「播完」而切下一集。成功后本轮直接返回，下一轮
            // 重新预缓冲并从续播点出声。
            if (m_resumeFilePos >= 0) {
                const bool jumped = applyResumeAfterHeader(&m_prlf.newFilePos);
                m_resumeFilePos = -1;        // 无论成败只尝试一次，守卫不满足也不残留
                if (jumped) return;
            }
            // R165：头解析完后先预缓冲再出声。B 计划跳过 ID3 后 InBuff 只剩 ~262KB，
            // seek 后 SMB 补数偏慢；InBuff 瞬时跌破 getMaxBlockSize()(MP3=18KB) 时
            // playAudioData() 会静默不解码（要求 >= maxBlockSize），SamplesBuff 供不上
            // → 切歌前 2 秒卡顿。镜像 processWebFile 的预缓冲门槛，但本地/SMB 取数是
            // 离散 64KB 块且 seek 后偏慢，门槛要比 web 的 2*maxBlockSize(≈36KB) 高。
            if (m_resumeFilePos == -1 && !m_f_allDataReceived) {
                // R171 紧急修正：预缓冲必须有硬超时与容量上限。b174 的 512KB 门槛在慢
                // 网盘上迟迟攒不满，而 playAudioData() 在 !m_f_stream 时直接 return、
                // 完全不出声 → NetRadio 45s 看门狗(!fileHadAudio)把每一首都判为「无音频」
                // 踢出播放，表现为「所有播放器页面都未在播放」。现在目标降到 96KB
                // （约 2~3s @320k，足够消除起播露底）、不超过 InBuff 容量一半、最多等
                // 2.5s，到点无论攒多少都出声，任何情况下都不会锁死播放。
                size_t prebuf = 96u * 1024u;
                const size_t cap = InBuff.getBufsize();
                if (cap && prebuf > cap / 2) prebuf = cap / 2;
                const uint32_t waited = (uint32_t)(millis() - r165StartMs);
                if (waited < 2500 && InBuff.bufferFilled() < prebuf &&
                    InBuff.bufferFilled() < m_audioFileSize) {
                    return; // loop() 继续填 InBuff；攒够 96KB 或等满 2.5s 即出声
                }
                if (waited >= 2500) {
                    AUDIO_LOG_WARN("PREBUF timeout {}ms fill={} -> play anyway",
                                   (unsigned long)waited, (int)InBuff.bufferFilled());
                }
            }
            m_f_stream = true;
            AUDIO_LOG_WARN("HDR ready reads={} readT={}ms bytes={} ahCalls={} ahT={}ms fill={}",
                           (unsigned)dbgHdrReads, (unsigned)(dbgHdrReadUs / 1000), (unsigned)dbgHdrBytes,
                           (unsigned)dbgAhCalls, (unsigned)(dbgAhUs / 1000),
                           (int)InBuff.bufferFilled());
            info(*this, Audio::evt_info, "stream ready");
        }
    }

    // R165：首声耗时 + 起播后 5 秒窗口内的 underrun 次数，一条写 /log（用 WARN，release 下才可见）。
    if (r165Active) {
        if (!r165FirstSeen && m_f_stream) {
            r165FirstSeen = true;
            r165FirstMs = (uint32_t)(millis() - r165StartMs);
        }
        if (!r165Done && (uint32_t)(millis() - r165StartMs) >= 5000) {
            r165Done = true;
            r165Active = false;
            AUDIO_LOG_WARN("R165 first={}ms under={} fill={}",
                           (unsigned long)r165FirstMs, (int)r165Under,
                           (int)InBuff.bufferFilled());
        }
    }

    if (m_fileStartTime > 0 && m_nominal_bitrate) {
        if (getBitRate() > 0)
            setAudioPlayTime(m_fileStartTime);
        else
            info(*this, Audio::evt_info, "can't set audio play time directly");
        m_fileStartTime = -1;
    }

    // end of file reached? - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_eof) {                        // m_f_eof and m_f_ID3v1TagFound will be set in playAudioData()
        AUDIO_LOG_WARN("eof(local): samples {}, codec {}", SamplesBuff.bufferFilled(), (int)m_codec);
        if (SamplesBuff.bufferFilled()) { // something to play before stopSong()
            playChunk();
            return;
        }
        if (m_f_ID3v1TagFound) {
            m_f_ID3v1TagFound = false;
            readID3V1Tag();
        }
    exit:
        ps_ptr<char> afn;                                // audio file name
        if (m_audiofile) afn.assign(m_audiofile.name()); // store temporary the name
        m_audioCurrentTime = 0;
        m_resumeFilePos = -1;
        m_f_haveNewFilePos = false;
        m_codec = CODEC_NONE;
        AUDIO_LOG_WARN("eof(local): stopSong enter");
        stopSong();
        AUDIO_LOG_WARN("eof(local): stopSong done");

        if (afn.valid()) { info(*this, Audio::evt_eof, "{}", afn.c_get()); }
        return;
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
void Audio::processWebStream() {
    if (m_dataMode != AUDIO_DATA) return; // guard
    uint16_t readedBytes = 0;

    m_pwst.availableBytes = 0; // available from stream
    m_pwst.f_clientIsConnected = m_client->connected();
    m_pwst.writeSpace = UINT16_MAX;

    // first call, set some values to default  - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_firstCall) { // runs only ont time per connection, prepare for start
        m_f_firstCall = false;
        m_f_stream = false;
        m_pwst.chunkSize = 0;
        m_metacount = m_metaint;
        m_f_allDataReceived = false;
        readMetadata(0, &readedBytes, true);
        getChunkSize(0, true);
        m_audioFilePosition = 0;
    }

    m_pwst.availableBytes = m_client->available(); // available from stream
    // chunked data tramsfer
    if (m_f_chunked && m_pwst.availableBytes) {
        if (m_pwst.chunkSize == 0) {
            int chunkLen = getChunkSize(&m_pwst.readedBytes);
            if (chunkLen == -1) { // need more data
                vTaskDelay(10);
                return;
            }
            if (chunkLen == -100) { // error
                stopSong();
                return;
            }
            if (chunkLen == 0) { m_f_allDataReceived = true; }
            m_pwst.chunkSize = chunkLen;
            m_pwst.readedBytes = 0; // readedBytes is not a part of chunkSize
        }
        m_pwst.writeSpace = min(m_pwst.writeSpace, m_pwst.chunkSize);
    }

    // we have metadata  - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if ((m_metaint) && (m_metacount == 0)) {
        if (!m_pwst.availableBytes) return;
        readedBytes = 0;
        bool res = false;
        if (m_f_chunked) {
            res = readMetadata(min(m_pwst.availableBytes, m_pwst.chunkSize), &readedBytes);
        } else {
            res = readMetadata(m_pwst.availableBytes, &readedBytes);
        }
        m_pwst.readedBytes += readedBytes;
        if (m_f_chunked) m_pwst.chunkSize -= readedBytes; // reduce chunkSize by metadata length
        if (res == false) return;
        m_metacount = m_metaint;
        return;
    }
    if (m_metaint) m_pwst.writeSpace = min(m_pwst.writeSpace, m_metacount);

    // buffer fill routine - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_pwst.availableBytes) {
        m_pwst.writeSpace = min(m_pwst.writeSpace, (uint32_t)InBuff.writeSpace());
        int32_t bytesAddedToBuffer = audioFileRead(InBuff.getWritePtr(), min(m_pwst.writeSpace, (uint32_t)UINT16_MAX));

        if (bytesAddedToBuffer > 0) {
            m_pwst.writeSpace -= bytesAddedToBuffer;
            if (m_metaint) m_metacount -= bytesAddedToBuffer;
            if (m_f_chunked) m_pwst.chunkSize -= bytesAddedToBuffer;
            InBuff.bytesWritten(bytesAddedToBuffer);
        }
    }

    // if the buffer is often almost empty issue a warning - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_stream) {
        if (!m_f_allDataReceived) streamDetection(m_pwst.availableBytes);
        if (!m_pwst.f_clientIsConnected) {
            if (m_f_tts && !m_f_allDataReceived) m_f_allDataReceived = true;
        } // connection closed (OpenAi)
    }

    if (!m_decoder && InBuff.bufferFilled() > 127) {
        if (initializeDecoder())
            m_pwst.maxFrameSize = InBuff.getMaxBlockSize();
        else
            return;
    }

    // start audio decoding - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (((InBuff.bufferFilled() > m_pwst.maxFrameSize) || (m_f_allDataReceived)) && !m_f_stream) { // waiting for buffer filled
        info(*this, Audio::evt_info, "stream ready");
        m_f_stream = true; // ready to play the audio data
    }

    if (m_f_eof) {
        if (SamplesBuff.bufferFilled()) { // something to play before stopSong()
            playChunk();
            return;
        }
        stopSong();
        info(*this, Audio::evt_eof, "eof"); //"{}", m_lastHost);
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::processWebFile() {

    if (!m_lastHost.valid()) {
        AUDIO_LOG_ERROR("m_lastHost is empty");
        return;
    } // guard
    uint32_t availableBytes = 0;
    int32_t  bytesAddedToBuffer = 0;
    // m_pwf.f_clientIsConnected = m_client->connected();     // we are not connected

    if (m_f_firstCall) { // runs only ont time per connection, prepare for start
        m_f_firstCall = false;
        m_f_stream = false;
        m_controlCounter = 0;
        m_pwf.audioHeaderFound = false;
        m_pwf.newFilePos = 0;
        m_pwf.ctime = millis();
        m_audioFilePosition = 0;
        m_audioDataSize = 0;
        m_audioDataStart = 0;
        m_f_allDataReceived = false;
        // 非渐进 M4A 需要头部、尾部 moov、回跳 mdat 三段 Range。
        // 正常路径复用同一 TLS 连接；复用失败时回退重连，仍可能遇到慢握手或静默。
        // 无进展容忍 90 秒，收到数据或成功 seek 会重新计时。
        m_pwf.timeout = 90000; // ms
        // 总头阶段再设 300 秒硬上限，避免慢速但持续返回无效数据时无限等待。
        m_pwf.hardDeadline = millis() + 300000;
        // R165：每换一首重新起算。
        r165StartMs = millis();
        r165FirstMs = 0;
        r165Under = 0;
        r165FirstSeen = false;
        r165Active = true;
        r165Done = false;
        if (!initializeDecoder()) return;
        m_pwf.maxFrameSize = InBuff.getMaxBlockSize(); // every frame is not bigger
    }

    // R490: 播放中(m_f_stream=true)快进/快退的真跳转消费点。setTimeOffset() 只写了
    // m_resumeFilePos + 进度基准，旧的跳转消费被关在下方 if(!m_f_stream) 分支里，
    // 播放中永远进不去 -> 假跳转（时间变、字节位置没动）。
    // 这里在「常规取流 audioFileRead 之前」消费：
    //  1) 先清 pending，记下目标字节位置（applyResumeAfterHeader 内部会把
    //     m_resumeFilePos 清成 -1，日志要用提前保存的值）；
    //  2) 复用 applyResumeAfterHeader(allowMidPlay=true) -> newInBuffStart 完成
    //     HTTP Range / InBuff.reset() / 解码器 clear / M4A 按 stsz 帧对齐 /
    //     m_audioDataReadPtr 与进度基准还原；newInBuffStart 内部拿
    //     mutex_audioTaskIsDecoding 并置 m_f_lockInBuffer，挡住 audioTask 的
    //     playAudioData 边解边读（这就是"跳转期间暂停取流"的竞态保护）；
    //  3) 无论成败都 return：本轮不再 audioFileRead 灌旧位置数据，下一轮从新
    //     位置继续取流（失败则交给 src=3 续播链，保持播放不切集）。
    // 网络播放失败走 src=3 续播链：softFail=false（m_resumeIsMemory=false）。
    if (m_f_stream && m_f_seekPending) {
        m_f_seekPending = false;
        const uint32_t seekTarget = (uint32_t)m_resumeFilePos;
        m_resumeIsMemory = false;                  // 网络失败走 src=3，不回退起点
        int32_t newPos = -1;
        const bool jumped = applyResumeAfterHeader(&newPos, true);
        if (jumped) {
            AUDIO_LOG_WARN("R490 web mid-play seek OK target={} landed={}",
                           (unsigned long)seekTarget, (unsigned long)newPos);
        } else {
            AUDIO_LOG_WARN("R490 web mid-play seek FAIL target={} -> src3 resume",
                           (unsigned long)seekTarget);
        }
        return;   // 本轮暂停取流，下一轮从新位置继续 / 交给 src=3 恢复
    }

    // R450: 跳转挪到头解析完成后（见下方 applyResumeAfterHeader）。旧的进度基准
    // 还原也一并移入该函数，按 newInBuffStart 实际落点算，避免进度条从 0 开始。

    // R589（2026-12-12）：HTTPS 取流提速——一轮内循环抽干 TLS 接收缓冲。
    // 病根（R588 探针实测）：WiFiClientSecure 一次 read 只吐 1 个 TLS 记录(16KB)，
    // 旧代码每轮 processWebFile 只读 1 次 → 主循环被 200ms 整屏重绘拖到 3~4 轮/秒
    // → 取流仅 56KB/s，而 1411kbps WAV 需 172KB/s → InBuff 水位卡在 1020<4096
    // 解码门槛 → 解码器凑不满一块 → 音频时钟 0.35 倍速 = 卡。
    // 改：一轮内反复 read，直到读满目标上限或 socket 无已解密数据(available<=0)。
    // getWritePtr() 在 bytesWritten() 前指向同一块连续空间(writeSpace 即连续上限)，
    // 循环写入安全，最后一次性 bytesWritten(total)。只动 Web 文件取流这一处，可回退。
    // R590（2026-12-12 20:02，阿龙要求）：上限按 2000kbps 算——2000kbps=250KB/s，
    // 2 秒窗口约需 500KB，故把 R589 的 UINT16_MAX(64KB) 调到 512KB，并把累加器
    // 由 uint16_t 改为 uint32_t（否则 512KB 累加会回绕）。api 文档：乐鑫 FAQ 明确
    // CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN 为 16K，ESP-TLS esp_tls_get_bytes_avail()
    // 只返回当前记录剩余解密字节，所以 available<=0 时本轮确实已抽干。
    // R634（2026-12-13 20:15）：R589 的抽干循环其实没抽干——`available()` 对 TLS 只
    // 报「当前这条记录里还没解密的字节」，读完这条记录立刻返回 0，`while` 就退出了，
    // 于是一轮 processWebFile 只读 1 个 16KB 记录。板端铁证：
    //   ①旧固件（窗口 5760）`win` 稳定 98304~131072B/2s，pos 每 2 秒正好 +131072
    //     = 每秒 4 个记录，速度被锁在「主循环轮次 × 16KB」；
    //   ②b607（窗口 64KB）纯 HTTP 电台能跑 260~320KB/s，说明链路/窗口都不是瓶颈，
    //     而 HTTPS 网盘仍是「突发 320KB/s → 连续 10 秒 0B」→ 平均 70KB/s → 20 秒无音频。
    // 改法：去掉 `available() > 0` 这个门，固定按 16KB（一条 TLS 记录上限）读，
    // 由 `m_client->read()` 自己把下一条记录拉进来，读到 got<=0 或读满目标为止。
    // 只动这一处读循环；窗口/PHY/TLS 超时/连接/LaneStream/InBuff/变频/解码都不碰。
    // R641（2026-12-13 21:45，阿龙定）：按码率按需取流，避免一轮冲满 512KB。
    //   阿龙口径：1411kbps 约需 176KB/s、320kbps 约需 40KB/s 即可流畅；留 50% 余量，
    //   即取流上限 = 码率/8 × 1.5（needPerSec = br*3/16）。b611 实测一轮冲到
    //   596KB/s（web 显示 700K）后停供，怀疑撞源站突发限流，故按需求限速。
    //   做法：用「距上轮实际经过时间」算本轮额度 quota = needPerSec × dt/1000，
    //   主循环 3~4 轮/秒 → 每轮约 80KB（1411k），累计仍≈264KB/s，不再冲 512KB。
    //   保底：quota 不低于一个 TLS 记录(16KB)；起播缓冲 <2 个解码门槛(8192) 时
    //   不限速先填够，避免首声慢/underrun；码率未知(br=0) 维持原 512KB 行为。
    //   换台/停流恢复导致 dt 异常(>1s 或 <50ms) 按典型 300ms 轮间隔算，安全。
    //   只动本处「取流目标上限」。R634 删门后的读循环、chunk、连接、LaneStream、
    //   InBuff、解码、变频、WiFi 一概不碰；内部/外部堆零新增分配。
    //   注意：本版是「源站按瞬时速率限流」假设的验证——若停流实为卡在 read()
    //   内部或按总量停供，限速治不了，需另查（见台账 R637/R638 探针）。
    // R644（2026-12-13 23:28，阿龙定）：取流目标上限由 min(writeSpace(),cap) 的 65535
    // 改回显式 256KB —— 让一轮 processWebFile 能连读多条 16KB TLS 记录（b611 实测路线：
    // 596KB/s）。关键点：buffers.hpp 的 MAX_TRANSFER_SIZE=65535 是环形缓冲「单块连续
    // 可写空间/单次提交」硬顶（bytesWritten 超过 m_writeSpace 会被截断），不是速度上限。
    // 故本版不再用 min(writeSpace(),cap) 把目标压回 64KB，而是在写入循环里按
    // 「读满一个连续块就 bytesWritten 提交一次、再取新写指针」分段，既保证不越过
    // 连续空间 / 不越 bufferEnd，又能一轮累计到 256KB。R641 按码率限速保留作保险
    // （512KB 硬顶同步降为 256KB），与显式 cap 取小，避免猛冲重现 b611 的 4.3MB 停流。
    // 连接 / LaneStream / R642 空窗重试 / chunk=16KB / InBuff / 解码 / 变频 / 堆
    // 一概不碰；内部堆(SRAM)/外部堆(PSRAM) 零新增分配。
    // R646（2026-12-14 09:30，阿龙定）：撤销 R641 按码率按需限速，恢复 b611 当年
    // 跑出 596KB/s（web 显示 700K）的 512KB 不限速猛读。依据：b622 数据胶囊日志
    // br=2304000 需 288KB/s，而 R641 cap=129600 只给 129.6KB/s（w=259200/2s），
    // 入不敷出，缓冲 f 从 2.1MB 抽干到 64069 卡死；且 ava 全程有值=非源站停供，
    // 证明限速正是速度瓶颈。**保留 R642 空窗重试（got<=0 时 300ms 重试、不误判
    // EOS 崩溃）这把「防崩溃锁」，逻辑一字未改**；分段提交/chunk=16KB/连接/
    // LaneStream/InBuff/解码/变频/WiFi/堆 一概不碰，内部/外部堆零新增分配。
    // R653（阿龙 2026-12-14 定）：去掉 R649 的码率 cap，恢复 512KB 不限速猛读。
    //   R649 的 needPerSec/3 ≈ 187KB/轮太保守——单流 TCP 实际跑不到理论值，
    //   2304kbps WAV 仍卡。R644 的 256KB cap 曾跑出 596KB/s（web 700K），
    //   证明不限速猛读能跑快。当时 WiFi 出问题是因为变频横跳（R648 已修：
    //   升频后 30s 不降频），不是猛读本身的问题。现在去掉 cap 让 TCP 自己跑，
    //   能跑多快跑多快。保底 16KB（一条 TLS 记录）。只动本处取流目标上限。
    // R664（2026-12-14 21:39，阿龙定「码率限速弄回来，码率速度的两倍限制」）：
    // 额度 = 码率(bytes/s) × 2 = br/8×2 = br/4。按距上轮的实际间隔 dt 发放
    // 本轮额度（quota = 额度/秒 × dt），dt 上限 1000ms、下限 10ms，换台/码率
    // 变化时按 100ms 起步，不做 R641 那种「dt>1000 强行按 300ms」低估。
    // 这样多轮合计仍≈两倍码率，但不会 1 秒开头一次性放满一整秒额度。
    // 码率未知(br=0)时保留 512KB 兜底；低于 16KB 补到一条 TLS 记录。
    // R642 300ms 空窗重试/chunk=16KB/分段提交/连接/LaneStream/InBuff/解码/
    // 变频/WiFi 一概不动；3 个 static 在 .bss，内部 SRAM 堆与外部 PSRAM 堆
    // 零新增分配。
    // R670（2026-12-14 22:47，阿龙定）：改成固定硬限速 360k，一次性卡死、绝不超过。
    // 下面的 R664/R669「码率两倍 + 真实 dt 动态发放」整段用 #if 0 屏蔽保留，
    // 以后想恢复动态两倍速：把 #if 0 改成 #if 1 即可（固定 cap 在 #else 分支，互斥不重定义）。
    // 只改这一处结构；R642 空窗/16KB chunk/分段提交/连接/LaneStream/InBuff/解码/变频
    // 一概不动，内部 SRAM/外部 PSRAM 零新增分配。
#if 0   // R664/R669 动态两倍速（屏蔽保留，恢复时改成 #if 1）
    static uint32_t r664LastMs = 0;
    static uint32_t r664LastBr = 0;
    const uint32_t r664Br = getBitRate();
    uint32_t r589Cap = 512U * 1024U;                       // br=0 时兜底
    if (r664Br > 0) {
        const uint32_t r664NowMs = millis();
        uint32_t r664Dt = r664LastMs && (r664Br == r664LastBr)
                          ? (r664NowMs - r664LastMs) : 100U;
        r664LastMs = r664NowMs;
        r664LastBr = r664Br;
        // R669（2026-12-14 22:40）：r664PerSec 数值本就=码率两倍(br*2/8)，R664 错在两处封顶
        // 把它压成单倍：dt>1000 截断 + quota>perSec 截断。实测取满 352800 字节要 ~2s，
        // dt 被砍到 1s、quota 又被砍到 1s 量 → 2 秒只放 352800 → 实测 176400B/s=单倍。
        // 修法：额度严格按真实经过时间发放，dt 上限放宽到 5000ms、quota 上限放宽到 5 秒量，
        // 稳态即 perSec=352800B/s=码率两倍，与 processWebFile 调用频率无关。
        // 只动这两个 clamp；R642/16KB chunk/分段提交/连接/InBuff/解码/变频 一概不动。
        if (r664Dt > 5000U) r664Dt = 5000U;
        if (r664Dt < 10U)   r664Dt = 10U;
        const uint32_t r664PerSec = (uint32_t)(((uint64_t)r664Br * 2U) / 8U);
        uint32_t r664Quota = (uint32_t)(((uint64_t)r664PerSec * r664Dt) / 1000U);
        if (r664Quota < 16384U) r664Quota = 16384U;
        if (r664Quota > r664PerSec * 5U) r664Quota = r664PerSec * 5U;
        r589Cap = r664Quota;
    }
#else   // R681：按缓冲水位的自适应平滑取流（撤销固定 360K 硬限速）
    // R681（2026-12-15）：彻底解决「下载太快 (>500K) 就断流」。
    // 病根（b672 铁证 + 代码核对）：固定限速把额度全积到 5 秒桶顶(1.84MB)，
    // 单轮猛抽把 2MB InBuff 灌满 → 代码 `if (ws == 0) break;` 停读 socket →
    // lwIP 接收窗口被对端填满归零 → 零窗口探测/退避 ~40s → 缓冲被解码抽干卡顿。
    // 也就是说「高速」本身无罪，有罪的是「灌满→停读」这个脉冲式取流。
    // 修法：取流速度永远贴着解码消耗走，让 InBuff 保持在水位带内、永不灌满：
    //   f <  256KB : 3×码率（至少 512KB/s）→ 起播/补缓冲快
    //   256~768KB  : 2×码率
    //   768KB~1.25MB: 1.1×码率（慢补）
    //   ≥1.25MB    : 0.9×码率（缓慢回落，永远留出写空间）
    //   ≥1.75MB    : 0.1×码率（保底 4KB/s，强制回落；仍持续小步读 socket 不关窗口）
    // 码率取 getBitRate()/8，未知(br=0)按 160KB/s 兜底；令牌桶顶限 64KB，
    // 每轮最多取 64KB 就回主循环（不再有单轮 1.84MB 爆发），令牌按真实 dt 线性
    // 补充(dt≤1000ms)。长期平均≈所选倍率×码率，不再人为卡 360K；缓冲在
    // ~1MB 附近浮动（≈5s@176KB/s 以上余量），socket 持续被小步排空，TCP 窗口
    // 不会归零，断流自消。R642 空窗/16KB chunk/分段提交/连接/LaneStream/InBuff/
    // 解码/变频/WiFi 一概不动；内部 SRAM/外部 PSRAM 零新增堆分配。
    const uint32_t r681Br     = getBitRate();
    const uint32_t r681PerSec = r681Br > 0 ? (r681Br / 8U) : (160U * 1024U);
    const uint32_t r681Fill   = (uint32_t)InBuff.bufferFilledNonBlocking();
    uint32_t r681Rate;
    if (r681Fill < 256U * 1024U) {
        r681Rate = r681PerSec * 3U;
        if (r681Rate < 512U * 1024U) r681Rate = 512U * 1024U;
    } else if (r681Fill < 768U * 1024U) {
        r681Rate = r681PerSec * 2U;
    } else if (r681Fill < 1280U * 1024U) {
        r681Rate = (uint32_t)(((uint64_t)r681PerSec * 11U) / 10U);
    } else if (r681Fill < 1792U * 1024U) {
        r681Rate = (uint32_t)(((uint64_t)r681PerSec * 9U) / 10U);
    } else {
        r681Rate = (uint32_t)(((uint64_t)r681PerSec * 1U) / 10U);
        if (r681Rate < 4096U) r681Rate = 4096U;
    }
    if (r681Rate > 2U * 1024U * 1024U) r681Rate = 2U * 1024U * 1024U;
    if (r681Rate < 4096U) r681Rate = 4096U;
    r681LastRate = r681Rate;
    const uint32_t r681BucketMax = 65536U;                   // 单轮最多 64KB，消除脉冲爆发
    const uint32_t r681NowMs     = millis();
    if (!r675LastMs) {
        r675LastMs = r681NowMs ? r681NowMs : 1U;
        r675Tokens = r681BucketMax;
    } else {
        uint32_t r681Dt = r681NowMs - r675LastMs;
        r675LastMs = r681NowMs;
        if (r681Dt > 1000U) r681Dt = 1000U;
        r675Tokens += (uint32_t)(((uint64_t)r681Rate * r681Dt) / 1000U);
        if (r675Tokens > r681BucketMax) r675Tokens = r681BucketMax;
    }
    // 小于 4KB 的零头先攒着，避免每轮只读几百字节的碎读开销；攒够再取。
    uint32_t r589Cap = r675Tokens;
    if (r589Cap < 4096U) r589Cap = 0;
#endif
    uint32_t       r589Total  = 0;                       // 本轮累计写入字节
    uint32_t       r642StallMs = 0;
    // R642（2026-12-13 22:39）：got<=0 时区分「真 EOF/断连」与「TLS 批次间空窗」，
    // 空窗则每 10ms 让出 CPU 重试（累计≤300ms），不误判停流。逻辑原样保留。
    while (r589Total < r589Cap) {
        const size_t  ws   = InBuff.writeSpace();        // 当前连续可写空间 (<=65535)
        if (ws == 0) break;                              // 缓冲满，留到下一轮再取
        uint8_t* const wptr = InBuff.getWritePtr();      // 本段写指针（每段重新取，安全）
        const uint32_t segWant = min((uint32_t)ws, r589Cap - r589Total);
        uint32_t segGot = 0;
        while (segGot < segWant) {
            const size_t  chunk = min((size_t)(segWant - segGot), (size_t)16384);
            const int32_t got   = audioFileRead(wptr + segGot, chunk);
            if (got > 0) {
                segGot     += (uint32_t)got;
                r642StallMs = 0;                         // 有数据流动，清零空窗计时
                continue;
            }
            const bool r642Eof = m_f_allDataReceived ||
                                 (m_audioDataSize && m_audioFilePosition >= m_audioDataSize) ||
                                 (!m_audioDataSize && m_audioFilePosition == m_audioFileSize);
            if (r642Eof) break;                          // 真·文件末尾
            if (!m_client || !m_client->connected()) break;  // 真·连接断开
            vTaskDelay(10);                              // 让出 CPU，等源站下一批 TLS 记录
            r642StallMs += 10;
            if (r642StallMs >= 300) break;               // 空窗累计上限，防阻塞主循环
        }
        if (segGot == 0) break;
        InBuff.bytesWritten(segGot);                     // segGot<=ws，绝不越连续空间
        r589Total    += segGot;
        r588WinBytes += segGot;                          // R588 诊断：本窗口取流字节累计
        m_pwf.ctime   = millis();                        // 有数据流动就重新计时
    }
    // R675：按本轮实际取到的字节扣减令牌（#if 0 动态分支下无副作用）
    if (r589Total > 0) {
        r675Tokens = (r675Tokens > r589Total) ? (r675Tokens - r589Total) : 0;
    }
    m_pwf.availableBytes    = r589Total;
    m_pwf.bytesAddedToBuffer = r589Total;

    // R172：当前有界响应是否已经完整进入 m_audioFilePosition。
    // 不能依赖 m_f_allDataReceived：解析 moov 时 m_audioDataSize 仍可能为 0。
    const bool rangeEnded = m_f_m4aRangeSession && m_rangeResponseEnd != UINT32_MAX &&
                            m_audioFilePosition == m_rangeResponseEnd + 1;
    // 大 skip 不需要输入字节；即使缓冲区为空也必须让 M4A 状态机执行 seek。
    // R478（修 R477 残留）：这个"大 seek 挂起"语义只对「非渐进 M4A（moov 在尾）」
    // 成立——它跳到尾部读 moov、读完用 headerSize/mdat_startPos 回跳，跳的过程
    // 不需要输入字节。但 R477 把「渐进式 M4A（moov 在前）」的大 stsz（154KB）
    // 也改成 step skip 逐块跳过，跳的过程中 retvalue 一直 > UINT16_MAX，若继续
    // 算作 headerSeekPending，会让下面的 progressiveNeedsMore 因 !headerSeekPending
    // 恒为 false → 首段 20KB 用完后永远续不了下一段 → stsz 跳不完 →
    // m4a header incomplete → stopSong → 落回 IDLE（"点播放有点进度立马未在播放"）。
    // 渐进式 step skip 必须靠连续输入续段，不该被判成"大 seek 挂起"，故排除。
    const bool headerSeekPending = m_codec == CODEC_M4A && m_controlCounter != 100 &&
                                   !m_m4aHdr.progressive &&
                                   m_m4aHdr.retvalue > UINT16_MAX;
    // 渐进 M4A 的 moov 可能超过首个 20KB：头部尚未完成但输入已耗尽时，
    // 顺序续下一段。非渐进 M4A 不允许在这里顺读 mdat，必须先执行尾部 seek。
    const bool progressiveNeedsMore = m_codec == CODEC_M4A && m_controlCounter != 100 &&
                                      m_m4aHdr.progressive && !headerSeekPending &&
                                      InBuff.bufferFilled() == 0;

    // 渐进 M4A 首段或头部续段用完后，从当前位置接续剩余文件。
    // InBuff 中尚未解码的数据原样保留，只切换网络响应，不清缓冲、不重新握手。
    if (rangeEnded && m_audioFilePosition < m_audioFileSize &&
        (m_controlCounter == 100 || progressiveNeedsMore)) {
        const uint32_t nextPos = m_audioFilePosition;
        AUDIO_LOG_WARN("m4a continue at {} header={}", (unsigned long)nextPos,
                       (int)(m_controlCounter != 100));
        if (audioFileSeek(nextPos) < 0) {
            AUDIO_LOG_ERROR("m4a continuation failed at {}", (unsigned long)nextPos);
            stopSong();
        }
        return;
    }

    // AUDIO_LOG_ERROR("m_audioFilePosition {} >= m_audioDataSize {}, m_f_allDataReceived {}", m_audioFilePosition, m_audioDataSize, m_f_allDataReceived);
    if (!m_decoder && InBuff.bufferFilled() > 127) {
        if (!initializeDecoder()) return;
    }

    if (!m_f_stream) {
        if (m_controlCounter != 100) {
            if (m_f_ogg) { m_controlCounter = 100; }
            if ((millis() - m_pwf.ctime) > m_pwf.timeout ||
                (int32_t)(millis() - m_pwf.hardDeadline) > 0) {
                // R157 临时诊断：上面那行会被 /log 的 90 字符截断，看不到 pos/ctrl/fill，
                // 另起一行只打几个数字，确认问题后删除。
                AUDIO_LOG_ERROR("hdrto pos={} size={} ctrl={} fill={} all={}",
                                (unsigned long)m_audioFilePosition,
                                (unsigned long)m_audioFileSize,
                                (int)m_controlCounter,
                                (int)InBuff.bufferFilled(),
                                (int)m_f_allDataReceived);
                AUDIO_LOG_ERROR("audioHeader reading timeout (stall {} ms, total {} ms, pos {}, filled {}, ctrl {})",
                                (unsigned long)(millis() - m_pwf.ctime),
                                (unsigned long)(millis() - (m_pwf.hardDeadline - 300000)),
                                (unsigned long)m_audioFilePosition,
                                (int)InBuff.bufferFilled(), (int)m_controlCounter);
                stopSong();
                return;
            }
            // Range 末尾可能只剩数 KB；这些字节仍是 moov 的有效组成部分。
            // 空缓冲但有 pending 大 seek 时也要进入状态机，否则跳转永远不会发生。
            const bool finalHeaderChunk = rangeEnded && InBuff.bufferFilled() > 0;
            if (headerSeekPending || finalHeaderChunk ||
                InBuff.bufferFilled() > m_pwf.maxFrameSize ||
                (InBuff.bufferFilled() == m_audioFileSize && InBuff.bufferFilled() > 0) ||
                m_f_allDataReceived) {
                InBuff.bytesWasRead(readAudioHeader(InBuff.readSpace()));
            }
            if (m_controlCounter == 100) {
                if (m_audioDataStart > 0) { m_pwf.audioHeaderFound = true; }
                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
            }
            // R213 / 规则 29（阿龙 2026-12-02 立长期规矩）：音频播放一律跳过封面/元数据。
            // 只要 m4a 解码必需信息（esds ASC + mdat 位置 + stsz 分帧表）齐全，就立即回跳
            // mdat 起播——封面不解析、不缓存、不等待。
            // R215（2026-12-02 21:42）：R213 要求状态机必须已进入 META/ILST/UDTA/CHPL
            // 才跳，但现场（丑娘娘-1，21:29）ASC 解析成功后状态机停在更早环节，skipCover
            // 够不着，30 秒无音频被误判「HE-AAC 不支持」。放宽为：ASC+mdat+stsz 三样齐
            // （解码与 seek 所需全部已知）即回跳，不限卡在哪个状态；stsz 10 秒仍没解析出
            // 来就放弃 seek 表直接起播（牺牲断点续播精度，保住「能听」）。跳过的依然是
            // 封面/元数据那一段数据，不是跳过整个节目——mdat 里的正常音频照常播完。
            // atEof 分支保留：整文件读完仍未完成时按原逻辑兜底。
            const bool headerInfoReady = m_codec == CODEC_M4A && !m_m4aHdr.progressive &&
                                         m_M4A_ascLen > 0 && m_m4aHdr.objectTypeIndicator &&
                                         m_m4aHdr.mdat_startPos > 0 && m_m4aHdr.sizeof_mdat > 8;
            // stsz 必须已解析，否则回跳时 m_stsz_* 会被写 0，丢失 seek/resume 能力。
            const bool stszReady = m_m4aHdr.stsz_num_entries > 0 && m_m4aHdr.stsz_table_pos > 0;
            const bool skipCover = headerInfoReady && stszReady;
            // R215 停摆计时：ASC 已知但 stsz 迟迟不来（不管卡在哪个状态）就计时。
            if (!headerInfoReady || stszReady || m_controlCounter == 100) {
                m4aHdrStallSince = 0;
            } else if (!m4aHdrStallSince) {
                m4aHdrStallSince = millis();
            }
            const bool stszLate = headerInfoReady && !stszReady && m4aHdrStallSince &&
                                  (uint32_t)(millis() - m4aHdrStallSince) >= 10000;
            // R215 诊断：头部阶段每 2 秒打一行状态，远程 /log 直接看到卡在哪一步。
            static uint32_t m4aHdrDbgAt = 0;
            if (m_codec == CODEC_M4A && m_controlCounter != 100 &&
                (uint32_t)(millis() - m4aHdrDbgAt) > 2000) {
                m4aHdrDbgAt = millis();
                AUDIO_LOG_WARN("m4a hdr ctrl={} pos={} fill={} seek={} stsz={} asc={}",
                               (int)m_controlCounter, (unsigned long)m_audioFilePosition,
                               (int)InBuff.bufferFilled(), (int)(bool)headerSeekPending,
                               (unsigned)m_m4aHdr.stsz_num_entries, (int)m_M4A_ascLen);
            }
            const bool atEof = rangeEnded && m_audioFilePosition >= m_audioFileSize &&
                               InBuff.bufferFilled() == 0;
            if (m_controlCounter != 100 && (skipCover || stszLate || atEof)) {
                if (headerInfoReady) {
                    AUDIO_LOG_WARN("R215 skipCover={} stszLate={} eof={} ctrl={} -> play from mdat {}",
                                   (int)skipCover, (int)stszLate, (int)atEof, (int)m_controlCounter,
                                   (unsigned long)m_m4aHdr.mdat_startPos);
                    if (audioFileSeek(m_m4aHdr.mdat_startPos) >= 0) {
                        InBuff.reset();
                        m_f_allDataReceived = false;
                        m_pwf.ctime = millis();
                        // 与 M4A_MDAT / M4A_AMRDY 分支相同，补齐起播所需字段。
                        m_audioDataStart = m_m4aHdr.mdat_startPos;
                        m_audioDataSize = m_m4aHdr.sizeof_mdat - 8;
                        if (stszReady) {  // stszLate 兜底时无 seek 表，不写 0
                            m_stsz_numEntries = m_m4aHdr.stsz_num_entries;
                            m_stsz_position = m_m4aHdr.stsz_table_pos;
                        } else {  // stszLate 兜底：清零防残留上一首歌的旧 seek 表
                            m_stsz_numEntries = 0;
                            m_stsz_position = 0;
                            AUDIO_LOG_WARN("R215 no stsz table, resume/seek degraded");
                        }
                        if (m_audio_file_duration)
                            m_nominal_bitrate = (m_audioDataSize * 8) / m_audio_file_duration;
                        m_controlCounter = M4A_OKAY;
                        AUDIO_LOG_WARN("m4a header ready start {} size {}",
                                       (unsigned long)m_audioDataStart, (unsigned long)m_audioDataSize);
                        return;
                    }
                    AUDIO_LOG_ERROR("m4a back-to-mdat failed at {}",
                                    (unsigned long)m_m4aHdr.mdat_startPos);
                }
                AUDIO_LOG_ERROR("m4a header incomplete ctrl={} skip={}",
                                (int)m_controlCounter, (unsigned long)m_m4aHdr.retvalue);
                stopSong();
            }
            return;
        } else {
            // R450: 头已解析完成（controlCounter==100），现在执行记忆播放/断流
            // 续播跳转。connecttohost 前置注入的 g_memSeekPos 已装进 m_resumeFilePos，
            // 这里才真正跳；失败回退起点、不切集。
            if (m_resumeFilePos >= 0) {
                const bool jumped = applyResumeAfterHeader(&m_pwf.newFilePos);
                m_resumeFilePos = -1;        // 无论成败只尝试一次，守卫不满足也不残留
                if (jumped) return;
            }
            if (m_resumeFilePos == -1) {
                // R179：web file（播客 / 网盘 / HTTP 文件）这条路径原来要求
                // bufferFilled() > 2*getMaxBlockSize() = 36000 字节才置位
                // m_f_stream；而 m_frameSizeAAC=18000 是给电台 icy-metaint 留的
                // 余量，对 m4a 文件明显过大——非渐进 m4a 的《序言》fill 恒为
                // 10177，永远够不到门槛 → 流从不就绪 → 零采样、判失败。
                // 走到这个 else 分支时 m_controlCounter==100，头部（含 ASC /
                // mdat）已解析完成，可以安全起播。这里只放宽 web file 这一条
                // 路径：M4A 头部完成后直接置位；其它 web 文件保留较低门槛
                // （1 个 maxBlockSize）避免空缓冲起播破音。电台走 processStream()
                // 的 4495 行门槛，不受本改动影响。
                const bool headerReady = (m_controlCounter == 100);
                const bool m4aReady = (m_codec == CODEC_M4A) && headerReady;
                const bool enough = InBuff.bufferFilled() > InBuff.getMaxBlockSize();
                if (m4aReady || (headerReady && enough)) {
                    AUDIO_LOG_WARN("web stream ready fill={} m4a={}",
                                   (int)InBuff.bufferFilled(), (int)m4aReady);
                    m_f_stream = true;
                    info(*this, Audio::evt_info, "stream ready");
                }
            }
        }
    }

    // if the buffer is often almost empty issue a warning - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_stream) {
        if (m_audioDataSize && m_audioFilePosition >= m_audioDataSize) {
            if (!m_f_allDataReceived) m_f_allDataReceived = true;
        }
        if (!m_audioDataSize && m_audioFilePosition == m_audioFileSize) {
            if (!m_f_allDataReceived) m_f_allDataReceived = true;
        }
        if (!m_f_allDataReceived) { streamDetection(m_pwf.availableBytes); }
    }

    // R165：首声耗时 + 起播后 5 秒窗口内的 underrun 次数，一条写 /log。
    if (r165Active) {
        if (!r165FirstSeen && m_f_stream) {
            r165FirstSeen = true;
            r165FirstMs = (uint32_t)(millis() - r165StartMs);
        }
        if (!r165Done && (uint32_t)(millis() - r165StartMs) >= 5000) {
            r165Done = true;
            r165Active = false;
            AUDIO_LOG_WARN("R165 first={}ms under={} fill={}",
                           (unsigned long)r165FirstMs, (int)r165Under,
                           (int)InBuff.bufferFilled());
        }
    }

    // R588 稳态诊断：仅在 Web 文件播放、起播后每 2 秒打一行。
    // 拿到：非阻塞水位 / 2 秒取流字节 / 解码门槛 / 当前码率。
    // 全只读 + 累计计数器，不改任何播放/解码/变频逻辑。
    // R637（2026-12-13 20:28）：追加 conn/avail 两个只读字段，定位「读到 ~4.3MB
    // 停流」到底是库关了连接(conn=0) 还是连接还在但服务器不发(conn=1/avail=0)。
    // R641（2026-12-13 21:45）：追加 cap= 字段 = 本轮按需取流上限额度(字节)，
    //   用来验证限速是否生效：应≈码率×1.5×轮间隔（1411k 约 80KB），起播填满时=524288。
    // 判空防换台 panic（R191y 教训：外部流/换台时 m_client 可能无效）。
    if (m_f_stream && (uint32_t)(millis() - r588LastLogMs) >= 2000) {
        r588LastLogMs = millis();
        const int r637Conn  = m_client ? (int)m_client->connected() : -1;
        const int r637Avail = m_client ? (int)m_client->available() : -1;
        // R643（2026-12-13 23:01）：精简 R588 日志，使整行 ≤ SYSLOG_LEN(110)，
        // 让末尾 conn/avail 真值不再被日志槽截断。字段含义不变，仅文本更短：
        // 去掉 n(need，恒4096无诊断价值) 与 p(pos，hb 日志已有"位x/s")，
        // 缩短 fill→f/win→w/conn→con/avail→ava；保留 f/w/br/cap/con/ava 全关键字段。
        // 最坏值(uptime 5位)整行约102B < 110，avail 不再被切。仅日志文本，零分配。
        // R674：br 在 /log 头部已有，这里腾出位置改显示 rate=368640（恒定限速值，
        // 可直接核对「360k」），cap= 仍是本轮额度用于诊断是否取满；整行长度与原来相当。
        // R681：rate= 改为当前自适应速率档位，cap= 本轮令牌额度（≤65536）
        AUDIO_LOG_WARN("R588 f={} w={} rate={} cap={} con={} ava={}",
                       (int)InBuff.bufferFilledNonBlocking(),
                       (int)r588WinBytes,
                       (int)r681LastRate,
                       (int)r589Cap,
                       r637Conn,
                       r637Avail);
        r588WinBytes = 0;
    }

    if (m_fileStartTime > 0 && m_nominal_bitrate) {
        if (getBitRate() > 0)
            setAudioPlayTime(m_fileStartTime);
        else
            info(*this, Audio::evt_info, "can't set audio play time directly");
        m_fileStartTime = -1;
    }

    // end of file reached? - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_eof) { // m_f_eof and m_f_ID3v1TagFound will be set in playAudioData()
        AUDIO_LOG_WARN("eof: samples {}, codec {}", SamplesBuff.bufferFilled(), (int)m_codec);
        if (m_f_ID3v1TagFound) {
            m_f_ID3v1TagFound = false;
            readID3V1Tag();
        }
        if (SamplesBuff.bufferFilled()) { // something to play before stopSong()
            playChunk();
            return;
        }
        AUDIO_LOG_WARN("eof: stopSong enter");
        stopSong();
        AUDIO_LOG_WARN("eof: stopSong done");
        info(*this, Audio::evt_eof, "{}", m_lastHost.c_get());
        return;
    }
}
// ——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// R702(2026-12-16): HLS-TS 直播「低于约 3 片就拉一片」的续拉水位。
// 与 BUFFER_TRESHOLD_HLS 拆开：后者仍只管起播门槛(>64KB)，本值只管分片续拉。
// 按 InBuff 实际主缓冲夹到 75%：自适应分配只拿到小缓冲时，防止阈值顶满
// writeSpace 触发 "InBuff is full" 的 vTaskDelay 死等（反而更卡）。
// 只接两个值、不依赖具体类型，避免与 AudioBuffer/Audio 声明顺序耦合。
static inline uint32_t hlsTsReloadLevel(uint32_t want, size_t bufSize) {
    const uint32_t cap = (uint32_t)(bufSize - bufSize / 4);
    return want > cap ? cap : want;
}

void Audio::processWebStreamTS() {

    // first call, set some values to default ———————————————————————————————————
    if (m_f_firstCall) { // runs only one time per connection, prepare for start
        m_f_firstCall = false;
        m_f_m3u8data = true;
        m_audioFilePosition = 0;
        m_pwsst.f_firstPacket = true;
        m_pwsst.f_chunkFinished = false;
        m_pwsst.f_nextRound = false;
        m_pwsst.byteCounter = 0;
        m_t0 = millis();
        if (!m_pwsst.ts_packet.valid()) m_pwsst.ts_packet.alloc_array(m_pwsst.ts_packetsize, "m_pwsst.ts_packet"); // first init
        if (!m_decoder) {                                                                                          // first init
            getChunkSize(0, true);
            m_pwsst.chunkSize = 0;
            ts_parsePacket(0, 0, 0);
            m_pwsst.ts_packetPtr = 0;
            if (!initializeDecoder()) return;
        }
    } // —————————————————————————————————————————————————————————————————————————

    m_pwsst.ts_packetStart = 0;
    m_pwsst.ts_packetLength = 0;
nextRound:
    uint32_t availableBytes = m_client->available(); // available bytes in stream

    if (availableBytes) {
        /* If the m3u8 stream uses 'chunked data transfer' no content length is supplied. Then the chunk size determines the audio data to be processed.
           However, the chunk size in some streams is limited to 32768 bytes, although the chunk can be larger. Then the chunk size is
           calculated again. The data used to calculate (here readedBytes) the chunk size is not part of it.
        */
        uint16_t readedBytes = 0;
        uint32_t minAvBytes = 0;
        if (m_pwsst.f_chunkFinished) goto chunkFinished;
        if (m_f_chunked && m_pwsst.chunkSize == m_pwsst.byteCounter) {
            int chunkLen = getChunkSize(&readedBytes);
            if (chunkLen == -1) { // need more data
                vTaskDelay(10);
                return;
            }
            if (chunkLen == -100) { // error
                stopSong();
                return;
            }
            m_pwsst.chunkSize += chunkLen;
            AUDIO_LOG_DEBUG("chunkLen {}, rb {}", chunkLen, readedBytes);
            if (chunkLen == 0) {
                m_pwsst.f_chunkFinished = true;
                m_pwsst.chunkSize = 0;
                m_pwsst.byteCounter = 0;
                goto chunkFinished;
            }
        }
        if (m_pwsst.chunkSize)
            minAvBytes = min3(availableBytes, m_pwsst.ts_packetsize - m_pwsst.ts_packetPtr, m_pwsst.chunkSize - m_pwsst.byteCounter);
        else
            minAvBytes = min(availableBytes, (uint32_t)(m_pwsst.ts_packetsize - m_pwsst.ts_packetPtr));

        int res = audioFileRead(m_pwsst.ts_packet.get() + m_pwsst.ts_packetPtr, minAvBytes);
        if (res > 0) {
            m_pwsst.ts_packetPtr += res;
            m_pwsst.byteCounter += res;
            if (m_pwsst.ts_packetPtr < m_pwsst.ts_packetsize) return; // not enough data yet, the process must be repeated if the packet size (188 bytes) is not reached
            m_pwsst.ts_packetPtr = 0;
            if (m_pwsst.f_firstPacket) { // search for ID3 Header in the first packet
                m_pwsst.f_firstPacket = false;
                uint8_t ID3_HeaderSize = process_m3u8_ID3_Header(m_pwsst.ts_packet.get());
                if (ID3_HeaderSize > m_pwsst.ts_packetsize) {
                    AUDIO_LOG_ERROR("ID3 Header is too big");
                    stopSong();
                    return;
                }
                if (ID3_HeaderSize) {
                    memcpy(m_pwsst.ts_packet.get(), &m_pwsst.ts_packet.get()[ID3_HeaderSize], m_pwsst.ts_packetsize - ID3_HeaderSize);
                    m_pwsst.ts_packetPtr = m_pwsst.ts_packetsize - ID3_HeaderSize;
                    return;
                }
            }
            if (!ts_parsePacket(&m_pwsst.ts_packet.get()[0], &m_pwsst.ts_packetStart, &m_pwsst.ts_packetLength)) {
                stopSong();
                AUDIO_LOG_ERROR("song stopped");
                return;
            }

            if (m_pwsst.ts_packetStart == 0 && m_pwsst.ts_packetLength == 188) { // dummy packet, ttps://livepeercdn.studio/hls/85c28sa2o8wppm58/index.m3u8?video=false
                AUDIO_LOG_DEBUG("dummy");
                m_pwsst.f_nextRound = true;
            } else if (m_pwsst.ts_packetLength) {
                size_t ws = InBuff.writeSpace();
                if (ws >= m_pwsst.ts_packetLength) {
                    memcpy(InBuff.getWritePtr(), m_pwsst.ts_packet.get() + m_pwsst.ts_packetStart, m_pwsst.ts_packetLength);
                    InBuff.bytesWritten(m_pwsst.ts_packetLength);
                    m_pwsst.f_nextRound = true;
                } else {
                    int t = 0;
                    memcpy(InBuff.getWritePtr(), m_pwsst.ts_packet.get() + m_pwsst.ts_packetStart, ws); // write everything that fits into the buffer
                    InBuff.bytesWritten(ws);
                    while (true) {
                        if (InBuff.writeSpace() >= m_pwsst.ts_packetLength - ws) {
                            memcpy(InBuff.getWritePtr(), &m_pwsst.ts_packet.get()[ws + m_pwsst.ts_packetStart], m_pwsst.ts_packetLength - ws); // write the rest
                            InBuff.bytesWritten(m_pwsst.ts_packetLength - ws);
                            break;
                        }
                        t++;
                        vTaskDelay(10); // wait until the buffer is free
                        if (t == 10) {
                            AUDIO_LOG_ERROR("InBuff is full");
                            break;
                        }
                    }
                }
            }
            if (m_audioFileSize && m_pwsst.byteCounter > m_audioFileSize) {
                AUDIO_LOG_ERROR("byteCounter overflow, byteCounter: {}, contentlength: {}", m_pwsst.byteCounter, m_audioFileSize);
                return;
            }
            if (m_pwsst.chunkSize && m_pwsst.byteCounter > m_pwsst.chunkSize) {
                AUDIO_LOG_ERROR("byteCounter overflow, byteCounter: {}, chunkSize: {}", m_pwsst.byteCounter, m_pwsst.chunkSize);
                return;
            }
        }
    }
    if (m_audioFileSize && m_pwsst.byteCounter == m_audioFileSize) {
        // R702: 续拉水位独立（默认等价旧值），低于约 3 片就回 AUDIO_PLAYLISTDATA 拉下一片
        if (InBuff.bufferFilled() < hlsTsReloadLevel(settings.HLS_TS_RELOAD_LEVEL, InBuff.getBufsize())) {
            m_f_continue = true;
            m_pwsst.byteCounter = 0;
            m_pwsst.ts_packetPtr = 0;
        }
        m_pwsst.f_nextRound = false;
        goto exit;
    }

chunkFinished:
    if (m_pwsst.f_chunkFinished) {
        // R702: 每轮都查水位（5473 goto chunkFinished），低于约 3 片即拉一片，
        // 到水位就停拉；播掉一片补一片，稳态保持 3~4 片存量。
        // R713: 水位由 NetRadio.cpp 抬到 InBuff 75%（约 6 片/60s），缓冲长期
        // 接近满，补片请求/清单重取的空窗被存量盖住，不再「一点都不下来」。
        const uint32_t r713Level = hlsTsReloadLevel(settings.HLS_TS_RELOAD_LEVEL, InBuff.getBufsize());
        if (InBuff.bufferFilled() < r713Level) {
            m_pwsst.f_chunkFinished = false;
            m_f_continue = true;
            // R713 探针：TS 分片续拉时打一行实际水位（WARN，release 可见），
            // 每片约 10s 一次、频率天然受限不刷屏；刷机后据此验证 60s 存量。
            AUDIO_LOG_WARN("R713 ts reload f={} lv={}",
                           (int)InBuff.bufferFilledNonBlocking(), (int)r713Level);
            m_pwsst.byteCounter = 0;
            m_pwsst.chunkSize = 0;
            m_pwsst.ts_packetPtr = 0;
        }
        goto exit;
    }

    // if the buffer is often almost empty issue a warning - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_stream) { streamDetection(availableBytes); }

    // buffer fill routine  - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    {
        if (InBuff.bufferFilled() > settings.BUFFER_TRESHOLD_HLS && !m_f_stream) { // waiting for buffer filled
            m_f_stream = true;                                                     // ready to play the audio data
            uint16_t filltime = millis() - m_t0;
            info(*this, Audio::evt_info, "stream ready");
            info(*this, Audio::evt_info, "buffer filled in {} ms", filltime);
        }
    }
    if (m_pwsst.f_nextRound) { goto nextRound; }
exit:
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::processWebStreamHLS() {

    // first call, set some values to default - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (m_f_firstCall) { // runs only ont time per connection, prepare for start
        m_f_firstCall = false;
        m_f_m3u8data = true;
        m_t0 = millis();
        m_controlCounter = 0;
        m_audioFilePosition = 0;
        m_pwsHLS.ID3BuffSize = 4096;
        m_pwsHLS.availableBytes = 0;
        m_pwsHLS.firstBytes = true;
        m_pwsHLS.f_chunkFinished = false;
        m_pwsHLS.byteCounter = 0;
        m_pwsHLS.chunkSize = 0;
        m_pwsHLS.ID3WritePtr = 0;
        m_pwsHLS.ID3ReadPtr = 0;
        m_pwsHLS.ID3Buff.alloc(m_pwsHLS.ID3BuffSize, "m_pwsHLS.ID3Buff");
        getChunkSize(0, true);
        if (!m_decoder && !initializeDecoder()) return;
        m_pwsHLS.maxFrameSize = InBuff.getMaxBlockSize(); // every mp3/aac frame is not bigger
    }

    if (m_dataMode != AUDIO_DATA) return; // guard

    m_pwsHLS.availableBytes = m_client->available();
    if (m_pwsHLS.availableBytes) { // an ID3 header could come here
        uint16_t readedBytes = 0;

        if (m_f_chunked && !m_pwsHLS.chunkSize) {
            m_pwsHLS.chunkSize = getChunkSize(&readedBytes);
            if (m_pwsHLS.chunkSize == -1) { // need more data
                vTaskDelay(10);
                return;
            }
            if (m_pwsHLS.chunkSize == -100) { // error
                stopSong();
                return;
            }
            m_pwsHLS.byteCounter += readedBytes;
        }

        if (m_pwsHLS.firstBytes) {
            if (m_pwsHLS.ID3WritePtr < m_pwsHLS.ID3BuffSize) {
                m_pwsHLS.ID3WritePtr += audioFileRead(&m_pwsHLS.ID3Buff[m_pwsHLS.ID3WritePtr], m_pwsHLS.ID3BuffSize - m_pwsHLS.ID3WritePtr);
                return;
            }
            if (m_controlCounter < 100) {
                int res = read_ID3_Header(&m_pwsHLS.ID3Buff[m_pwsHLS.ID3ReadPtr], m_pwsHLS.ID3BuffSize - m_pwsHLS.ID3ReadPtr);
                if (res >= 0) m_pwsHLS.ID3ReadPtr += res;
                if (m_pwsHLS.ID3ReadPtr > m_pwsHLS.ID3BuffSize) {
                    AUDIO_LOG_ERROR("buffer overflow");
                    stopSong();
                    return;
                }
                return;
            }
            if (m_controlCounter != 100) return;

            size_t ws = InBuff.writeSpace();
            if (ws >= m_pwsHLS.ID3BuffSize - m_pwsHLS.ID3ReadPtr) {
                memcpy(InBuff.getWritePtr(), &m_pwsHLS.ID3Buff[m_pwsHLS.ID3ReadPtr], m_pwsHLS.ID3BuffSize - m_pwsHLS.ID3ReadPtr);
                InBuff.bytesWritten(m_pwsHLS.ID3BuffSize - m_pwsHLS.ID3ReadPtr);
            } else {
                int t = 0;
                memcpy(InBuff.getWritePtr(), &m_pwsHLS.ID3Buff[m_pwsHLS.ID3ReadPtr], ws);
                InBuff.bytesWritten(ws);
                while (true) {
                    if (InBuff.writeSpace() >= m_pwsHLS.ID3BuffSize - (m_pwsHLS.ID3ReadPtr + ws)) {
                        memcpy(InBuff.getWritePtr(), &m_pwsHLS.ID3Buff[ws + m_pwsHLS.ID3ReadPtr], m_pwsHLS.ID3BuffSize - (m_pwsHLS.ID3ReadPtr + ws)); // write everything that fits into the buffer
                        InBuff.bytesWritten(m_pwsHLS.ID3BuffSize - (m_pwsHLS.ID3ReadPtr + ws));
                        break;
                    }
                    t++;
                    vTaskDelay(10); // wait until the buffer is free
                    if (t == 10) {
                        AUDIO_LOG_ERROR("InBuff is full");
                        break;
                    }
                }
            }
            m_pwsHLS.ID3Buff.reset();
            m_pwsHLS.byteCounter += m_pwsHLS.ID3BuffSize;
            m_pwsHLS.firstBytes = false;
        }

        size_t bytesWasWritten = 0;
        if (InBuff.writeSpace() >= m_pwsHLS.availableBytes) {
            //    if(availableBytes > 1024) availableBytes = 1024; // 1K throttle
            bytesWasWritten = audioFileRead(InBuff.getWritePtr(), m_pwsHLS.availableBytes);
        } else {
            bytesWasWritten = audioFileRead(InBuff.getWritePtr(), InBuff.writeSpace());
        }
        InBuff.bytesWritten(bytesWasWritten);

        m_pwsHLS.byteCounter += bytesWasWritten;

        if (m_pwsHLS.byteCounter == m_audioFileSize || m_pwsHLS.byteCounter == m_pwsHLS.chunkSize) {
            m_pwsHLS.f_chunkFinished = true;
            m_pwsHLS.byteCounter = 0;
        }
    }

    if (m_pwsHLS.f_chunkFinished) {
        // R711: 仿 R702 TS 流的独立续拉水位，给普通 HLS（AAC 分片，非 TS）拆出
        // HLS_RELOAD_LEVEL（默认 384KB≈1.5 片），复用 hlsTsReloadLevel() 夹到
        // InBuff 75% 防写满死等。旧判据 BUFFER_TRESHOLD_HLS*2=128KB < 单片 253KB，
        // 导致每片边界必见底、取下一片有空窗 → 周期性静音（哑一下）。抬高后
        // 分片播完前就把下一片拉进来，填平空窗。起播门槛(5607/5732)不动。
        const uint32_t r711Level = hlsTsReloadLevel(settings.HLS_RELOAD_LEVEL, InBuff.getBufsize());
        // R746: 起播前(!m_f_stream)不设卡——R729 起播门槛 500KB，MP3 分片 160KB
        // 爬到 480KB 正好卡在 R711 门控(384KB)与门槛(500KB)之间死锁：门控挡住
        // 第 4 片、解码器被 m_f_stream=0 拦着不消费、fill 永远到不了 500KB
        // （b724 实测 fill 钉死 480235、R744 SET 零触发、74s 看护杀会话）。
        // 没出声前分片只管往里灌，攒过门槛置位后恢复 384KB 门控。InBuff
        // 4MB 上限远大于 500KB，不会写满。
        if (m_f_stream || InBuff.bufferFilled() < r711Level) {
            m_pwsHLS.f_chunkFinished = false;
            m_f_continue = true;
            // R711 探针：分片续拉时打一行水位（WARN，release 可见），每片约
            // 10s 一次，频率天然受限不刷屏；刷机后据此验证空窗是否填平。
            AUDIO_LOG_WARN("R711 reload f={} lv={}",
                           (int)InBuff.bufferFilledNonBlocking(), (int)r711Level);
        }
    }

    // if the buffer is often almost empty issue a warning or try a new connection - - - - - - - - - - - - - - - - - - -
    if (m_f_stream) { streamDetection(m_pwsHLS.availableBytes); }

    if (InBuff.bufferFilled() > settings.BUFFER_TRESHOLD_HLS && !m_f_stream) { // waiting for buffer filled
        m_f_stream = true;                                                     // ready to play the audio data
        // R744: 置位探针。R743 实测音悦台（HLS+MP3）m_f_stream 永远 0 而 fill 368KB，
        // 但此置位代码按理应触发——直接看它触没触发、触发时的现场。5 秒限频。
        {
            static uint32_t r744LogMs = 0;
            const uint32_t r744Now = millis();
            if ((uint32_t)(r744Now - r744LogMs) >= 5000) {
                r744LogMs = r744Now;
                AUDIO_LOG_WARN("R744 m_f_stream SET fill={} dataMode={} codec={} streamType={}",
                               (int)InBuff.bufferFilledNonBlocking(), (int)m_dataMode, (int)m_codec, (int)m_streamType);
            }
        }
        // uint16_t filltime = millis() - m_t0;
        info(*this, Audio::evt_info, "stream ready");
        // info(*this, Audio::evt_info, "buffer filled in {} ms", filltime);
    }
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::playAudioData() {

    // R743: HLS+MP3 无声诊断探针。音悦台（HLS+MP3 分片）取流正常（InBuff
    // 水位 320KB+）但 pos=0/0s 无首声、R720DEC 解码探针零触发——音频任务
    // 解码疑似被 guard 拦住。打 m_f_stream 值 + InBuff 水位 + 各 guard 变量，
    // 区分「被 guard 拦」与「进了解码但同步字没找到」。WARN 级、5 秒限频。
    {
        static uint32_t r743LogMs = 0;
        const uint32_t r743Now = millis();
        if ((uint32_t)(r743Now - r743LogMs) >= 5000) {
            r743LogMs = r743Now;
            AUDIO_LOG_WARN("R743 playAudioData enter m_f_stream={} fill={} running={} eof={} lock={}",
                           (int)m_f_stream, (int)InBuff.bufferFilledNonBlocking(),
                           (int)m_f_running, (int)m_f_eof, (int)m_f_lockInBuffer);
        }
    }

    // R680: 暂停必须立即静音。原 guard 只看 m_f_stream——pauseResume() 把
    // m_f_running 翻成 false 后 m_f_stream 仍是 true，于是这里继续把 SamplesBuff
    // 里已解码的 PCM 用 playChunk() 播出去，表现为"点暂停要等缓存播完才停"。
    // 加 !m_f_running：暂停后本轮直接返回，不再取 SamplesBuff、不再解码写 I2S。
    // m_f_running 的读写同在 mutex_audioTask 临界区（performAudioTask 持锁调用本
    // 函数、pauseResume 持锁翻转），无跨任务可见性问题；SamplesBuff 残余数据保留，
    // 恢复播放时从暂停点继续，不吞音频。连接/LaneStream/InBuff/解码器一概不动。
    if (m_f_eof || m_f_lockInBuffer || !m_f_stream || !m_f_running) {
        vTaskDelay(1);
        return;
    } // guard, stream not ready / eof / InBuff locked / paused / not running
    if (SamplesBuff.bufferFilled()) { playChunk(); } // guard, play samples first

    if (m_validSamples) {
        cacheSamples();
        return;
    }
    //--------------------------------------------------------------------------------
    m_pad.count = 0;
    m_pad.bytesToDecode = InBuff.readSpace();
    m_pad.bytesDecoded = 0;

    if (m_f_firstPlayCall) {
        m_f_firstPlayCall = false;
        m_audioDataReadPtr = 0;
        m_pad.count = 0;
        m_pad.oldAudioDataSize = 0;
        m_bytesNotConsumed = 0;
        m_pad.lastFrames = false;
        m_f_lastFramesLogged = false;
    }
    //--------------------------------------------------------------------------------

    if (!isFile() && !isStream()) return;

    // R647 审查修复（H1a）：解码互斥量超时绝不闯入。原来不检查 take 返回值，
    // 超时后照常进入临界区并在退出处无条件 Give——Give 释放的可能不是自己
    // 持有的锁（FreeRTOS 非持有者 Give 属未定义行为），第三方 stopSong() 拿到
    // 「假释放」的锁后 destroy_decoder 与真正持锁者并发 → 解码器 UAF 硬崩溃。
    // 现在超时直接跳过本轮解码（下轮 1ms 后再来），退出处只释放自己拿到的锁。
    if (xSemaphoreTake(mutex_audioTaskIsDecoding, 1 * configTICK_RATE_HZ) != pdTRUE) {
        AUDIO_LOG_WARN("playAudioData: decode mutex busy, skip round");
        return;
    }
    {
        m_pad.bytesDecoded = 0;
        if (isFile()) {
            if (!m_audioDataSize) goto exit; // no data to decode if filesize is 0
            if (m_audioDataSize - m_audioDataReadPtr == 128) {
                m_f_ID3v1TagFound = true;
                m_f_eof = true;
                AUDIO_LOG_WARN("eof flag: id3v1 tail, read {} size {}", m_audioDataReadPtr, m_audioDataSize);
                goto exit;
            }
            if (m_audioDataSize <= m_audioDataReadPtr) {
                m_f_eof = true;
                AUDIO_LOG_WARN("eof flag: read {} size {}", m_audioDataReadPtr, m_audioDataSize);
                goto exit;
            }

            if (m_audioDataStart + m_audioDataSize <= m_audioFilePosition) m_f_allDataReceived = true;
            if (m_audioDataSize - m_audioDataReadPtr <= InBuff.getMaxBlockSize()) m_pad.lastFrames = true;
            if (m_pad.lastFrames && !m_f_lastFramesLogged) {
                m_f_lastFramesLogged = true;
                AUDIO_LOG_WARN("last frames: read {} size {} buffered {}", m_audioDataReadPtr, m_audioDataSize, InBuff.bufferFilled());
            }

            if (m_pad.lastFrames) {
                m_pad.bytesToDecode = min(InBuff.readSpace(), (size_t)(m_audioDataSize - m_audioDataReadPtr));
                m_pad.bytesDecoded = sendBytes(InBuff.getReadPtr(), m_pad.bytesToDecode);
            } else {
                m_pad.bytesToDecode = InBuff.readSpace();
                if (m_pad.bytesToDecode >= InBuff.getMaxBlockSize()) { m_pad.bytesDecoded = sendBytes(InBuff.getReadPtr(), m_pad.bytesToDecode); }
            }
        }

        if ((isStream())) {
            if (m_f_allDataReceived) { // Google TTS, OpenAI
                m_pad.lastFrames = true;
                if (!InBuff.bufferFilled()) {
                    m_f_eof = true;
                    goto exit;
                }
            }
            if (m_pad.lastFrames) {
                if (m_f_chunked) {
                    m_pad.bytesToDecode = InBuff.readSpace();
                } else {
                    m_pad.bytesToDecode = min(InBuff.readSpace(), (size_t)(m_audioDataStart + m_audioDataSize - m_audioDataReadPtr));
                }
                m_pad.bytesDecoded = sendBytes(InBuff.getReadPtr(), m_pad.bytesToDecode);
            } else {
                m_pad.bytesToDecode = InBuff.readSpace();
                if (m_pad.bytesToDecode >= InBuff.getMaxBlockSize()) { m_pad.bytesDecoded = sendBytes(InBuff.getReadPtr(), m_pad.bytesToDecode); }
            }
        }

        if (m_pad.bytesDecoded > 0) {
            InBuff.bytesWasRead(m_pad.bytesDecoded);
            m_audioDataReadPtr += m_pad.bytesDecoded;
        }
    }
exit:
    xSemaphoreGive(mutex_audioTaskIsDecoding);
    AUDIO_LOG_DEBUG("m_audioDataReadPtr {}, m_audioDataSize {}", m_audioDataReadPtr, m_audioDataSize);
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
std::vector<ps_ptr<char>> Audio::readHeader() {

    uint16_t                  pos = 0;
    std::vector<ps_ptr<char>> hdr_lines;
    m_httpRespHdrBuff.clear();

    while (true) { // read the header first and store it in m_httpRespHdrBuff
        // R742: 响应头等待 5s→12s。实测蜻蜓 lhttp.qingting.fm 直播流首字节
        // 延迟抖动 0.5~6.1s（与请求头无关，同 curl 反复测得），5s 超时正好切在
        // 它的抖动区间内：b719 现场日志 399s 发 GET /live/1676/64k.mp3、404s
        // readHeader timeout，连接活着但响应头没赶上 5s——运气好能播、运气差
        // 超时假死。12s 覆盖实测最差 6.1s 留一倍余量；真死连接多等 7s 后照走
        // 原有断流重连路径，代价可接受。
        int c = audioFileRead(12000);
        if (c < 0) {
            AUDIO_LOG_ERROR("timeout");
            hdr_lines.clear();
            return hdr_lines;
        }

        if (pos >= m_httpRespHdrBuff.size() - 1) {
            AUDIO_LOG_WARN("responseHeaderline overflow");
            m_httpRespHdrBuff[pos] = '\0';
            break;
        }
        m_httpRespHdrBuff[pos++] = c;
        if (m_httpRespHdrBuff.ends_with("\r\n\r\n") || m_httpRespHdrBuff.ends_with("\n\n")) break;
    }

    pos = 0;

    while (true) { // m_httpRespHdrBuff -> vec hdr_lines
        int idx = m_httpRespHdrBuff.index_of('\n', pos);
        if (idx < 0) break;
        ps_ptr<char> line = m_httpRespHdrBuff.substr(pos, idx - pos);
        line.remove_chars("\r");
        if (line.valid()) hdr_lines.push_back(std::move(line));
        pos = idx + 1;
    }
    return hdr_lines;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
Audio::HeaderResult Audio::parseHeaderLine(ps_ptr<char> name, ps_ptr<char> value, ps_ptr<char>& redirectUrl) {

    if (name.starts_with_icase("icy-")) {
        // —— ICY BLOCK ————————————————————————————————————————————————————————————————————————————————————————————
        m_phreh.f_icy_data = true;
        latinToUTF8(value);
        if (name.equals_icase("icy-genre")) { info(*this, Audio::evt_genre, "{}", value); }  // Ambient, Rock, etc
        if (name.equals_icase("icy-logo")) { info(*this, Audio::evt_icylogo, "{}", value); } // https://www.0nradio.com/logos/0n-70s_600x600.jpg
        if (name.equals_icase("icy-name")) { info(*this, Audio::evt_name, "{}", value); }
        if (name.equals_icase("icy-url")) { info(*this, Audio::evt_icyurl, "{}", value); }
        if (name.equals_icase("icy-description")) { info(*this, Audio::evt_icydescription, "{}", value); }
        if (name.equals_icase("icy-metaint")) { m_metaint = value.to_uint32(); }
        //    if (name.equals_icase("icy-br")) { m_nominal_bitrate = value.to_uint32() * 1000; }
        return HeaderResult::Continue;
    } // —— END ICY BLOCK ————————————————————————————————————————————————————————————————————————————————————————

    if (name.equals_icase("content-type")) { // content-type: text/html; charset=UTF-8
        int idx = value.index_of(';');
        if (idx > 0) value[idx] = '\0';
        if (parseContentType(value)) { return HeaderResult::ContentTypeSeen; }
    }

    else if (name.equals_icase("content-encoding")) {
        info(*this, Audio::evt_info, "{}:{}", name, value);
        if (value.contains("gzip")) {
            AUDIO_LOG_ERROR("can't extract gzip");
            return HeaderResult::Error;
        }
    }

    else if (name.equals_icase("content-disposition")) { // e.g we have this headerline:  content-disposition: attachment; filename=stream.asx
        int idx = value.index_of_icase("filename=");
        if (idx >= 0) {
            ps_ptr<char> fn;
            fn.assign(value.get() + idx + 9); // Position directly after "filename="
            fn.replace("\"", "");             // remove '\"' around filename if present
            info(*this, Audio::evt_info, "Filename is {}", fn.get());
        }
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("connection")) {
        if (value.contains_with_icase("close")) {
            m_f_connectionClose = true;
            info(*this, Audio::evt_info, "server connection mode: close");
        } else {
            m_f_connectionClose = false;
            info(*this, Audio::evt_info, "server connection mode: {}", value.c_get());
        }
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("content-length")) {
        m_audioFileSize = value.to_uint32();
        info(*this, Audio::evt_info, "content-length: {}", m_audioFileSize);
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("transfer-encoding")) {
        if (value.ends_with_icase("chunked")) { // Station provides chunked transfer
            m_f_chunked = true;
            info(*this, Audio::evt_info, "chunked data transfer");
            m_chunkcount = 0; // Expect chunkcount in DATA
            return HeaderResult::Continue;
        }
        AUDIO_LOG_WARN("{}: {}", name, value); // gzip, deflae,br ?
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("accept-ranges")) {
        if (value.ends_with_icase("bytes")) m_f_acceptRanges = true;
        // AUDIO_LOG_INFO("{}:{}", name, value);
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("content-range")) {
        AUDIO_LOG_WARN("{}: {}", name, value);   // 诊断：Range 响应到底给了哪一段
        m_f_acceptRanges = true;
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("www-authenticate")) {
        AUDIO_LOG_WARN("authentification failed, wrong credentials?");
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("server:")) {
        info(*this, Audio::evt_info, "{}; {}", name, value);
        return HeaderResult::Continue;
    }

    else if (name.starts_with_icase("http/")) { // HTTP status error code
        int sc = atoi(name.get() + 9);
        if (sc > 310) { // e.g. HTTP/1.1 301 Moved Permanently, HTTP/1.1 302 Found
            info(*this, Audio::evt_streamtitle, "{}", name.get());
            return HeaderResult::Error;
        }
        return HeaderResult::Continue;
    }

    else if (name.equals_icase("location")) {
        redirectUrl = value;
        return HeaderResult::Redirect;
    }

    else {
        ;
    }

    return HeaderResult::Continue;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::parseHttpResponseHeader() { // this is the response to a GET / request

    if (m_dataMode != HTTP_RESPONSE_HEADER) return false;
    m_metaint = 0; // no metaint yet
    m_content_type.reset(); // R737: 清上次响应残留，保证探针 ct 是本次真实值

    m_phreh.reset();
    bool         ct_seen = false;
    int          pos = 0;
    ps_ptr<char> name;
    ps_ptr<char> value;
    ps_ptr<char> redirectUrl;
    int           statusCode = 0;
    unsigned long rangeStart = 0;
    unsigned long rangeEnd = 0;
    unsigned long rangeTotal = 0;
    bool          contentRangeSeen = false;

    auto header = readHeader();
    if (header.empty()) goto exit;

    for (auto& rhl : header) { // read the header line for line
        if (strncasecmp(rhl.c_get(), "HTTP/", 5) == 0) statusCode = atoi(rhl.c_get() + 9);
        if (strncasecmp(rhl.c_get(), "Content-Range:", 14) == 0) {
            contentRangeSeen = true;
            if (sscanf(rhl.c_get(), "%*[^:]: bytes %lu-%lu/%lu", &rangeStart, &rangeEnd, &rangeTotal) < 2) {
                AUDIO_LOG_WARN("content-range malformed: {}", rhl.c_get());
                goto exit;
            }
        }
        // rhl.println();
        int colon = rhl.index_of(':');
        if (colon < 0) {
            name = rhl;
            value.reset();
        } else {
            name = rhl.substr(0, colon);
            value = rhl.substr(colon + 1);
            value.trim();
        }
        switch (parseHeaderLine(name, value, redirectUrl)) {
            case HeaderResult::Continue: break;
            case HeaderResult::ContentTypeSeen: ct_seen = true; break;
            case HeaderResult::Redirect:
                if (redirectUrl.starts_with("http")) {
                    // R647 审查修复（M5）：重定向次数上限 5。原来无上限，循环
                    // 重定向源站（A→B→A）会把取流钉在无限请求循环，UI 永卡
                    // 「缓冲中」且永远到不了失败上报。connecttohost 入口清零。
                    if (++m_redirectCount > 5) {
                        AUDIO_LOG_WARN("too many redirects, giving up");
                        goto exit;
                    }
                    m_client->stop();
                    httpPrint(redirectUrl.c_get());
                    return true;
                }
                // http://live.rockmelodic-radio.com:8124/ --> Location:index.html?sid=1
                // so do nothing and try a different user agent
                break;
            case HeaderResult::Error: goto exit;
        }
        AUDIO_LOG_DEBUG("name: {}, value; {}", name, value);
    }

    // R737 探针（只读取证）：HLS 会话每次响应记录 状态码/CT/CL/URL 尾段。
    // hndt「有声 46s→断流→重连循环无声」必须先看源站真实返回（404/200/空 CL
    // /诡异 CT）才能定案；此前 Range 假设已被本机复测证伪。清单+分片约每
    // 3~10s 一行，取证期可接受，定案后降级。
    if (m_playlistFormat == FORMAT_M3U8 || m_expectedPlsFmt == FORMAT_M3U8) {
        const char*  u = m_currentHost.valid() ? m_currentHost.c_get() : "";
        const size_t ulen = strlen(u);
        AUDIO_LOG_WARN("R737 st={} ct={} cl={} url=...{}",
                       statusCode,
                       (m_content_type.valid() && m_content_type.strlen()) ? m_content_type.c_get() : "-",
                       (unsigned long)m_audioFileSize,
                       ulen > 48 ? u + (ulen - 48) : u);
        if (statusCode >= 200 && statusCode < 400) m_r738Refetch = 0; // R738: 成功即清零
    }

    // R738 自愈：HLS 会话内源站 4xx/5xx（最常见：分片过期 404，hndt 窗口仅
    // 3×10s）不再走 exit→stopSong→断流重连(20s+ 周期)，而是立即重取清单。
    // 依据：本机复测证实 hndt 对过期分片无论带不带 Range 一律 404；重取清单
    // 即拿到新窗口分片，秒级恢复。连续 4 次仍错（清单/源站真坏）才落回原
    // stopSong 路径交由 NetRadio 断流重连。断开旧连接防 4xx 响应体残留污染。
    if (m_playlistFormat == FORMAT_M3U8 && statusCode >= 400 && m_m3u8_host.valid()) {
        if (m_r738Refetch < 4) {
            m_r738Refetch++;
            AUDIO_LOG_WARN("R738 st={} -> refetch playlist ({}/4)", statusCode, (int)m_r738Refetch);
            if (m_client && m_client->connected()) m_client->stop();
            httpPrint(m_m3u8_host.get()); // 内部置 dataMode=HTTP_RESPONSE_HEADER
            return true;
        }
        AUDIO_LOG_WARN("R738 give up after {} tries", (int)m_r738Refetch);
    }

    if (ct_seen) {
        goto lastToDo;
    } else {
        goto exit;
    }

exit: // termination condition
    m_dataMode = AUDIO_NONE;
    stopSong();
    return false;

lastToDo:
    // R172：首段必须确实是我们请求的 0..20479（小文件则到 EOF）。
    // 200 表示服务器忽略 Range，直接按原来的整文件流处理；异常 206 则重发开放 Range。
    // R211：部分源站（如 Firstory / Goog CDN）忽略 Range 上限，对 `Range: bytes=0-20479`
    // 回 `206 Content-Range: bytes 0-(total-1)/total`（整文件）。这类响应同样可用：
    // 206 + rangeStart=0 + rangeEnd 覆盖请求探测段即视为有效首段，保持 range session，
    // 避免 stop 连接重发后 m_rangeResponseEnd 变 UINT32_MAX、M4A 头部三段定位失效
    // （现场 b284：`m4a range session disabled status 206` → 长期位0/0 → R206 停播）。
    if (m_f_m4aRangeSession) {
        const uint32_t expectedEnd = (rangeTotal > 0 && rangeTotal <= 20480) ? (uint32_t)rangeTotal - 1 : 20479;
        const bool fullFileProbe = statusCode == 206 && contentRangeSeen && rangeStart == 0 &&
                                   rangeTotal > 20480 && rangeEnd >= expectedEnd &&
                                   rangeEnd == (uint32_t)rangeTotal - 1;
        const bool validProbe = statusCode == 206 && contentRangeSeen && rangeStart == 0 &&
                                rangeTotal > 0 && (rangeEnd == expectedEnd || fullFileProbe);
        if (validProbe) {
            m_rangeResponseEnd = (uint32_t)rangeEnd;
            m_f_acceptRanges = true; // 已用实际 206 验证，不依赖 Accept-Ranges 声明
            // R479：Content-Length（5573 行）只是本次 206 响应段的长度（首段 20480 B），
            // 不是全文件长度。此处必须用 Content-Range 的 total 覆盖 m_audioFileSize，
            // 否则 processWebFile 4897 行的 m_audioFilePosition < m_audioFileSize 恒 false
            // → 首段读完无法续段（m4a continue at 永不触发），且 4982 行 atEof 误判为
            // 文件读完 → 5014 行 m4a header incomplete → stopSong 落回 IDLE。
            // R477（step skip）/ R478（headerSeekPending 排除 progressive）两处已正确，
            // 只差这一个全文件长度即可打通首段→续段→M4A_OKAY 全链路。
            // 仅在 M4A Range 会话 + validProbe 下覆盖；非 M4A / 200 响应 / 无效探测
            // 一律不进本分支，MP3/AAC/电台/本地文件零影响。
            if (rangeTotal > 0) m_audioFileSize = (uint32_t)rangeTotal;
            AUDIO_LOG_WARN("m4a range session 0-{} total {} fullFile {} fileSize {}", rangeEnd, rangeTotal, (int)fullFileProbe, (unsigned long)m_audioFileSize);
        } else {
            m_f_m4aRangeSession = false;
            m_rangeResponseEnd = UINT32_MAX;
            AUDIO_LOG_WARN("m4a range session disabled status {}", statusCode);
            if (statusCode == 206) {
                if (m_client->connected()) m_client->stop();
                if (!httpRange(0) || !parseHttpRangeHeader(0)) goto exit;
                m_audioFilePosition = 0;
                m_f_allDataReceived = false;
                return true;
            }
        }
    }
    m_streamType = ST_WEBSTREAM;
    if (m_audioFileSize > 0) m_streamType = ST_WEBFILE; // content length found
    if (m_phreh.f_icy_data) m_streamType = ST_WEBSTREAM;
    if (m_f_tts) m_streamType = ST_WEBSTREAM; // this is from AI or GoogleTTS(AI response)

    if (ct_seen && m_playlistFormat == FORMAT_M3U8 && !m_m3u8_host.valid()) { m_m3u8_host = m_lastHost; }

    if (m_codec != CODEC_NONE) {
        m_dataMode = AUDIO_DATA; // Expecting data now
    } else if (m_playlistFormat != FORMAT_NONE) {
        m_dataMode = AUDIO_PLAYLISTINIT; // playlist expected
        // AUDIO_LOG_INFO("now parse playlist");
    } else {
        if (m_content_type == "text/html") { // SHOUTcast http://server1.chilltrax.com:9000/
            if (!m_f_alternative_user_agent) {
                m_f_alternative_user_agent = true;
                m_client->stop();
                AUDIO_LOG_INFO("The http-request was unsuccessful; use a different User-Agent");
                httpPrint(m_currentHost.c_get());
                return true;
            }
            AUDIO_LOG_INFO("{} is probably an HTML page", m_currentHost.c_get());
        } else {
            AUDIO_LOG_INFO("unknown content found at: {}, content type is: {}", m_currentHost.c_get(), m_content_type);
        }
        goto exit;
    }

    AUDIO_LOG_DEBUG("playlistFormat {}, dataMode {}, streamType: {}", plsFmtStr[m_playlistFormat], dataModeStr[m_dataMode], streamTypeStr[m_streamType]);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::parseHttpRangeHeader(uint32_t position) { // this is the response to a Range request

    if (m_dataMode != HTTP_RANGE_HEADER) return false;

    ps_ptr<char> name;
    ps_ptr<char> value;
    ps_ptr<char> redirectUrl;
    int           statusCode = 0;
    unsigned long rangeStart = 0;
    unsigned long rangeEnd = 0;
    unsigned long rangeTotal = 0;
    bool          contentRangeSeen = false;
    uint32_t      sourceFileSize = m_audioFileSize;

    auto header = readHeader();
    if (header.empty()) goto exit;

    for (auto& rhl : header) { // read the header line for line
        if (strncasecmp(rhl.c_get(), "HTTP/", 5) == 0) {
            statusCode = atoi(rhl.c_get() + 9);
        }
        if (strncasecmp(rhl.c_get(), "Content-Range:", 14) == 0) {
            contentRangeSeen = true;
            if (sscanf(rhl.c_get(), "%*[^:]: bytes %lu-%lu/%lu", &rangeStart, &rangeEnd, &rangeTotal) < 2) {
                AUDIO_LOG_WARN("range malformed: {}", rhl.c_get());
                goto exit;
            }
        }
        int colon = rhl.index_of(':');
        if (colon < 0) {
            name = rhl;
            value.reset();
        } else {
            name = rhl.substr(0, colon);
            value = rhl.substr(colon + 1);
            value.trim();
        }
        switch (parseHeaderLine(name, value, redirectUrl)) {
            case HeaderResult::Continue: break;
            case HeaderResult::Error: goto exit;
            default: break;
        }
    }
    if (statusCode != 206) {
        AUDIO_LOG_WARN("range status {} expected 206 pos {}", statusCode, position);
        goto exit;
    }
    if (!contentRangeSeen || rangeStart != position) {
        AUDIO_LOG_WARN("range mismatch requested {} received {} seen {}", position, rangeStart, (int)contentRangeSeen);
        goto exit;
    }
    AUDIO_LOG_WARN("range ok {}-{} total {}", rangeStart, rangeEnd, rangeTotal);
    m_audioFileSize = rangeTotal > 0 ? (uint32_t)rangeTotal : sourceFileSize;
    m_rangeResponseEnd = m_f_m4aRangeSession ? (uint32_t)rangeEnd : UINT32_MAX;
    m_dataMode = AUDIO_DATA;
    return true;

exit:
    m_audioFileSize = sourceFileSize;
    return false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::initializeDecoder() {
    if (m_decoder) {
        AUDIO_LOG_WARN("stopSong first");
        return true;
    }
    uint8_t r732codecBefore = m_codec;
    m_codec = determineCodec(m_codec); // OGG cn be VORBIS, FLAC or OPUS, contentType must not always be correct
    // R732-P4（只读取证）：解码器最终采用 codec。before→after 若被 determineCodec 改动会在此显示
    AUDIO_LOG_WARN("R732-P4 decoder codec {} -> {} m3u8Codec={} playFmt={}",
                   (int)r732codecBefore, (int)m_codec, (int)m_m3u8Codec, (int)m_playlistFormat);

    const char* type = nullptr;
    switch (m_codec) {
        case CODEC_MP3:
            type = "MP3";
            InBuff.setMaxBlocksize(m_frameSizeMP3);
            break;
        case CODEC_AAC:
            type = "AAC";
            InBuff.setMaxBlocksize(m_frameSizeAAC);
            break;
        case CODEC_M4A:
            type = "AAC";
            InBuff.setMaxBlocksize(m_frameSizeAAC);
            break;
        case CODEC_FLAC:
            type = "FLAC";
            InBuff.setMaxBlocksize(m_frameSizeFLAC);
            break;
        case CODEC_OPUS:
            type = "OPUS";
            InBuff.setMaxBlocksize(m_frameSizeOPUS);
            break;
        case CODEC_VORBIS:
            type = "VORBIS";
            InBuff.setMaxBlocksize(m_frameSizeVORBIS);
            break;
        case CODEC_WAV:
            type = "WAV";
            InBuff.setMaxBlocksize(m_frameSizeWav);
            break;
        default:
            AUDIO_LOG_ERROR("unknown decoder");
            stopSong();
            return false;
            break;
    }

    if (type) {
        m_decoder = createDecoder(type);
        if (!m_decoder || !m_decoder->init(m_outbuffSize)) {
            AUDIO_LOG_ERROR("The {Decoder could not be initialized", type);
            stopSong();
            return false;
        }
    }
    info(*this, Audio::evt_info, "{}Decoder has been initialized", m_decoder->whoIsIt());
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// R191p: external feed mode (network TV single-connection mux).
// Let this Audio object enter MP3 stream playback state, but the caller writes
// MP3 bytes into InBuff via feedExternalMP3() instead of the library opening
// its own HTTP connection. The existing connecttohost()/radio path is untouched.
// Key: m_dataMode = AUDIO_NONE so Audio::loop() switch hits no case -> it will
// not call processWebStream() to read m_client and overwrite our external bytes.
// But m_streamType = ST_WEBSTREAM + m_f_stream = true so isStream() is true and
// audioTask's playAudioData() decodes from InBuff into I2S.
bool Audio::beginExternalMP3() {
    // R191y: 外部流没有 m_client，必须用 skipNetwork 变体，否则换台时
    // stopSong() 访问 m_client->connected() 触发 Panic（板端 /log 实证）。
    stopSong(true);
    initInBuff();
    // R647 审查修复（L11）：InBuff.reset() 直写 5 个指针/状态字段，原来在
    // stopSong 释锁之后裸调；stopSong 等锁超时（audioTask 卡在超长解码轮）时
    // 会与 playAudioData 的 readSpace() 并发撕裂。照 resetExternalMP3() 的
    // 正确写法持解码锁做 reset；1s 等不到说明 audioTask 病态卡死，中止起播。
    if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(1000)) != pdTRUE) {
        AUDIO_LOG_ERROR("beginExternalMP3: decode mutex busy -> abort");
        return false;
    }
    InBuff.reset();
    xSemaphoreGive(mutex_audioTaskIsDecoding);
    // stopSong 会静音；外部流从 playChunk 首帧才恢复 mute，这里显式恢复，
    // 避免 audioTask 尚未走到 playChunk 时这段时间完全没有声音。
    m_audio_items.mute = m_f_mute;

    m_codec          = CODEC_MP3;
    m_expectedCodec  = CODEC_MP3;
    m_streamType     = ST_WEBSTREAM;
    m_dataMode       = AUDIO_NONE;
    m_playlistFormat = FORMAT_NONE;
    m_f_eof          = false;
    m_f_allDataReceived = false;
    m_f_firstPlayCall   = true;
    m_f_running      = true;
    m_f_stream       = true;

    if (!initializeDecoder()) {
        AUDIO_LOG_ERROR("beginExternalMP3: MP3 decoder init failed");
        m_f_running = false;
        m_f_stream  = false;
        return false;
    }
    // R191af: initializeDecoder() 刚把 InBuff 门槛设成 18000(电台抗抖动值)。
    // 外部流要低延迟——覆盖成 2048，让首帧音频约 0.13s 就出声，和零缓冲的
    // 视频对齐。只作用于本次外部流实例，不影响电台/播客路径。
    InBuff.setMaxBlocksize(m_frameSizeMP3External);
    if (!m_f_audioTaskIsRunning) startAudioTask();
    info(*this, Audio::evt_info, "external MP3 stream ready");
    return true;
}

// R191ae: 换台时的轻量复位。
// 旧做法是在 netTvEnter() 里重新 beginExternalMP3() -> stopSong(true)：
//   stopSong() 会 xSemaphoreTake(mutex_audioTaskIsDecoding, 1000ms) 等 audioTask
//   解完当前 18000 字节大块，板端 /log 实测「循环阻塞 1109~1495ms」——主循环
//   卡住、编码器换台迟钝；等锁超时还会跳过 destroy_decoder()，于是
//   initializeDecoder() 见到 m_decoder 非空直接 return，上一台的 Huffman/IMDCT
//   状态串到新频道，报「MP3, invalid Huffman code words / overran end of
//   bitstream」而破音。
// 换台只需要两件事：①丢弃 InBuff 里上一台的残留字节；②把 decoder 的 DSP
//   状态清零（MP3Decoder::clear 把 overlap-add/Huffman 状态恢复为 0）。
//   绝不碰 mutex、不销毁 decoder、不改 m_f_running/m_f_stream，所以是毫秒级、
//   不会阻塞主循环，也不会让 audioTask 与解码状态脱节。
void Audio::resetExternalMP3() {
    if (!m_decoder) return;                 // 还没起播，无需复位
    // audioTask 的 playAudioData() 持 mutex_audioTaskIsDecoding 解码。清 InBuff
    // 和 decoder DSP 状态必须与它互斥，否则会读到半帧。但 stopSong 用的是
    // 1000ms 长等待（实测卡 1109~1495ms），这里只给 120ms：audioTask 解完
    // 当前块通常几十毫秒内就释放，拿不到就放弃本次复位（下一块自然追上），
    // 绝不让主循环卡住。
    if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(120)) != pdTRUE) return;
    m_f_lockInBuffer = true;                // 暂停 feedExternalMP3，避免边清边写
    InBuff.reset();                         // 丢弃上一台残留的 MP3 字节
    m_decoder->clear();                     // DSP 状态清零，避免跨台串扰/破音
    m_f_firstPlayCall   = true;
    m_f_allDataReceived = false;
    m_f_eof             = false;
    m_f_lockInBuffer    = false;
    xSemaphoreGive(mutex_audioTaskIsDecoding);
}

// Write external MP3 bytes into InBuff (non-blocking: at most writeSpace()).
// Returns bytes actually written; caller retries the rest next tick.
size_t Audio::feedExternalMP3(const uint8_t* data, size_t len) {
    if (!data || !len || !m_f_running || m_f_lockInBuffer) return 0;
    size_t written = 0;
    while (written < len) {
        size_t ws = InBuff.writeSpace();
        if (!ws) break;
        size_t n = ws < (len - written) ? ws : (len - written);
        uint8_t* dst = InBuff.getWritePtr();
        if (!dst) break;
        memcpy(dst, data + written, n);
        InBuff.bytesWritten(n);
        written += n;
    }
    return written;
}

void Audio::endExternalMP3() {
    stopSong();
}


bool Audio::parseContentType(ps_ptr<char> ct) {
    m_content_type = ct;
    enum : int { CT_NONE, CT_MP3, CT_AAC, CT_M4A, CT_WAV, CT_FLAC, CT_PLS, CT_M3U, CT_ASX, CT_M3U8, CT_TXT, CT_AACP, CT_OPUS, CT_OGG, CT_VORBIS };

    // MIME types and their CT_Val values
    static const struct {
        const char* mime_type;
        int         ct_val;
    } mime_map[] = {
        {"audio/mpeg", CT_MP3},
        {"audio/mpeg3", CT_MP3},
        {"audio/x-mpeg", CT_MP3},
        {"audio/x-mpeg-3", CT_MP3},
        {"audio/mp3", CT_MP3},
        {"audio/aac", CT_AAC},
        {"audio/x-aac", CT_AAC},
        {"audio/aacp", CT_AAC},
        {"video/mp2t", CT_AAC},
        {"audio/mp2t", CT_AAC},
        {"video/m2ts", CT_AAC},
        {"audio/mp4", CT_M4A},
        {"audio/m4a", CT_M4A},
        {"audio/x-m4a", CT_M4A},
        // Audio-only .m4a files are often served with a video MIME type
        // (Alist/WebDAV/nginx do this); without the alias the response was
        // rejected as an unknown Content-Type and the file would not play.
        {"video/mp4", CT_M4A},
        {"video/x-m4a", CT_M4A},
        {"audio/wav", CT_WAV},
        {"audio/x-wav", CT_WAV},
        // 有些 NAS / WebDAV（例：Alist）把 wav 标成 audio/wave，表里没有这一项
        // 会被当成不支持的 Content-Type 直接拒播（表现为「无法解码」，R44）。
        {"audio/wave", CT_WAV},
        {"audio/vnd.wave", CT_WAV},
        {"audio/x-wave", CT_WAV},
        {"audio/flac", CT_FLAC},
        {"audio/x-flac", CT_FLAC},
        {"audio/scpls", CT_PLS},
        {"audio/x-scpls", CT_PLS},
        {"application/pls+xml", CT_PLS},
        {"audio/mpegurl", CT_M3U},
        {"audio/x-mpegurl", CT_M3U},
        {"audio/ms-asf", CT_ASX},
        {"video/x-ms-asf", CT_ASX},
        {"audio/x-ms-asx", CT_ASX},
        {"application/ogg", CT_OGG},
        {"audio/ogg", CT_OGG},
        {"application/vnd.apple.mpegurl", CT_M3U8},
        {"application/hls+xml", CT_M3U8},
        {"application/x-mpegurl", CT_M3U8},
        {"application/octet-stream", CT_TXT},
        {"application/asx", CT_TXT},
        {"video/asf", CT_TXT},
        {"text/html", CT_TXT},
        {"text/plain", CT_TXT},
        {"application/json", CT_TXT},
        {NULL, CT_NONE} // Final marker
    };

    ct.trim();

    m_codec = CODEC_NONE;
    int ct_val = CT_NONE;

    // Search in the Lookup table
    for (int i = 0; mime_map[i].mime_type != NULL; i++) {
        ct.toLowerCase();
        if (ct.equals(mime_map[i].mime_type)) {
            ct_val = mime_map[i].ct_val;
            break;
        }
    }

    // Special cases for video/mp2t and audio/mp2t
    if (ct_val == CT_AAC && (ct == "video/mp2t" || ct == "audio/mp2t") && m_m3u8Codec == CODEC_MP3) { ct_val = CT_MP3; }
    // Special case for audio/mpegurl
    if (ct_val == CT_M3U && ct == "audio/mpegurl" && m_expectedPlsFmt == FORMAT_M3U8) { ct_val = CT_M3U8; }
    // Special case for application/json
    if (ct_val == CT_TXT && ct == "application/json" && m_expectedPlsFmt == FORMAT_M3U8) { ct_val = CT_M3U8; }

    // exam for invalid content types
    if (ct_val == CT_NONE) {
        AUDIO_LOG_WARN("ContentType {} not supported", ct);
        return false;
    }

    // allocation of m_codec and m_playlist format
    // R476（根治）：部分源站（蜻蜓 vohwod-client-sign.qtfm.cn 等）把 .m4a 音频的
    // Content-Type 错报成 audio/mpeg（CT_MP3）。原来这里无条件按 Content-Type 定
    // codec，把已经由 .m4a 后缀正确判成 M4A 的流覆盖回 MP3 → 按 MP3 找同步字失败
    // → samples 0 → 误判「无法解码」（老毛病 R64/R182 一直没根治）。
    // 与下方 CT_TXT 分支「按后缀兜底」一致：URL 后缀是更可信的明确意图，
    // 只要后缀明确判成 M4A，就不让乱报的 Content-Type 把它带偏。
    switch (ct_val) {
        case CT_MP3:
            m_codec = (m_expectedCodec == CODEC_M4A) ? CODEC_M4A : CODEC_MP3;
            if (m_codec == CODEC_M4A) AUDIO_LOG_WARN("R476 CT_MP3 but .m4a path, keep M4A");
            break;
        case CT_AAC:
            m_codec = (m_expectedCodec == CODEC_M4A) ? CODEC_M4A : CODEC_AAC;
            if (m_codec == CODEC_M4A) AUDIO_LOG_WARN("R476 CT_AAC but .m4a path, keep M4A");
            break;
        case CT_M4A: m_codec = CODEC_M4A; break;
        case CT_FLAC: m_codec = CODEC_FLAC; break;
        case CT_OPUS:
            m_codec = CODEC_OPUS;
            m_f_ogg = true;
            break;
        case CT_VORBIS:
            m_codec = CODEC_VORBIS;
            m_f_ogg = true;
            break;
        case CT_WAV: m_codec = CODEC_WAV; break;
        case CT_OGG:
            m_codec = CODEC_OGG;
            m_f_ogg = true;
            break;
        case CT_PLS: m_playlistFormat = FORMAT_PLS; break;
        case CT_M3U: m_playlistFormat = FORMAT_M3U; break;
        case CT_ASX: m_playlistFormat = FORMAT_ASX; break;
        case CT_M3U8: m_playlistFormat = FORMAT_M3U8; break;
        case CT_TXT:
            if (m_expectedCodec == CODEC_AAC) m_codec = CODEC_AAC;
            if (m_expectedCodec == CODEC_MP3) m_codec = CODEC_MP3;
            if (m_expectedCodec == CODEC_FLAC) m_codec = CODEC_FLAC;
            // NAS / WebDAV servers commonly answer "application/octet-stream"
            // (mapped to CT_TXT) for every file: fall back to the extension
            // for the remaining codecs too, instead of refusing to play them.
            if (m_expectedCodec == CODEC_M4A) m_codec = CODEC_M4A;
            if (m_expectedCodec == CODEC_WAV) m_codec = CODEC_WAV;
            if (m_expectedCodec == CODEC_OGG) {
                m_codec = CODEC_OGG;
                m_f_ogg = true;
            }
            if (m_expectedCodec == CODEC_OPUS) {
                m_codec = CODEC_OPUS;
                m_f_ogg = true;
            }
            if (m_expectedPlsFmt == FORMAT_ASX) m_playlistFormat = FORMAT_ASX;
            if (m_expectedPlsFmt == FORMAT_M3U) m_playlistFormat = FORMAT_M3U;
            if (m_expectedPlsFmt == FORMAT_M3U8) m_playlistFormat = FORMAT_M3U8;
            if (m_expectedPlsFmt == FORMAT_PLS) m_playlistFormat = FORMAT_PLS;
            break;
        default: AUDIO_LOG_ERROR("{}, unsupported audio format", ct); return false;
    }
    // R732-P2（只读取证）：Content-Type 判 codec 的一次全景。m3u8Codec 若残留上一台值会在此暴露
    AUDIO_LOG_WARN("R732-P2 ct={} ct_val={} m3u8Codec={} expectedCodec={} -> codec={} playFmt={}",
                   ct, ct_val, (int)m_m3u8Codec, (int)m_expectedCodec,
                   (int)m_codec, (int)m_playlistFormat);

    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::showstreamtitle(char* st) {
    if (!st) return;
    // example for ml:
    // StreamTitle='Oliver Frank - Mega Hitmix';StreamUrl='www.radio-welle-woerthersee.at';
    // or adw_ad='true';durationMilliseconds='10135';adId='34254';insertionType='preroll';
    // html: 'Bielszy odcie&#324; bluesa 682 cz.1' --> 'Bielszy odcień bluesa 682 cz.1'

    ps_ptr<char> ml;
    ps_ptr<char> title;
    ps_ptr<char> artist;
    ps_ptr<char> streamTitle;
    ps_ptr<char> sUrl;
    ml.htmlToUTF8(st); // convert to UTF-8

    int16_t idx1 = 0, idx2, idx4, idx5, idx6, idx7, titleLen = 0, artistLen = 0, titleStart = 0, artistStart = 0;

    // if(idx1 < 0) idx1 = indexOf(ml, "Title:", 0); // Title found (e.g. https://stream-hls.bauermedia.pt/comercial.aac/playlist.m3u8)
    // if(idx1 < 0) idx1 = indexOf(ml, "title:", 0); // Title found (e.g. #EXTINF:10,title="The Dan Patrick Show (M-F 9a-12p ET)",artist="zc1401"

    if (ml.index_of("StreamTitle='<?xml version=", 0) == 0) {
        /* e.g. xmlStreamTitle
              StreamTitle='<?xml version="1.0" encoding="utf-8"?><RadioInfo><Table><DB_ALBUM_ID>37364</DB_ALBUM_ID>
              <DB_ALBUM_IMAGE>00000037364.jpg</DB_ALBUM_IMAGE><DB_ALBUM_NAME>Boyfriend</DB_ALBUM_NAME>
              <DB_ALBUM_TYPE>Single</DB_ALBUM_TYPE><DB_DALET_ARTIST_NAME>DOVE CAMERON</DB_DALET_ARTIST_NAME>
              <DB_DALET_ITEM_CODE>CD4161</DB_DALET_ITEM_CODE><DB_DALET_TITLE_NAME>BOYFRIEND</DB_DALET_TITLE_NAME>
              <DB_FK_SITE_ID>2</DB_FK_SITE_ID><DB_IS_MUSIC>1</DB_IS_MUSIC><DB_LEAD_ARTIST_ID>26303</DB_LEAD_ARTIST_ID>
              <DB_LEAD_ARTIST_NAME>Dove Cameron</DB_LEAD_ARTIST_NAME><DB_RADIO_IMAGE>cidadefm.jpg</DB_RADIO_IMAGE>
              <DB_RADIO_NAME>Cidade</DB_RADIO_NAME><DB_SONG_ID>120126</DB_SONG_ID><DB_SONG_LYRIC>60981</DB_SONG_LYRIC>
              <DB_SONG_NAME>Boyfriend</DB_SONG_NAME></Table><AnimadorInfo><TITLE>Cidade</TITLE>
              <START_TIME_UTC>2022-11-15T22:00:00+00:00</START_TIME_UTC><END_TIME_UTC>2022-11-16T06:59:59+00:00
              </END_TIME_UTC><SHOW_NAME>Cidade</SHOW_NAME><SHOW_HOURS>22h às 07h</SHOW_HOURS><SHOW_PANEL>0</SHOW_PANEL>
              </AnimadorInfo></RadioInfo>';StreamUrl='';
        */
        idx4 = ml.index_of("<DB_DALET_TITLE_NAME>");
        idx5 = ml.index_of("</DB_DALET_TITLE_NAME>");
        idx6 = ml.index_of("<DB_LEAD_ARTIST_NAME>");
        idx7 = ml.index_of("</DB_LEAD_ARTIST_NAME>");
        if (idx4 == -1 || idx5 == -1) return;
        titleStart = idx4 + 21; // <DB_DALET_TITLE_NAME>
        titleLen = idx5 - titleStart;

        if (idx6 != -1 && idx7 != -1) {
            artistStart = idx6 + 21; // <DB_LEAD_ARTIST_NAME>
            artistLen = idx7 - artistStart;
        }
        if (titleLen) title.assign(ml.get() + titleStart, titleLen);
        if (artistLen) artist.assign(ml.get() + artistStart, artistLen);

        if (title.valid() && artist.valid()) {
            streamTitle.assign(title.get());
            streamTitle.append(" - ");
            streamTitle.append(artist.get());
        } else if (title.valid()) {
            streamTitle.assign(title.get());
        } else if (artist.valid()) {
            streamTitle.assign(artist.get());
        }
    }

    else if (ml.starts_with("StreamTitle='';")) {
        streamTitle = "";
    }

    else if (ml.index_of("StreamTitle='") == 0) {
        int start = 13;
        int end = ml.index_of("';", start);
        if (end < 0) end = ml.index_of("'", start); // fallback — when the station is transmitting incorrectly
        if (end > start) {
            int len = end - start;
            streamTitle.assign(ml.get() + start, len);
        }
    }

    else if (ml.starts_with("Grouping:")) {
        streamTitle.assign(ml.get() + 9);
    }

    else if (ml.starts_with("#EXTINF")) {
        // extraxt StreamTitle from m3u #EXTINF line to icy-format
        // orig: #EXTINF:10,title="text="TitleName",artist="ArtistName"
        // conv: StreamTitle=TitleName - ArtistName
        // orig: #EXTINF:10,title="text=\"Spot Block End\" amgTrackId=\"9876543\"",artist=" ",url="length=\"00:00:00\""
        // conv: StreamTitle=text=\"Spot Block End\" amgTrackId=\"9876543\" -

        idx1 = ml.index_of("title=\"");
        idx2 = ml.index_of("artist=\"");
        if (idx1 > 0) {
            int titleStart = idx1 + 7;
            int idx3 = ml.index_of("\"", titleStart);
            if (idx3 > titleStart) {
                int titleLength = idx3 - titleStart;
                title.assign(ml.get() + titleStart, titleLength);
                if (title.starts_with("text=\\")) { // #EXTINF:10,title="text=\"Spot Block End\"",artist=" ",
                    titleStart += 7;
                    idx3 = ml.index_of("\\", titleStart);
                    if (idx3 > titleStart) {
                        int titleLength = idx3 - titleStart;
                        title.assign(ml.get() + titleStart, titleLength);
                    }
                }
            }
        }
        if (idx2 > 0) {
            int artistStart = idx2 + 8;
            int idx3 = ml.index_of("\"", artistStart);
            if (idx3 > artistStart) {
                int artistLength = idx3 - artistStart;
                artist.assign(ml.get() + artistStart, artistLength);
                if (strcmp(artist.get(), " ") == 0) artist.reset();
            }
        }
        if (title.valid() && artist.valid()) {
            streamTitle.assign(title.get());
            streamTitle.append(" - ");
            streamTitle.append(artist.get());
        } else if (title.valid()) {
            streamTitle.assign(title.get());
        } else if (artist.valid()) {
            streamTitle.assign(artist.get());
        }
    } else {
        ;
    }

    if (ml.index_of("StreamUrl=", 0) > 0) {
        idx1 = ml.index_of("StreamUrl=", 0);
        idx2 = ml.index_of(";", idx1);
        if (idx1 >= 0 && idx2 > idx1) { // StreamURL found
            uint16_t len = idx2 - idx1;
            sUrl.assign(ml.get() + idx1, len);
            if (!sUrl.equals(m_streamURL.c_get())) {
                info(*this, Audio::evt_info, "Stream URL: {}", sUrl.c_get()); // e.g. StreamUrl='http://myUrl.com'
                m_streamURL = sUrl;
            }
        }
    }

    if (ml.index_of("adw_ad=", 0) > 0) {
        idx1 = ml.index_of("adw_ad=", 0);
        if (idx1 >= 0) { // Advertisement found
            idx1 = ml.index_of("durationMilliseconds=", 0);
            idx2 = ml.index_of(";", idx1);
            if (idx1 >= 0 && idx2 > idx1) {
                uint16_t     len = idx2 - idx1;
                ps_ptr<char> sAdv;
                sAdv.assign(ml.get() + idx1, len + 1);
                // info(*this, Audio::evt_info, "Adveritsement: {}", sAdv.get());
                uint8_t pos = 21;                                                              // remove "StreamTitle="
                if (sAdv[pos] == '\'') pos++;                                                  // remove leading  \'
                if (sAdv[strlen(sAdv.get()) - 1] == '\'') sAdv[strlen(sAdv.get()) - 1] = '\0'; // remove trailing \'
                info(*this, Audio::evt_info, "Advertisement: {}", sAdv.get() + pos);
            }
        }
        return;
    }
    if (!streamTitle.valid()) return;

    if (!m_streamTitle.equals(streamTitle)) {
        m_streamTitle.clone_from(streamTitle);
    } else {
        return; // is equal
    }

    if (m_streamTitle.starts_with("{\"")) { // maybe a json string
        // "{\"status\":0,\"error\":{\"info\":\"\\u042d\\u0442\\u043e \\u0440\\u0435\\u043a\\u043b\\u0430\\u043c\\u0430 \\u0438\\u043b\\u0438
        // \\u0434\\u0436\\u0438\\u043d\\u0433\\u043b\",\"code\":201},\"result\":\"\\u042d\\u0442\\u043e \\u0440\\u0435\\u043a\\u043b\\u0430\\u043c\\u0430 \\u0438\\u043b\\u0438
        // \\u0434\\u0436\\u0438\\u043d\\u0433\\u043b\"}\n0";
        ps_ptr<char> jsonIn;
        jsonIn.clone_from(m_streamTitle);
        jsonIn.truncate_at('\n'); // can be '{"status":1,"message":"Ok","result":"Ok","errorCode":0}\n0'
        if (!jsonIn.isJson()) return;
        int idx = jsonIn.index_of_icase("\"result\"");
        if (idx < 0) return;
        jsonIn.remove_before(idx + 10); // remove "result":
        jsonIn.truncate_at('"');        // remove after '"'    Ok","result":"Ok","errorCode":0} --> OK
        // AUDIO_LOG_INFO("jsonIn: {}", jsonIn.c_get());
        m_streamTitle.unicodeToUTF8(jsonIn.c_get());
    }

    info(*this, Audio::evt_streamtitle, "{}", m_streamTitle.c_get());
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::showCodecParams() {

    info(*this, Audio::evt_info, "Channels: {}", getChannels());
    info(*this, Audio::evt_info, "SampleRate (Hz): {}", getSampleRate());
    info(*this, Audio::evt_info, "BitsPerSample: {}", getBitsPerSample());

    if (m_codec == CODEC_AAC) {
        info(*this, Audio::evt_info, "{}", m_decoder->arg2()); // AAC Format
        uint8_t answ = m_decoder->val2();                      // SBR
        if (answ > 0 && answ < 4) {
            const char sbr[4][50] = {"without SBR", "upsampled SBR", "downsampled SBR", "no SBR used, but file is upsampled by a factor 2"};
            info(*this, Audio::evt_info, "Spectral band replication: {}", sbr[answ]);
        }
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::findNextSync(uint8_t* data, size_t len) {
    // Mp3 and aac audio data are divided into frames. At the beginning of each frame there is a sync word.
    // The sync word is 0xFFF. This is followed by information about the structure of the frame.
    // Wav files have no frames
    // Return: 0 the synchronous word was found at position 0
    //         > 0 is the offset to the next sync word
    //         -1 the sync word was not found within the block with the length len

    m_fnsy.nextSync = 0;
    // R711: 缓冲露底退避计数（函数作用域，露底/恢复两处都要访问）。
    static uint8_t r711DryStep = 0;
    if (InBuff.bufferFilled() == 0) {
        if (r165Active) r165Under++;   // R165：起播 5 秒窗口内的缓冲露底次数
        // R720 D层探针：InBuff 露底（解码器无数据可读=断流源头）。带 uptime + 连续露底
        // 次数，与 A/B/C 层时间戳对齐定位卡碟。异常路径本身低频，1 秒限频防刷屏。
        {
            static uint32_t r720DryCnt = 0, r720DryLogMs = 0;
            const uint32_t r720Now = millis();
            if ((uint32_t)(r720Now - r720DryLogMs) >= 1000) {
                r720DryLogMs = r720Now;
                AUDIO_LOG_WARN("R720DRY up={}ms dry={} lv=0", (int)r720Now, (int)r720DryCnt);
            }
            r720DryCnt++;
        }
        // R711: 缓冲露底原来是死等 1000ms（这一秒无数据解码=静音一秒）。
        // 改分级退避：10/20/40/60/80/100ms 逐次拉长、封顶 100ms——空窗短
        // 时快速重试尽快续声，真断流时不忙等烧 CPU；最多只等 100ms 而非 1s。
        static const uint16_t r711DryDelays[] = {10, 20, 40, 60, 80, 100, 100};
        const uint8_t di = r711DryStep < 6 ? r711DryStep : 6;
        vTaskDelay(pdMS_TO_TICKS(r711DryDelays[di]));
        if (r711DryStep < 6) r711DryStep++;
        return -1;
    }
    r711DryStep = 0;   // 缓冲恢复有数据，退避计数清零（下次露底从 10ms 起）
    if (m_codec == CODEC_WAV) {
        m_f_playing = true;
        m_fnsy.nextSync = 0;
    }
    if (m_codec == CODEC_MP3) {
        m_fnsy.nextSync = m_decoder->findSyncWord(data, (int32_t)len);
        if (m_fnsy.nextSync == -1) return len; // syncword not found, search next block
        m_decoder->clear();
    }
    if (m_codec == CODEC_AAC) { m_fnsy.nextSync = m_decoder->findSyncWord(data, (int32_t)len); }
    if (m_codec == CODEC_M4A) {
        if (!m_M4A_chConfig) m_M4A_chConfig = 2; // guard
        if (!m_M4A_sampleRate) m_M4A_sampleRate = 44100;
        if (!m_M4A_objectType) m_M4A_objectType = 2;
        m_decoder->setRawBlockParams(m_M4A_chConfig, m_M4A_sampleRate, 0, m_M4A_objectType, 0);
        m_decoder->setAudioSpecificConfig(m_M4A_asc, m_M4A_ascLen);
        m_f_playing = true;
        m_fnsy.nextSync = 0;
    }
    if (m_codec == CODEC_FLAC) {
        m_fnsy.nextSync = m_decoder->findSyncWord(data, (int32_t)len);
        if (m_fnsy.nextSync == -1) return len; // OggS not found, search next block
    }
    if (m_codec == CODEC_OPUS) {
        m_fnsy.nextSync = m_decoder->findSyncWord(data, (int32_t)len);
        if (m_fnsy.nextSync == -1) return len; // OggS not found, search next block
    }
    if (m_codec == CODEC_VORBIS) {
        m_fnsy.nextSync = m_decoder->findSyncWord(data, len);
        if (m_fnsy.nextSync == -1) return len; // OggS not found, search next block
    }
    if (m_fnsy.nextSync == -1) {
        // R720 E层探针：AAC/TS 帧同步失败（帧损坏或解封装错位 → 可能"卡一下"）。
        // 此路对 AAC 常见(TS 填充数据)，1 秒限频只反映"是否在发生/频率"，不刷屏。
        {
            static uint32_t r720SyncLogMs = 0;
            const uint32_t r720Now = millis();
            if ((uint32_t)(r720Now - r720SyncLogMs) >= 1000) {
                r720SyncLogMs = r720Now;
                AUDIO_LOG_WARN("R720SYNC codec={} up={}ms", (int)m_codec, (int)r720Now);
            }
        }
        if (m_fnsy.swnf == 0)
            info(*this, Audio::evt_info, "syncword not found");
        else {
            m_fnsy.swnf++; // syncword not found counter, can be multimediadata
        }
    }
    if (m_fnsy.nextSync == 0) {
        if (m_fnsy.swnf) {
            info(*this, Audio::evt_info, "syncword not found {} times", m_fnsy.swnf);
            m_fnsy.swnf = 0;
        } else {
            info(*this, Audio::evt_info, "syncword found at pos 0");
            m_f_decode_ready = true;
        }
    }
    if (m_fnsy.nextSync > 0) { info(*this, Audio::evt_info, "syncword found at pos {}", m_fnsy.nextSync); }
    return m_fnsy.nextSync;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setDecoderItems() {
    setChannels(m_decoder->getChannels());
    setSampleRate(m_decoder->getSampleRate());
    setBitsPerSample(m_decoder->getBitsPerSample());

    if (m_decoder->arg1()) info(*this, Audio::evt_info, "{}", m_decoder->arg1());
    if (m_decoder->getAudioDataStart() > 0) { // only flac-ogg, native flac sets audioDataStart in readFlacHeader()
        m_audioDataStart = m_decoder->getAudioDataStart();
    }
    if (isFile() && m_audioDataSize > 0) {
        if (m_audioDataSize == m_audioFileSize) { m_audioDataSize = m_audioFileSize - m_audioDataStart; }
        info(*this, Audio::evt_info, "Audio-Length: {}", m_audioDataSize);
    }
    info(*this, Audio::evt_info, "Audio-Data-Start: {}", m_audioDataStart);

    if (getBitsPerSample() != 8 && getBitsPerSample() != 16 && getBitsPerSample() != 24 && getBitsPerSample() != 32) {
        AUDIO_LOG_ERROR("Bits per sample must be 8, 16, 24 or 32 found {}", getBitsPerSample());
        stopSong();
    }

    if (getChannels() != 1 && getChannels() != 2) {
        AUDIO_LOG_ERROR("Num of channels must be 1 or 2, found {}", getChannels());
        stopSong();
    }
    showCodecParams();

    // complete file items
    if (isFile() && !m_audio_file_duration) {
        if (m_lastGranulePosition && m_audioFileSize && m_i2s_items.sampleRate) {
            m_audio_file_duration = (uint32_t)(m_lastGranulePosition / m_i2s_items.sampleRate);
            m_total_samples_in_file = m_lastGranulePosition;
        }

        if (m_codec == CODEC_FLAC && m_decoder->getAudioFileDuration()) { // BITSTREAMINFO FLAC/OGG
            m_audio_file_duration = m_decoder->getAudioFileDuration();
        }
    }

    if (m_audio_file_duration) {
        if (!m_nominal_bitrate) m_nominal_bitrate = (m_audioDataSize * 8) / m_audio_file_duration;
        if (!m_total_samples_in_file) m_total_samples_in_file = m_audio_file_duration * m_i2s_items.sampleRate;
    }

    if (m_nominal_bitrate) info(*this, Audio::evt_bitrate, "{}", m_nominal_bitrate);
    if (m_audio_file_duration) info(*this, Audio::evt_info, "Duration (s): {}", m_audio_file_duration);
    if (m_total_samples_in_file) info(*this, Audio::evt_info, "Total samples in file: {}", m_total_samples_in_file);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::decodeError(int8_t res, uint8_t* data, int32_t bytesDecoded) {
    // for(int i = 0; i < 10; i++){printf("0x%02X ", data[i]);} printf("\n");
    if (res == -100) {
        stopSong();
        return bytesDecoded;
    } // serious error, e.g. decoder could not be initialized
    if (m_codec == CODEC_AAC && res == -21) { // mono <-> stereo change
        //  According to the specification, the channel configuration is transferred in the first ADTS header and no longer changes in the entire
        //  stream. Some streams send short mono blocks in a stereo stream. e.g. http://mp3.ffh.de/ffhchannels/soundtrack.aac
        //  This triggers error -21 because the faad2 decoder cannot switch automatically.
        // m_sbyt.channels = 0;
        if ((data[0] == 0xFF) || ((data[1] & 0xF0) == 0xF0)) {
            int channel_config = ((data[2] & 0x01) << 2) | ((data[3] & 0xC0) >> 6);
            if (channel_config != m_sbyt.channels) {
                m_sbyt.channels = channel_config;
                info(*this, Audio::evt_info, "AAC channel config changed to {}", m_sbyt.channels);
            }
        }
        m_decoder->reset();
        m_decoder->init(m_outbuffSize);
        return 0;
    }
    if (m_codec == CODEC_MP3) {
        if (res == MP3Decoder::MP3_NEED_RESTART) {
            // R377(b401): 库内部自动重连前保存进度，供 NetRadio 续播，避免归零从头播
            if (m_f_stream && m_audioCurrentTime > 2) {
                g_autoReconnectByte = getAudioFilePosition();
                g_autoReconnectSrc  = 1;
                g_autoReconnectMs   = millis();
            }
            info(*this, Audio::evt_info, "" ANSI_ESC_RED "Network error" ANSI_ESC_RESET "");
            // R647 审查修复（M3）：decodeError 在解码临界区内执行，原来这里同步
            // connecttohost()（含 DNS+TCP/TLS 握手，慢时 20s），把解码锁钉死在
            // 最长 20 秒——netRadioTask 的 stopSong() 1s 等锁超时被迫走「跳过
            // 清理」分支（停播丢失）。改为置延迟标志，由 performAudioTask 在
            // 释放解码锁之后消费重连（见 9306 行附近）。
            m_f_restartPending = true;
            return 0;
        }
    }
    m_f_playing = false;             // seek for new syncword
    if (bytesDecoded == 0) return 1; // skip one byte and seek for the next sync word
    return bytesDecoded;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::decodeContinue(int8_t res, uint8_t* data, int32_t bytesDecoded, int32_t* bytesLeft) {
    // if(m_codec == CODEC_MP3){   if(res == MAD_ERROR_CONTINUE)    return bytesDecoded;} // nothing to play, mybe eof
    if (m_codec == CODEC_AAC) {
        if (res == AACDecoder::AAC_ID3_HDR) {
            uint32_t size = ((data[6 + bytesDecoded] & 0x7F) << 21) | ((data[7 + bytesDecoded] & 0x7F) << 14) | ((data[8 + bytesDecoded] & 0x7F) << 7) | (data[9 + bytesDecoded] & 0x7F);
            size += 10; // skip payload
            return bytesDecoded + size;
            if (bytesDecoded > *bytesLeft) AUDIO_LOG_ERROR("AAC input data too small bytesDecoded {} > bytesLeft {}", bytesDecoded, *bytesLeft);
        }
    }

    if (m_codec == CODEC_FLAC) {
        if (res == FlacDecoder::FLAC_PARSE_OGG_DONE) return bytesDecoded;
        if (res == FlacDecoder::FLAC_DECODE_FRAMES_LOOP) return bytesDecoded;
    } // nothing to play
    if (m_codec == CODEC_OPUS) {
        if (res == OpusDecoder::OPUS_PARSE_OGG_DONE) return bytesDecoded;
        if (res == OpusDecoder::OPUS_END) return bytesDecoded;
    } // nothing to play
    if (m_codec == CODEC_VORBIS) {
        if (res == VorbisDecoder::VORBIS_PARSE_OGG_DONE) return bytesDecoded;
        if (res == VorbisDecoder::VORBIS_COMMENT_DONE) return bytesDecoded;
        if (res == VorbisDecoder::VORBIS_COMMENT_NEED_MORE) return bytesDecoded;
    } // nothing to play
    if (m_codec == CODEC_MP3) {
        if (res == MP3Decoder::MP3_NEXT_FRAME) return bytesDecoded;
    }
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::sendBytes(uint8_t* data, size_t len) {
    if (!m_f_running) return 0;   // guard
    if (!m_decoder) return 0;     // guard
    if (m_validSamples) return 0; // guard

    int                   res = 0;
    int                   bytesDecoded = 0;
    const char*           st = NULL;
    std::vector<uint32_t> vec;
    uint16_t              samples_out = 0;

    m_sbyt.bytesLeft = 0;
    m_sbyt.nextSync = 0;

    if (!m_f_playing) {
        if (!len) return 0;
        m_sbyt.channels = 2; // assume aac stereo
        m_sbyt.isPS = 0;
        m_sbyt.f_setDecodeParamsOnce = true;
        m_sbyt.nextSync = findNextSync(data, len);
        if (m_sbyt.nextSync < 0) return len; // no syncword found
        if (m_sbyt.nextSync == 0) { m_f_playing = true; }
        if (m_sbyt.nextSync > 0) return m_sbyt.nextSync;
    }
    // m_f_playing is true at this pos

    m_sbyt.bytesLeft = len;

    if (m_codec == CODEC_NONE && m_playlistFormat == FORMAT_M3U8) return 0; // can happen when the m3u8 playlist is loaded
    if (!m_f_decode_ready) return 0;                                        // find sync first

    //-----------------------------------------------------------------
    // R720 F层探针：单帧解码耗时（AAC vs MP3 同口径）。>15ms 的慢帧即时打印，
    // 定位"解码慢一拍→喂流断档→卡碟"。micros() 微秒精度(core 标配)，1 秒限频防刷屏。
    const uint32_t r720DecT0 = micros();
    res = m_decoder->decode(data, &m_sbyt.bytesLeft, m_outBuff.get());
    const int32_t r720DecUs = (int32_t)(micros() - r720DecT0);
    if (r720DecUs > 15000) {
        static uint32_t r720DecLogMs = 0;
        const uint32_t r720Now = millis();
        if ((uint32_t)(r720Now - r720DecLogMs) >= 1000) {
            r720DecLogMs = r720Now;
            AUDIO_LOG_WARN("R720DEC codec={} us={} up={}ms", (int)m_codec, (int)r720DecUs, (int)r720Now);
        }
    }
    bytesDecoded = len - m_sbyt.bytesLeft;
    //-----------------------------------------------------------------

    // res - possible values are:
    //          0: okay, no error
    //        >= 100: the decoder needs more data
    //        < 0: there has been an error
    //       -100: serious error, stop song

    if (res < 0) { return decodeError(res, data, bytesDecoded); }                        // Error, skip the frame...
    if (res > 99) { return decodeContinue(res, data, bytesDecoded, &m_sbyt.bytesLeft); } // decoder needs more data...

    if ((bytesDecoded == 0) && (m_codec != CODEC_VORBIS && m_codec != CODEC_FLAC)) { // unlikely framesize, exept VORBIS decodes lastSegmentTable
        info(*this, Audio::evt_info, "framesize is 0, start decoding again");
        m_f_playing = false; // seek for new syncword
        // we're here because there was a wrong sync word so skip one byte and seek for the next
        return 1;
    }
    // status: bytesDecoded > 0 and res >= 0

    switch (m_codec) {
        case CODEC_WAV: m_validSamples = m_decoder->getOutputSamples(); break;
        case CODEC_MP3: m_validSamples = m_decoder->getOutputSamples(); break;
        case CODEC_AAC:
            m_validSamples = m_decoder->getOutputSamples() / getChannels();
            if (!m_sbyt.isPS && m_decoder->val1()) { // only change 0 -> 1
                m_sbyt.isPS = 1;
                info(*this, Audio::evt_info, "Parametric Stereo");
            } else
                m_sbyt.isPS = m_decoder->val1();
            break;
        case CODEC_M4A: m_validSamples = m_decoder->getOutputSamples() / getChannels(); break;
        case CODEC_FLAC:
            m_validSamples = m_decoder->getOutputSamples();
            st = m_decoder->getStreamTitle();
            if (st) { info(*this, Audio::evt_streamtitle, "{}", st); }
            vec = m_decoder->getMetadataBlockPicture();
            if (vec.size() > 0) { // get blockpic data
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                // AUDIO_LOG_INFO("ogg metadata blockpicture found:");
                // for(int i = 0; i < vec.size(); i += 2) { AUDIO_LOG_INFO("segment {:02}, pos {:07}, len {:05}", i / 2, vec[i], vec[i + 1]); }
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                info(*this, Audio::evt_image, vec);
            }
            break;
        case CODEC_OPUS:
            m_validSamples = m_decoder->getOutputSamples();
            st = m_decoder->getStreamTitle();
            if (st) { info(*this, Audio::evt_streamtitle, st); }
            vec = m_decoder->getMetadataBlockPicture();
            if (vec.size() > 0) { // get blockpic data
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                // AUDIO_LOG_INFO("ogg metadata blockpicture found:");
                // for(int i = 0; i < vec.size(); i += 2) { AUDIO_LOG_INFO("segment {:02}, pos {:07}, len {:05}", i / 2, vec[i], vec[i + 1]); }
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                info(*this, Audio::evt_image, vec);
            }
            if (m_decoder->arg1()) {
                if (m_sbyt.opus_mode != m_decoder->arg1()) {
                    info(*this, Audio::evt_info, m_decoder->arg1());
                    m_sbyt.opus_mode = m_decoder->arg1();
                }
            }
            break;

        case CODEC_VORBIS:
            m_validSamples = m_decoder->getOutputSamples();
            st = m_decoder->getStreamTitle();
            if (st) { info(*this, Audio::evt_streamtitle, st); }
            vec = m_decoder->getMetadataBlockPicture();
            if (vec.size() > 0) { // get blockpic data
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                // AUDIO_LOG_INFO("ogg metadata blockpicture found:");
                // for(int i = 0; i < vec.size(); i += 2) { AUDIO_LOG_INFO("segment {:02}, pos {:07}, len {:05}", i / 2, vec[i], vec[i + 1]); }
                // AUDIO_LOG_INFO("---------------------------------------------------------------------------");
                info(*this, Audio::evt_image, vec);
            }
            break;
    }
    if (m_sbyt.f_setDecodeParamsOnce && m_validSamples) {
        m_sbyt.f_setDecodeParamsOnce = false;
        setDecoderItems();
    }
    samples_out = m_validSamples;

    if (m_validSamples) {
        calculateAudioTime(bytesDecoded, samples_out);
        m_caSa.resampled = false; // newly decoded frame
        cacheSamples();
    }
    if (SamplesBuff.bufferFilled()) { playChunk(); }
    return bytesDecoded;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::calculate_average_bitrate(uint64_t sum_bytes_in, uint64_t sum_samples) {

    if (sum_samples) m_cab.average_bitrate = sum_bytes_in * 8 * m_i2s_items.sampleRate / sum_samples;

    int32_t diff = m_cab.average_bitrate - m_cab.oldAvrBitrate;
    m_cab.oldAvrBitrate = m_cab.average_bitrate;
    if (abs(diff) < 100) m_cab.brCounter++;
    // if(m_cab.brCounter % 100 == 0) AUDIO_LOG_DEBUG("avr bitrate {}", m_cab.average_bitrate);
    if (m_cab.brCounter > 10) {
        if (!m_cab.valid) {
            m_cab.valid = true;
            if (m_nominal_bitrate == 0) {
                info(*this, Audio::evt_bitrate, "{}", m_cab.average_bitrate);
                if (isFile()) {
                    uint32_t duration = round(((float)m_audioDataSize * 8 / m_cab.average_bitrate));
                    uint32_t total_samples = duration * m_i2s_items.sampleRate;
                    info(*this, Audio::evt_info, "Duration (s): {}", round(((float)m_audioDataSize * 8 / m_cab.average_bitrate)));
                    info(*this, Audio::evt_info, "Total samples in file: {}", total_samples);
                }
            }
        }
        return m_cab.average_bitrate;
    }
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::calculateAudioTime(uint16_t bytes_decoder_in, uint16_t samples_decoder_out) {

    m_cat.sum_bytes_in += bytes_decoder_in;
    m_cat.sum_samples += samples_decoder_out;
    m_samples_since_start += samples_decoder_out;

    m_avr_bitrate = calculate_average_bitrate(m_cat.sum_bytes_in, m_cat.sum_samples);
    if (m_avr_bitrate && m_audioDataSize && isFile()) {
        m_avr_file_duration = round(((float)m_audioDataSize * 8 / m_avr_bitrate));
        m_avr_samples_in_file = m_avr_file_duration * m_i2s_items.sampleRate;
    }
    m_audioCurrentTime = m_samples_since_start / m_i2s_items.sampleRate;

    if (m_f_haveNewFilePos) {
        m_f_haveNewFilePos = 0;
        if (getBitRate() && isFile()) {
            m_cat.syltIdx = 0;
            if (m_syltLines.size()) {
                while (m_cat.syltIdx < m_syltLines.size()) {
                    if (m_audioCurrentTime * 1000 < m_syltTimeStamp[m_cat.syltIdx]) break;
                    m_cat.syltIdx++;
                }
                if (m_cat.syltIdx) m_cat.syltIdx--;
            }
        }
    }

    if (m_syltLines.size()) {
        //  AUDIO_LOG_INFO("{}", audioCurrentTime * 1000); // ms
        if (m_cat.syltIdx >= m_syltLines.size()) return;
        if (m_audioCurrentTime * 1000 > m_syltTimeStamp[m_cat.syltIdx]) {
            info(*this, Audio::evt_lyrics, "{}", m_syltLines[m_cat.syltIdx].c_get());
            m_cat.syltIdx++;
        }
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::i2s_config() {
    esp_err_t result = ESP_OK;
    // -------- I2S configuration -------------------------------------------------------------------------------------------
    memset(&m_i2s_chan_cfg, 0, sizeof(i2s_chan_config_t));
#if (ESP_IDF_VERSION_MAJOR < 6)
    m_i2s_chan_cfg.id = (i2s_port_t)m_i2s_items.i2s_num; // I2S_NUM_AUTO, I2S_NUM_0, I2S_NUM_1
#else
    m_i2s_chan_cfg.id = m_i2s_items.i2s_num; // I2S_NUM_AUTO, I2S_NUM_0, I2S_NUM_1
#endif
    m_i2s_chan_cfg.role = I2S_ROLE_MASTER;                 // I2S controller master role, bclk and lrc signal will be set to output
    m_i2s_chan_cfg.dma_desc_num = settings.DMA_DESC_NUM;   // number of DMA buffer
    m_i2s_chan_cfg.dma_frame_num = settings.DMA_FRAME_NUM; // I2S frame number in one DMA buffer.
    m_i2s_chan_cfg.auto_clear = true;                      // i2s will always send zero automatically if no data to send
    m_i2s_chan_cfg.allow_pd = false;
    m_i2s_chan_cfg.intr_priority = 2;
    result = i2s_new_channel(&m_i2s_chan_cfg, &m_i2s_tx_handle, NULL);
    if (result != ESP_OK) { // ESP_ERR_INVALID_ARG?
        AUDIO_LOG_ERROR("I2S channel: invalid argument");
        return false;
    }

    memset(&m_i2s_std_cfg, 0, sizeof(i2s_std_config_t));
    m_i2s_std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO); // Set to enable bit shift in Philips mode
    m_i2s_std_cfg.gpio_cfg.bclk = I2S_GPIO_UNUSED;                                                                // BCLK, Assignment in setPinout()
    m_i2s_std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;                                                                 // not used
    m_i2s_std_cfg.gpio_cfg.dout = I2S_GPIO_UNUSED;                                                                // DOUT, Assignment in setPinout()
    m_i2s_std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;                                                                // MCLK, Assignment in setPinout()
    m_i2s_std_cfg.gpio_cfg.ws = I2S_GPIO_UNUSED;                                                                  // LRC,  Assignment in setPinout()
    m_i2s_std_cfg.gpio_cfg.invert_flags.mclk_inv = false;
    m_i2s_std_cfg.gpio_cfg.invert_flags.bclk_inv = false;
    m_i2s_std_cfg.gpio_cfg.invert_flags.ws_inv = false;
    m_i2s_std_cfg.clk_cfg.sample_rate_hz = m_i2s_items.sampleRate;
    m_i2s_std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
    m_i2s_std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    result = i2s_channel_init_std_mode(m_i2s_tx_handle, &m_i2s_std_cfg);
    if (result != ESP_OK) {
        if (result == ESP_ERR_INVALID_ARG) AUDIO_LOG_ERROR("invalid i2s configuration or i2s not standard mode");
        if (result == ESP_ERR_INVALID_STATE) AUDIO_LOG_ERROR("This i2s channel is not initialized or not stopped");
        return false;
    }
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setPinout(uint8_t BCLK, uint8_t LRC, uint8_t DOUT, int8_t MCLK) {

    i2s_std_gpio_config_t gpio_cfg = {};
    bool                  result = i2s_config();
    uint32_t              vu_delay_frames = 0;

    i2s_event_callbacks_t cbs = {};
    cbs.on_sent = i2s_tx_sent_callback;
    // R530（第二轮复审中危3）：i2s_config() 失败时 m_i2s_tx_handle 可能为 NULL，
    // 原代码不检查 result 就对可能为空的 handle 调 ESP_ERROR_CHECK；官方文档明确
    // ESP_ERROR_CHECK 在错误码非 ESP_OK 时 terminate the program（等同整机重启）。
    // 本应走 exit 优雅返回 false 让 ensureI2S 降级。先判失败再注册回调。
    // cbErr 在下面 goto 之前声明，避免 goto 跨过带初始化的变量。
    esp_err_t cbErr = ESP_OK;
    if (!result) {
        AUDIO_LOG_ERROR("I2S config failed, abort setPinout gracefully");
        goto exit;
    }
    cbErr = i2s_channel_register_event_callback(m_i2s_tx_handle, &cbs, this);
    if (cbErr != ESP_OK) {
        AUDIO_LOG_ERROR("I2S register callback failed: 0x%x", cbErr);
        result = false;
        goto exit;
    }

    gpio_cfg.bclk = (gpio_num_t)BCLK;
    gpio_cfg.din = (gpio_num_t)I2S_GPIO_UNUSED;
    gpio_cfg.dout = (gpio_num_t)DOUT;
    gpio_cfg.mclk = (gpio_num_t)MCLK;
    gpio_cfg.ws = (gpio_num_t)LRC;

#if (ESP_ARDUINO_VERSION_MAJOR < 3)
    AUDIO_LOG_ERROR("Arduino Version must be 3.0.0 or higher!");
    result = false;
    goto exit;
#endif

    m_f_psramFound = psramInit();
    if (!m_f_psramFound) {
        AUDIO_LOG_ERROR("PSRAM not found");
        result = false;
        goto exit;
    }
    m_work_words = settings.DMA_FRAME_NUM * 2;
    SamplesBuff.setBufsize(128 * settings.DMA_FRAME_NUM); // must be a multiple of DMA_FRAME_NUM
    if (SamplesBuff.init() == 0) {
        AUDIO_LOG_ERROR("RingBuffer allocation failed");
        result = false;
        goto exit;
    }

    m_outBuff.alloc_array(m_outbuffSize, "m_outBuff");
    m_resamplesBuff.alloc_array(m_resamplesBuffSize, "m_resamplesBuff");
    m_i2sWorkBuff.alloc_array(m_work_words, "i2sWorkBuff");
    m_metadataBuff.alloc(4096 + 1, "m_metadataBuff");   // max 4096 + 1 for null terminator, just to make library code 'safe'
    m_httpRespHdrBuff.alloc(4096, "m_httpRespHdrBuff"); // enough space to store http response header

    if (!m_outBuff.valid() || !m_resamplesBuff.valid() || !m_i2sWorkBuff.valid() || !m_metadataBuff.valid() || !m_httpRespHdrBuff.valid()) {
        result = false;
        goto exit;
    }

    I2Sstop();
    if (i2s_channel_reconfig_std_gpio(m_i2s_tx_handle, &gpio_cfg) != ESP_OK) {
        result = false;
        goto exit;
    }
    I2Sstart();

exit:

    calculateVolumeLimits(); // first init, vol = 21, vol_steps = 21
    startAudioTask();

    m_f_I2S_init = result;
    return m_f_I2S_init;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getFileSize() { // returns the size of webfile or local file
    if (!m_audiofile) {
        if (m_audioFileSize > 0) { return m_audioFileSize; }
        return 0;
    }
    return m_audiofile.size();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getAudioFileDuration() {
    if (m_audio_file_duration) return m_audio_file_duration;
    if (m_avr_file_duration) return m_avr_file_duration;
    return 0;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getAudioCurrentTime() { // return current time in seconds
    return m_audioCurrentTime;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getAudioFilePosition() {
    if (!m_f_stream) return 0;
    if ((m_dataMode != AUDIO_LOCALFILE) && (m_streamType != ST_WEBFILE)) {
        AUDIO_LOG_WARN("audio is not a file");
        return 0;
    }
    return m_audioFilePosition - inBufferFilled();
}

// R409(b409): 断流看护每秒读，走非阻塞缓冲水位，避免主循环等解码锁。
uint32_t Audio::getAudioFilePositionNonBlocking() {
    if (!m_f_stream) return 0;
    if ((m_dataMode != AUDIO_LOCALFILE) && (m_streamType != ST_WEBFILE)) return 0;
    return m_audioFilePosition - inBufferFilledNonBlocking();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setAudioFilePosition(uint32_t pos) {
    if (!m_f_stream) return false; // stream ready?
    if (!isFile()) {
        AUDIO_LOG_WARN("audio is not a file");
        return false;
    }
    if ((m_streamType == ST_WEBFILE) && (!m_f_acceptRanges)) {
        AUDIO_LOG_WARN("server does not accept ranges");
        return false;
    }
    if (pos > m_audioDataStart + m_audioDataSize) {
        AUDIO_LOG_WARN("given position is too large");
        return false;
    }
    if (!getBitRate()) {
        AUDIO_LOG_WARN("bitrate is unknown");
        return false;
    }

    if (pos < m_audioDataStart) {
        AUDIO_LOG_WARN("set audiodatastart at {}", m_audioDataStart);
        m_resumeFilePos = m_audioDataStart;
    }
    m_resumeFilePos = pos;

    /*   m_total_samples_in_file            m_samples_since_start
         -----------------------  =  ----------------------------------
            m_audioDataSize          m_resumeFilePos - m_audioDataStart                                                  */

    m_samples_since_start = (float)get_total_samples_in_file() * ((float)(m_resumeFilePos - m_audioDataStart) / m_audioDataSize);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setAudioPlayTime(uint16_t sec) {
    // e.g. setAudioPlayTime(300) sets the pointer at pos 5 min
    if ((m_dataMode != AUDIO_LOCALFILE) && (m_streamType != ST_WEBFILE)) return false; // guard
    if (!getBitRate()) return false;                                                   // guard
    if (!m_f_running) return false;                                                    // guard

    if (sec > getAudioFileDuration()) {
        AUDIO_LOG_WARN("setAudioPlayTime: {}s >= audioFileDuration: {}s -> stopSong", sec, getAudioFileDuration());
        stopSong();
        return false;
    }
    uint32_t filepos = m_audioDataStart + (getBitRate() * sec / 8);
    m_resumeFilePos = filepos;
    m_samples_since_start = (float)get_total_samples_in_file() * ((float)(m_resumeFilePos - m_audioDataStart) / m_audioDataSize);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setTimeOffset(int sec) { // fast forward or rewind the current position in seconds
    // info(*this, Audio::evt_info, "time offset {} sec", sec);
    if ((m_dataMode != AUDIO_LOCALFILE) && (m_streamType != ST_WEBFILE)) {
        AUDIO_LOG_WARN("{}", "not a file");
        return false;
    } // guard
    if (!getBitRate()) return false; // guard
    if (!m_f_running) return false;  // guard

    // R647 审查修复（M4）：setTimeOffset 被 UI/网络任务跨任务调用，原来与
    // audioTask 无锁并发写 m_resumeFilePos/m_samples_since_start/m_f_seekPending
    // （多字段非原子，进度条跳变/竞态跳转）。统一走 mutex_audioTask（锁序恒为
    // audio→decoding，与既有 pauseResume 同序无反向持锁）；忙时放弃本次跳转。
    if (xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ) != pdTRUE) {
        AUDIO_LOG_WARN("setTimeOffset: audio mutex busy, skipped");
        return false;
    }

    int32_t newTime = getAudioCurrentTime() + sec;
    if (newTime < 0) newTime = 0;
    if (newTime > getAudioFileDuration()) {
        stopSong();
        xSemaphoreGive(mutex_audioTask);
        return true;
    }

    uint32_t oneSec = getBitRate() / 8; // bytes decoded in one sec
    int32_t  offset = oneSec * sec;     // bytes to be wind/rewind
    int32_t  pos = m_audioFilePosition - inBufferFilled();
    pos += offset;
    // Rewinding by more seconds than have already elapsed (e.g. seeking backwards near the start
    // of the track) can push pos below m_audioDataStart. Without this clamp, m_resumeFilePos ends
    // up smaller than m_audioDataStart, and (m_resumeFilePos - m_audioDataStart) below underflows
    // (int32_t - uint32_t promotes to unsigned) to a huge value that corrupts m_samples_since_start and,
    // downstream, the reported playback position/duration. setAudioFilePosition() already guards
    // against this same case; setTimeOffset() needs the same floor.
    if (pos < (int32_t)m_audioDataStart) pos = m_audioDataStart;
    m_resumeFilePos = pos;
    m_samples_since_start = (float)get_total_samples_in_file() * ((float)(m_resumeFilePos - m_audioDataStart) / m_audioDataSize);
    // R490: 播放中(m_f_stream=true)旧的跳转消费点只在 !m_f_stream 分支里，
    // 于是这里以前只改了 m_resumeFilePos/进度基准——时间立刻变、音频字节位置
    // 没动，产生「假跳转」。置 pending，让 processWebFile/processLocalFile 在
    // 下一次取流前真正执行 Range seek + InBuff.reset() + 解码器清 + stsz 对齐。
    // 非播放中(m_f_stream=false)沿用旧路径，首次起播仍由 applyResumeAfterHeader 消费。
    if (m_f_stream) m_f_seekPending = true;
    xSemaphoreGive(mutex_audioTask);
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setVolumeSteps(uint8_t steps) {
    // clamp new steps
    uint8_t new_steps = max(steps, (uint8_t)21);
    uint8_t old_steps = m_audio_items.volume_steps;

    if (new_steps == old_steps) return;

    // ratio OLD → NEW
    float corr = (float)new_steps / (float)old_steps;

    // scale target volume
    float new_volume = (float)m_audio_items.volume * corr;

    // also scale the current volume (very important!)
    m_audio_items.cur_volume *= corr;

    // take over + clamp
    m_audio_items.volume_steps = new_steps;

    m_audio_items.volume = (uint8_t)lroundf(new_volume);
    if (m_audio_items.volume > new_steps) m_audio_items.volume = new_steps;

    if (m_audio_items.cur_volume > (float)new_steps) m_audio_items.cur_volume = (float)new_steps;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint8_t Audio::getVolumeSteps() {
    return m_audio_items.volume_steps;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setMute(bool mute) {
    // R647 审查修复（M4）：跨任务（menu/netRadio）写 m_f_mute/m_audio_items.mute
    // 与 audioTask 的 gain_ramp 并发，原来无锁。统一走 mutex_audioTask；
    // 1s 等待几乎必成（performAudioTask 持锁窗口只有解码一轮，M3 后已无长
    // 网络操作），等不到则放弃本次并记日志。
    if (xSemaphoreTake(mutex_audioTask, 1 * configTICK_RATE_HZ) != pdTRUE) {
        AUDIO_LOG_WARN("setMute: audio mutex busy, skipped");
        return;
    }
    m_f_mute = mute;
    m_audio_items.mute = mute;
    xSemaphoreGive(mutex_audioTask);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::getMute() {
    return m_f_mute;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::audioFileRead() {
    int res = -1;
    if (m_dataMode == AUDIO_LOCALFILE) {
        res = m_audiofile.read();
        if (res >= 0) m_audioFilePosition++;
    } else {
        res = m_client->read();
        if (res >= 0) m_audioFilePosition++;
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::audioFileRead(uint16_t timeout_ms) {
    int32_t  res = -1;
    // R533（第二轮复审低危）：原 timeout=millis()+timeout_ms 后用 timeout<millis()
    // 绝对比较，millis 约 49.7 天回绕时会立即误判超时。改差值比较（无符号减法天然防回绕）。
    uint32_t startMs = millis();

    while (true) {
        res = audioFileRead();
        if (res >= 0) break;
        if ((uint32_t)(millis() - startMs) >= timeout_ms) {
            AUDIO_LOG_ERROR("timeout");
            return -1;
        }
        vTaskDelay(10);
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::audioFileRead(uint8_t* buff, size_t len) {
    if (buff && len == 0) return 0; // nothing to do
    int32_t  readed_bytes = 0;
    uint32_t offset = 0;
    int      res = -1;

    // read len
    if (m_dataMode == AUDIO_LOCALFILE) {
        readed_bytes = m_audiofile.read(buff + offset, len);
        if (readed_bytes >= 0) {
            m_audioFilePosition += readed_bytes;
            len -= readed_bytes;
            offset += readed_bytes;
            res = offset;
        }
    } else {
        readed_bytes = m_client->read(buff + offset, len);
        if (readed_bytes > 0) {
            m_audioFilePosition += readed_bytes;
            len -= readed_bytes;
            offset += readed_bytes;
            res = offset;
        }
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::audioFileRead(uint8_t* buff, size_t len, uint16_t timeout_ms) {

    // R533（第二轮复审低危）：同上的 millis 回绕修正。
    uint32_t startMs = millis();
    int32_t  bytes_has_read = 0;
    uint8_t  cnt = 0;
    while (bytes_has_read < len) {
        int32_t res = audioFileRead(buff + bytes_has_read, len - bytes_has_read);
        if (res <= 0) { vTaskDelay(10); }
        if (res > 0) { bytes_has_read += res; }
        if ((uint32_t)(millis() - startMs) >= timeout_ms) {
            AUDIO_LOG_ERROR("timeout, len: {} != bytes_has_read: {}", len, bytes_has_read);
            return -1;
        }
        AUDIO_LOG_DEBUG("buffFillValue {}, res {}, bytes_has_read {}", len, res, bytes_has_read);
    }
    AUDIO_LOG_DEBUG("len: {} != bytes_has_read: {}", len, bytes_has_read);
    return bytes_has_read;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// R172：把当前有界响应的剩余少量数据读掉，HTTP/1.1 才能安全发送下一个 Range。
// 开放式的整文件响应可能还剩数 MB，这里拒绝 draining，由 httpRange() 回退重连。
bool Audio::drainRangeResponse() {
    if (m_rangeResponseEnd == UINT32_MAX) return false;
    if (m_audioFilePosition > m_rangeResponseEnd + 1) return false;
    uint32_t remaining = m_rangeResponseEnd + 1 - m_audioFilePosition;
    if (!remaining) return true;
    // R626（2026-12-13，阿龙硬规矩：M4A 和连接无关、不许动连接代码）：
    // progressive m4a 头部/续段解析会多次前向 seek，每次 seek 落在本条 Range 响应
    // 末尾之前，remaining 常达数 MB。R172 的 65536 上限会让 drain 一律失败 →
    // httpRange 走 delete 旧 LaneStream + new 官方 NetworkClientSecure；反复重建
    // mbedTLS 上下文写坏内部堆，崩在 multi_heap_internal_lock + PC=0（坚果云
    // gdg.m4a：首段 R611 单连接，3 秒后 R596 又新建一条，随即崩）。
    // m4a 会话放宽该上限：把旧响应剩余读到末尾，连接干净后原地复用，不再 delete/new。
    // 门控：drainRangeResponse 只被 m_f_m4aRangeSession 的 httpRange 调用，WAV/mp3/
    // 电台/播客该位恒 false、根本不进本函数，零影响。断连检查是兜底，读不完仍
    // return false 回退 delete+new，不会排队死等。连接代码一行未动。
    // R627（2026-12-13，阿龙授权按「放宽 drain 超时」修 R626 未根治的 M4A 续段崩溃）：
    // 12-13 b593 实测铁证（captures/log-heap-verify-20261213_1730）：R626 放开了 65536
    // 上限让 drain 敢读 5MB，但下方固定 15s 超时——m4a 续段 remaining 达 5137071B，
    // 15s 只读掉约 2.5MB（实测 drain timeout left 2658991）→ return false → 回退
    // delete+new 重建官方 TLS → 反复重建写坏内部堆 → 崩在 PC=0（核1 Panic）。
    // 修法：m4a 会话 drain 超时 15s→60s（按实测约 170KB/s，5MB 需约 30s，留一倍余量），
    // 让它读完成功复用连接、不再 delete+new；非 m4a 仍 15s 不变。只改这一个超时值。
    if (remaining > 65536) {
        if (!m_f_m4aRangeSession) return false;
        AUDIO_LOG_WARN("m4a drain large remaining {} (R626 reuse)", (unsigned long)remaining);
    }

    const uint32_t drainTimeoutMs = m_f_m4aRangeSession ? 60000 : 15000;  // R627: m4a 60s, 其它 15s
    uint8_t  scratch[512];
    uint32_t started = millis();
    const uint32_t total = remaining;
    while (remaining) {
        int32_t n = audioFileRead(scratch, min((size_t)remaining, sizeof(scratch)));
        if (n > 0) {
            remaining -= n;
        } else {
            if (!m_client->connected()) return false;
            vTaskDelay(1);
        }
        if (millis() - started > drainTimeoutMs) {
            AUDIO_LOG_WARN("range drain timeout left {} (limit {} ms)", (unsigned long)remaining,
                           (unsigned long)drainTimeoutMs);
            return false;
        }
    }
    AUDIO_LOG_WARN("range drained {} bytes in {} ms", (unsigned long)total,
                   (unsigned long)(millis() - started));
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::audioFileSeek(uint32_t position, size_t len) {
    int32_t res = -1;

    if (m_dataMode == AUDIO_LOCALFILE) {
        uint32_t actualPos = m_audiofile.position(); // starts with 1
        if (actualPos != m_audioFilePosition) {
            AUDIO_LOG_DEBUG("actualPos != m_audioFilePosition {} != {}", actualPos, m_audioFilePosition);
            m_audioFilePosition = actualPos;
        }
        if (!m_audiofile) return -1;
        if (position > m_audiofile.size()) {
            AUDIO_LOG_WARN("position larger than size {} > {}", position, m_audiofile.size());
            position = m_audiofile.size();
        }
        bool r = m_audiofile.seek(position);
        m_audioFilePosition = m_audiofile.position();
        if (r == false) {
            AUDIO_LOG_ERROR("something went wrong");
            return -1;
        } else {
            return position;
        }
    } else {
        if (m_f_acceptRanges) {
            bool r;
            if (len == 0) len = UINT32_MAX;
            r = httpRange(position, len);
            if (r == false) {
                AUDIO_LOG_ERROR("http range request was not successful at {}", position);
                return -1;
            }
            r = parseHttpRangeHeader(position);
            if (r == false) {
                AUDIO_LOG_ERROR("http range response was not successful at {}", position);
                m_client->stop();
                stopSong();
                return -1;
            }
            m_audioFilePosition = position;
            m_f_allDataReceived = false;
            m_pwf.ctime = millis();
            return position;
        }
    }
    return res;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setSampleRate(uint32_t sampRate) {

    if (!sampRate) return false;
    if (sampRate < 16000) {
        AUDIO_LOG_WARN("Sample rate must not be smaller than 16kHz, found: {}", sampRate);
        // return false;
    }
    if (m_i2s_items.sampleRate != sampRate) {
        m_i2s_items.sampleRate = sampRate;
        reconfigI2S();
    }
    IIR_calculateCoefficients();
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getSampleRate() {
    return m_i2s_items.sampleRate;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setBitsPerSample(int bits) {
    if ((bits != 32) && (bits != 24) && (bits != 16) && (bits != 8)) return false;
    m_bitsPerSample = bits;
    return true;
}
uint8_t Audio::getBitsPerSample() {
    return m_bitsPerSample;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::setChannels(int ch) {
    m_channels = ch;
    return true;
}
uint8_t Audio::getChannels() {
    if (m_channels == 0) { // this should not happen! #209
        m_channels = 2;
    }
    return m_channels;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getBitRate() {
    if (m_nominal_bitrate) return m_nominal_bitrate;
    return m_avr_bitrate;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::get_total_samples_in_file() {
    if (!isFile()) return 0;
    if (m_total_samples_in_file) return m_total_samples_in_file;
    return m_avr_samples_in_file;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
uint64_t Audio::getLastGranulePosition(uint8_t codec) {
    if (codec != CODEC_OPUS && codec != CODEC_VORBIS && codec != CODEC_FLAC) return 0;
    if (m_audioFileSize == 0) { return 0; } // only files
    uint32_t     afp = m_audioFilePosition;
    uint64_t     granulePos = 0;
    ps_ptr<char> buff;
    buff.alloc(UINT16_MAX, "buff");

    int rangeStart = m_audioFileSize - UINT16_MAX - 1;
    audioFileSeek(rangeStart, UINT16_MAX);
    audioFileRead((uint8_t*)buff.get(), UINT16_MAX, 3000);

    int32_t pos = buff.last_special_index_of("OggS", UINT16_MAX);
    if (buff[pos + 5] & 0x04) { // is last page;
        for (int j = 0; j < 8; j++) { granulePos |= ((uint64_t)buff[pos + 6 + j] << (j * 8)); }
    }
    AUDIO_LOG_DEBUG("granulePos {}", granulePos);
    audioFileSeek(afp); // restore
    return granulePos;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setI2SCommFMT_LSB(bool commFMT) {
    // false: I2S communication format is by default I2S_COMM_FORMAT_I2S_MSB, right->left (AC101, PCM5102A)
    // true:  changed to I2S_COMM_FORMAT_I2S_LSB for some DACs (PT8211)
    //        Japanese or called LSBJ (Least Significant Bit Justified) format

    if (commFMT) {
        info(*this, Audio::evt_info, "commFMT = LSBJ (Least Significant Bit Justified)");
    } else {
        info(*this, Audio::evt_info, "commFMT = Philips");
    }
    m_i2s_items.commFMT = commFMT;
    reconfigI2S();
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::reconfigI2S() {

    i2s_channel_disable(m_i2s_tx_handle);

    if (m_i2s_items.commFMT) {
        m_i2s_std_cfg.slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    } else {
        m_i2s_std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    }
    i2s_channel_reconfig_std_slot(m_i2s_tx_handle, &m_i2s_std_cfg.slot_cfg);

    if (m_output_sr) {
        m_resampler.phase = 0; // prepare resampler
        m_resampler.phaseStep = ((uint64_t)m_i2s_items.sampleRate << 32) / m_output_sr;
        m_resampler.g_lpCoeffs = makeButterworthLPF_Q31(m_i2s_items.sampleRate);
        m_resampler.lpLeft = {};
        m_resampler.lpRight = {};
        m_i2s_std_cfg.clk_cfg.sample_rate_hz = m_output_sr;
        AUDIO_LOG_DEBUG("output samplerate is {}", m_i2s_std_cfg.clk_cfg.sample_rate_hz);
    } else {
        m_i2s_std_cfg.clk_cfg.sample_rate_hz = m_i2s_items.sampleRate;
    }
    i2s_channel_reconfig_std_clock(m_i2s_tx_handle, &m_i2s_std_cfg.clk_cfg);
    i2s_channel_enable(m_i2s_tx_handle);
    m_dmaFreeDesc = settings.DMA_DESC_NUM;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::calculateVUlevel(int32_t* buff, size_t len) {

    auto newVal = [](uint8_t* display, uint8_t measured, uint8_t max, uint8_t attackStep, uint8_t releaseStep, uint8_t hold, uint8_t* tmpHold) -> void {
        if (measured > *display) { // attack
            *tmpHold = hold;
            *display = std::min<uint8_t>(std::min<uint16_t>(*display + attackStep, 255), max);
        } else { // release
            if (*tmpHold == 0) {
                uint8_t diff = *display - measured;
                *display -= std::min<uint8_t>(diff, releaseStep);
            } else {
                (*tmpHold)--;
            }
        }
    };

    // VU dynamics
    uint8_t bars_attack_step = settings.VU_BARS_ATTACK_STEP;   // bars rising steps
    uint8_t bars_release_step = settings.VU_BARS_RELEASE_STEP; // bars falling steps
    uint8_t peak_attack_step = settings.VU_PEAK_ATTACK_STEP;   // peak rising steps
    uint8_t peak_release_step = settings.VU_PEAK_RELEASE_STEP; // peak falling steps
    uint8_t bars_hold_cycles = settings.VU_BARS_HOLD_CYCLES;   // bars hold_cycles
    uint8_t peak_hold_cycles = settings.VU_PEAK_HOLD_CYCLES;   // peak hold_cycles

    //--------------------------------------------------------------------------------------------------
    // Initialization
    //--------------------------------------------------------------------------------------------------

    if (m_f_first_vu_call) {

        m_f_first_vu_call = false;

        m_vu_items.reset();

        //--------------------------------------------------------------------------
        // VU update period
        // DMA contains:   dma_desc_num * dma_frame_num, e.g. 16 * 256
        // We use half of the DMA buffer for one VU measurement window.
        //
        // Example:
        //     16 * 256 = 4096 samples
        //     VU window = 2048 samples
        //
        // At 44.1 kHz:
        //     2048 / 44100 = 46.44 ms
        //
        //--------------------------------------------------------------------------

        const size_t dmaSamples = static_cast<size_t>(m_i2s_chan_cfg.dma_desc_num) * static_cast<size_t>(m_i2s_chan_cfg.dma_frame_num);
        m_vu_items.samps_vu = static_cast<uint16_t>(dmaSamples / 2);

        //--------------------------------------------------------------------------
        // FIFO delay
        // DMA delay = 2 VU cycles
        // Therefore the FIFO needs two VU values of delay.
        //
        // +1 because the FIFO implementation needs one additional element.
        //--------------------------------------------------------------------------

        constexpr size_t VU_DELAY = 2;
        m_vu_items.delay_bars_left.calloc(VU_DELAY);
        m_vu_items.delay_bars_right.calloc(VU_DELAY);
        m_vu_items.delay_peak_left.calloc(VU_DELAY);
        m_vu_items.delay_peak_right.calloc(VU_DELAY);
        m_vu_items.delay_bars_left.fifo_reset();
        m_vu_items.delay_bars_right.fifo_reset();
        m_vu_items.delay_peak_left.fifo_reset();
        m_vu_items.delay_peak_right.fifo_reset();

        //--------------------------------------------------------------------------
        // Output vector
        //--------------------------------------------------------------------------
        m_vu_items.lrvec.clear();
        for (int i = 0; i < 4; i++) { m_vu_items.lrvec.push_back(0); }

        //--------------------------------------------------------------------------
        // VU compression curve
        //--------------------------------------------------------------------------
        m_vu_items.vuCurve.alloc(256, "vuCurve");

        for (int i = 0; i < 256; i++) {
            double x = i / 255.0;
            int    y = std::lround(255.0 * std::pow(x, 0.5));
            m_vu_items.vuCurve[i] = y;
        }
        // Send initial value
        info(*this, Audio::evt_vu, m_vu_items.lrvec);
    }

    //--------------------------------------------------------------------------------------------------
    // Audio data available
    //--------------------------------------------------------------------------------------------------

    if (m_decoder) {
        for (size_t i = 0; i < len / 2; i++) {

            // Always stereo
            uint8_t l = sampleToVU(buff[i * 2]);
            uint8_t r = sampleToVU(buff[i * 2 + 1]);

            // Accumulate average
            m_vu_items.sumL += l;
            m_vu_items.sumR += r;

            // Track peak within measurement window
            if (l > m_vu_items.maxLeft) { m_vu_items.maxLeft = l; }
            if (r > m_vu_items.maxRight) { m_vu_items.maxRight = r; }
            m_vu_items.samps_count++;

            //--------------------------------------------------------------------------
            // One VU measurement window complete
            //--------------------------------------------------------------------------
            if (m_vu_items.samps_count >= m_vu_items.samps_vu) {

                // Average level
                m_vu_items.measuredLeft = m_vu_items.sumL / m_vu_items.samps_count;
                m_vu_items.measuredRight = m_vu_items.sumR / m_vu_items.samps_count;

                //--------------------------------------------------------------------------
                // Bars
                //--------------------------------------------------------------------------
                newVal(&m_vu_items.displayLeft, m_vu_items.measuredLeft, m_vu_items.maxLeft, bars_attack_step, bars_release_step, bars_hold_cycles, &m_vu_items.barsHoldLeft_tmp);
                newVal(&m_vu_items.displayRight, m_vu_items.measuredRight, m_vu_items.maxRight, bars_attack_step, bars_release_step, bars_hold_cycles, &m_vu_items.barsHoldRight_tmp);

                //--------------------------------------------------------------------------
                // Peak
                //--------------------------------------------------------------------------
                newVal(&m_vu_items.peakLeft, m_vu_items.measuredLeft, m_vu_items.maxLeft, peak_attack_step, peak_release_step, peak_hold_cycles, &m_vu_items.peakHoldLeft_tmp);
                newVal(&m_vu_items.peakRight, m_vu_items.measuredRight, m_vu_items.maxRight, peak_attack_step, peak_release_step, peak_hold_cycles, &m_vu_items.peakHoldRight_tmp);

                //--------------------------------------------------------------------------
                // Delay output by two VU cycles
                //--------------------------------------------------------------------------
                m_vu_items.lrvec[0] = m_vu_items.vuCurve[m_vu_items.delay_bars_left.fifo(m_vu_items.displayLeft)];
                m_vu_items.lrvec[1] = m_vu_items.vuCurve[m_vu_items.delay_bars_right.fifo(m_vu_items.displayRight)];
                m_vu_items.lrvec[2] = m_vu_items.vuCurve[m_vu_items.delay_peak_left.fifo(m_vu_items.peakLeft)];
                m_vu_items.lrvec[3] = m_vu_items.vuCurve[m_vu_items.delay_peak_right.fifo(m_vu_items.peakRight)];

                info(*this, Audio::evt_vu, m_vu_items.lrvec);

                //--------------------------------------------------------------------------
                // Reset measurement window
                //--------------------------------------------------------------------------
                m_vu_items.sumL = 0;
                m_vu_items.sumR = 0;
                m_vu_items.maxLeft = 0;
                m_vu_items.maxRight = 0;
                m_vu_items.samps_count = 0;
            }
        }
        m_vu_items.is_down = false;
    }
    //--------------------------------------------------------------------------------------------------
    // No decoder -> let VU meter fall
    //--------------------------------------------------------------------------------------------------

    else {
        if (m_vu_items.lrvec.size() != 4) return; // init first
        if (m_vu_items.is_down) return;

        newVal(&m_vu_items.displayLeft, 0, 0, bars_attack_step, bars_release_step, bars_hold_cycles, &m_vu_items.barsHoldLeft_tmp);
        newVal(&m_vu_items.displayRight, 0, 0, bars_attack_step, bars_release_step, bars_hold_cycles, &m_vu_items.barsHoldRight_tmp);
        newVal(&m_vu_items.peakLeft, 0, 0, peak_attack_step, peak_release_step, peak_hold_cycles, &m_vu_items.peakHoldLeft_tmp);
        newVal(&m_vu_items.peakRight, 0, 0, peak_attack_step, peak_release_step, peak_hold_cycles, &m_vu_items.peakHoldRight_tmp);

        // Output
        m_vu_items.lrvec[0] = m_vu_items.vuCurve[m_vu_items.delay_bars_left.fifo(m_vu_items.displayLeft)];
        m_vu_items.lrvec[1] = m_vu_items.vuCurve[m_vu_items.delay_bars_right.fifo(m_vu_items.displayRight)];
        m_vu_items.lrvec[2] = m_vu_items.vuCurve[m_vu_items.delay_peak_left.fifo(m_vu_items.peakLeft)];
        m_vu_items.lrvec[3] = m_vu_items.vuCurve[m_vu_items.delay_peak_right.fifo(m_vu_items.peakRight)];

        info(*this, Audio::evt_vu, m_vu_items.lrvec);
        if (m_vu_items.lrvec[0] + m_vu_items.lrvec[1] + m_vu_items.lrvec[2] + m_vu_items.lrvec[3] == 0) m_vu_items.is_down = true;
        AUDIO_LOG_DEBUG("{}, {}, {}, {}", m_vu_items.lrvec[0], m_vu_items.lrvec[1], m_vu_items.lrvec[2], m_vu_items.lrvec[3]);
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setTone(float gainLowPass, float gainBandPass, float gainHighPass) {

    // gainLowPass   set between -12 ... +12 dB
    // gainBandPass  set between -12 ... +12 dB
    // gainHighPass  set between -12 ... +12 dB

    m_audio_items.gain_ls_db = fminf(fmaxf(gainLowPass, -12.0f), 12.0f);
    m_audio_items.gain_peq_db = fminf(fmaxf(gainBandPass, -12.0f), 12.0f);
    m_audio_items.gain_hs_db = fminf(fmaxf(gainHighPass, -12.0f), 12.0f);

    IIR_calculateCoefficients();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::forceMono(bool m) { // #100 mono option
    m_f_forceMono = m;          // false stereo, true mono
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setOutputSampleRate(OutputSR_t sr) { //
    if (sr == SR_44100) {
        m_output_sr = SR_44100; // output sr is always 44.1KHz
    } else if (sr == SR_48000) {
        m_output_sr = SR_48000; // output sr is always 48KHz
    } else {
        m_output_sr = SR_ORIGIN; // output sr is source sr
    }
    reconfigI2S();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setBalance(float balance) { // left -16.0dB ... 0dB ... -16.0dB right
    m_audio_items.balance = fminf(fmaxf(balance, -16.0f), 16.0f);
    calculateVolumeLimits();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setVolume(uint8_t volume, uint8_t curve) {

    // R647 审查修复（M4）：同 setMute——跨任务写 m_audio_items 系列加锁。
    if (xSemaphoreTake(mutex_audioTask, 1 * configTICK_RATE_HZ) != pdTRUE) {
        AUDIO_LOG_WARN("setVolume: audio mutex busy, skipped");
        return;
    }
    m_audio_items.volume = min(volume, m_audio_items.volume_steps);

    // curve is obsolete
    calculateVolumeLimits();
    xSemaphoreGive(mutex_audioTask);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::setVolumeCurve(VolumeCurveFn curve) {

    //  user defined curve, set it in youe code e.g. somewhere in setup()
    //  t is volume / steps; (range 0.0f … 1.0f)
    //  should return a value between -60.0[dB] and 0.0[dB]
    //  example:
    //  audio.setVolumeCurve([](float t) {
    //      return -60.0f + 60.0f * t * t;
    //  });

    m_volumeCurve = curve;
    calculateVolumeLimits();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint8_t Audio::getVolume() {
    return m_audio_items.volume;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::getI2sPort() {
    return m_i2s_items.i2s_num;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::gain_ramp() {
    settings.VOL_FADING_SPEED = std::clamp(settings.VOL_FADING_SPEED, 1.0f, 100.0f); // avoid div0
    // determine goal
    float target = m_audio_items.mute ? 0.0f : (float)m_audio_items.volume;

    // maximum change per tick
    float step = (float)m_audio_items.volume_steps / settings.VOL_FADING_SPEED;

    float diff = target - m_audio_items.cur_volume;

    if (fabsf(diff) <= step) {
        // Goal achieved (no oscillation!)
        m_audio_items.cur_volume = target;
    } else {
        // Ramp
        m_audio_items.cur_volume += (diff > 0.0f ? step : -step);
    }

    // Security-Clamp
    if (m_audio_items.cur_volume < 0.0f)
        m_audio_items.cur_volume = 0.0f;
    else if (m_audio_items.cur_volume > m_audio_items.volume_steps)
        m_audio_items.cur_volume = m_audio_items.volume_steps;

    // calculateVolumeLimits() is expensive (powf()); skip when nothing changed since last tick
    if (!m_limiterComputed || m_audio_items.cur_volume != m_lastLimiterVolume || m_audio_items.balance != m_lastLimiterBalance) {
        calculateVolumeLimits();
        m_lastLimiterVolume = m_audio_items.cur_volume;
        m_lastLimiterBalance = m_audio_items.balance;
        m_limiterComputed = true;
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::calculateVolumeLimits() { // is calculated when the volume or balance changes

    constexpr float BALANCE_DB = -16.0f;
    constexpr float MIN_DB = -60.0f; // quiet
    constexpr float MAX_DB = 0.0f;   // full level

    auto volumeToLinear = [&](float volume, uint8_t steps) {
        if (volume <= 0.0f) {
            return 0.0f; // real silence
        }

        float t = volume / (float)steps; // 0.0f … 1.0f
        t = fminf(fmaxf(t, 0.0f), 1.0f);

        //    float dB = MIN_DB + t * (MAX_DB - MIN_DB);
        float dB = m_volumeCurve ? m_volumeCurve(t) : (-112.0f * t * t * t + 172.0f * t * t + MIN_DB);
        dB = fminf(fmaxf(dB, MIN_DB), MAX_DB);

        return powf(10.0f, dB / 20.0f);
    };

    float vol = volumeToLinear(m_audio_items.cur_volume, m_audio_items.volume_steps);

    float l_db = 0.0f;
    float r_db = 0.0f;

    if (m_audio_items.balance > 0.0f) { // emphasize on the right → quieter on the left
        l_db = BALANCE_DB * ((float)m_audio_items.balance / 16.0f);
    } else if (m_audio_items.balance < 0.0f) { // emphasize on the left → quieter on the right
        r_db = BALANCE_DB * ((float)-m_audio_items.balance / 16.0f);
    }

    m_audio_items.limiter[LEFTCHANNEL] = vol * powf(10.0f, l_db / 20.0f);
    m_audio_items.limiter[RIGHTCHANNEL] = vol * powf(10.0f, r_db / 20.0f);
    AUDIO_LOG_DEBUG("m_limiter[LEFTCHANNEL] {}, m_limiter[RIGHTCHANNEL] {}", m_audio_items.limiter[LEFTCHANNEL], m_audio_items.limiter[RIGHTCHANNEL]);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::calculateSpectrum(int32_t* buff, size_t len) {
    /*
                | Area (Hz)    | Title
          ------+--------------+-----------
          0     | 86…172       | 125 Hz
          1     | 258…344      | 300 Hz
          2     | 430…602      | 500 Hz
          3     | 689…947      | 800 Hz
          4     | 1033…1378    | 1.2 kHz
          5     | 1464…1981    | 1.7 kHz
          6     | 2067…2756    | 2.4 kHz
          7     | 2842…3789    | 3.3 kHz
          8     | 3875…5167    | 4.5 kHz
          9     | 5253…6890    | 6.0 kHz
          10    | 6976…8957    | 8 kHz
          11    | 9043…11357   | 10 kHz
          12    | 11444…14118  | 13 kHz
          13    | 14205…17222  | 16 kHz
          14    | 17308…19638  | 18 kHz
          15    | 19724…21964  | 20 kHz (not used becouse NYQUIST bounds!)
    */
    struct FFTBand {
        uint16_t firstBin;
        uint16_t lastBin;
        float    invCount;
    };
    const FFTBand fftBands[16] = {{1, 1, 0.10f / 1.0f},     {3, 3, 0.2f / 1.0f},      {5, 7, 0.30f / 3.0f},     {8, 11, 0.40f / 4.0f},   {12, 16, 0.50f / 5.0f},  {17, 23, 0.70f / 7.0f},
                                  {24, 32, 1.0f / 9.0f},    {33, 44, 1.0f / 12.0f},   {45, 60, 1.0f / 16.0f},   {61, 80, 1.0f / 20.0f},  {81, 104, 1.1f / 24.0f}, {105, 132, 1.2f / 28.0f},
                                  {133, 164, 1.3f / 32.0f}, {165, 200, 1.4f / 36.0f}, {201, 228, 1.5f / 28.0f}, {229, 255, 1.6f / 27.0f}};

    auto newVal = [](uint32_t* display, uint32_t measured, uint8_t attackStep, uint8_t releaseStep, uint8_t hold, uint8_t* tmpHold) -> void {
        if (measured > *display) { // attack
            *tmpHold = hold;
            *display = std::min<uint32_t>(*display + attackStep, measured);
        } else { // release
            if (*tmpHold == 0) {
                uint32_t diff = *display - measured;
                *display -= std::min<uint32_t>(diff, releaseStep);
            } else {
                (*tmpHold)--;
            }
        }
    };

    const uint16_t  NUM_BANDS = 15;
    constexpr float DB_MIN = 90.0f;
    constexpr float DB_MAX = 120.0f;

    if (m_f_first_fft_call) {
        m_f_first_fft_call = false;
        m_fft_items.count = 0;

        //--------------------------------------------------------------------------
        // Spectrum update interval
        //
        // One output every half DMA buffer.
        //
        // 16 * 256 = 4096 samples
        // 4096 / 2 = 2048 samples
        // 2048 / 44100 = 46.44 ms
        //--------------------------------------------------------------------------
        const size_t dmaSamples = static_cast<size_t>(m_i2s_chan_cfg.dma_desc_num) * static_cast<size_t>(m_i2s_chan_cfg.dma_frame_num);
        m_fft_items.samps_x_ms = static_cast<uint16_t>(dmaSamples / 2);

        //--------------------------------------------------------------------------
        // Sample buffer
        //--------------------------------------------------------------------------

        if (!m_fft_items.samples_buffer.valid()) { m_fft_items.samples_buffer.alloc_array(m_fft_items.FFT_SIZE, "samples_buffer"); }
        m_fft_items.samples_buffer.clear();
        m_fft_items.samples_buffer_index = 0;

        //--------------------------------------------------------------------------
        // Hann window
        //--------------------------------------------------------------------------

        if (!m_fft_items.window.valid()) {
            m_fft_items.window.alloc_array(m_fft_items.FFT_SIZE, "fft_window");
            for (uint16_t i = 0; i < m_fft_items.FFT_SIZE; i++) { m_fft_items.window[i] = 0.5f * (1.0f - cosf(2.0f * PI * i / (m_fft_items.FFT_SIZE - 1))); }
        }

        //--------------------------------------------------------------------------
        // FFT input
        //--------------------------------------------------------------------------

        if (!m_fft_items.fft_in.valid()) { m_fft_items.fft_in.alloc_array(m_fft_items.FFT_SIZE * 2, "fft_in"); }

        //--------------------------------------------------------------------------
        // Spectrum
        //--------------------------------------------------------------------------

        if (!m_fft_items.spectrum.valid()) { m_fft_items.spectrum.alloc_array(m_fft_items.NUM_BANDS, "spectrum"); }
        m_fft_items.fft_in.clear();
        m_fft_items.spectrum.clear();

        //--------------------------------------------------------------------------
        // Vectors
        //--------------------------------------------------------------------------

        m_fft_items.measured_vec.clear();
        m_fft_items.display_vec.clear();
        m_fft_items.peak_vec.clear();
        m_fft_items.bars_hold_vec.clear();
        m_fft_items.peak_hold_vec.clear();
        m_fft_items.delay_display_vec.clear();
        m_fft_items.delay_peak_vec.clear();
        m_fft_items.delayed_display_vec.clear();
        m_fft_items.delayed_peak_vec.clear();

        for (int i = 0; i < m_fft_items.NUM_BANDS; i++) {
            m_fft_items.measured_vec.push_back(0);
            m_fft_items.display_vec.push_back(0);
            m_fft_items.peak_vec.push_back(0);
            m_fft_items.bars_hold_vec.push_back(0);
            m_fft_items.peak_hold_vec.push_back(0);
            m_fft_items.delayed_display_vec.push_back(0);
            m_fft_items.delayed_peak_vec.push_back(0);
        }

        //--------------------------------------------------------------------------
        // Spectrum delay
        //--------------------------------------------------------------------------
        constexpr size_t FFT_DELAY = 2;

        for (int i = 0; i < m_fft_items.NUM_BANDS; i++) {
            ps_ptr<uint8_t> displayDelay;
            displayDelay.calloc(FFT_DELAY, "displayDelay");   // R224：PSRAM-only
            displayDelay.fifo_reset();
            m_fft_items.delay_display_vec.push_back(std::move(displayDelay));
            ps_ptr<uint8_t> peakDelay;
            peakDelay.calloc(FFT_DELAY, "peakDelay");       // R224：PSRAM-only
            peakDelay.fifo_reset();
            m_fft_items.delay_peak_vec.push_back(std::move(peakDelay));
        }

        //--------------------------------------------------------------------------
        // FFT initialization
        //--------------------------------------------------------------------------
        esp_err_t err = dsps_fft2r_init_fc32(nullptr, m_fft_items.FFT_SIZE);
        if (err != ESP_OK) { AUDIO_LOG_ERROR("err {}", err); }
    }

    // dynamics
    uint8_t bars_attack_step = settings.SP_BARS_ATTACK_STEP;   // bars rising steps
    uint8_t bars_release_step = settings.SP_BARS_RELEASE_STEP; // bars falling steps
    uint8_t peak_attack_step = settings.SP_PEAK_ATTACK_STEP;   // peak rising steps
    uint8_t peak_release_step = settings.SP_PEAK_RELEASE_STEP; // peak falling steps
    uint8_t bars_hold_cycles = settings.SP_BARS_HOLD_CYCLES;   // bars hold_cycles * x ms
    uint8_t peak_hold_cycles = settings.SP_PEAK_HOLD_CYCLES;   // peak hold_cycles * x ms

    if (m_decoder) {
        for (int i = 0; i < len / 2; i++) { // always stereo
            int16_t s = ((buff[i * 2] >> 17) + (buff[i * 2 + 1] >> 17));
            m_fft_items.samples_buffer[m_fft_items.samples_buffer_index++] = s;
            if (m_fft_items.samples_buffer_index == m_fft_items.FFT_SIZE) {
                //----------------------------------------------------------------------------------
                // FFT
                //----------------------------------------------------------------------------------
                for (uint16_t i = 0; i < m_fft_items.FFT_SIZE; i++) {
                    m_fft_items.fft_in[2 * i] = (float)m_fft_items.samples_buffer[i] * m_fft_items.window[i]; // Real part
                    m_fft_items.fft_in[2 * i + 1] = 0.0f;                                                     // Imaginary part
                }
                dsps_fft2r_fc32(m_fft_items.fft_in.get(), m_fft_items.FFT_SIZE);
                // Bit-Reversal
                dsps_bit_rev_fc32(m_fft_items.fft_in.get(), m_fft_items.FFT_SIZE);
                // Convert the output to standard frequency format
                dsps_cplx2reC_fc32(m_fft_items.fft_in.get(), m_fft_items.FFT_SIZE);
                //----------------------------------------------------------------------------------
                memmove(m_fft_items.samples_buffer.get(), m_fft_items.samples_buffer.get() + (m_fft_items.FFT_SIZE / 2), (m_fft_items.FFT_SIZE / 2) * sizeof(int16_t));
                m_fft_items.samples_buffer_index = m_fft_items.FFT_SIZE / 2;

                m_fft_items.count += m_fft_items.FFT_SIZE / 2;
                if (m_fft_items.count >= m_fft_items.samps_x_ms) {
                    m_fft_items.count -= m_fft_items.samps_x_ms;

                    for (int b = 0; b < m_fft_items.NUM_BANDS; b++) {
                        float power = 0.0f;

                        for (int i = fftBands[b].firstBin; i <= fftBands[b].lastBin; i++) {
                            float re = m_fft_items.fft_in[2 * i];
                            float im = m_fft_items.fft_in[2 * i + 1];
                            power += re * re + im * im;
                        }

                        power *= fftBands[b].invCount;
                        float db = 10.0f * log10f(power + 1.0f);
                        db = std::clamp(db, DB_MIN, DB_MAX);
                        float x = (db - DB_MIN) / (DB_MAX - DB_MIN);
                        m_fft_items.measured_vec[b] = uint8_t(x * 255.0f + 0.5f);

                        newVal(&m_fft_items.display_vec[b], m_fft_items.measured_vec[b], bars_attack_step, bars_release_step, bars_hold_cycles, &m_fft_items.bars_hold_vec[b]);
                        newVal(&m_fft_items.peak_vec[b], m_fft_items.measured_vec[b], peak_attack_step, peak_release_step, peak_hold_cycles, &m_fft_items.peak_hold_vec[b]);

                        m_fft_items.delayed_display_vec[b] = m_fft_items.delay_display_vec[b].fifo(m_fft_items.display_vec[b]);
                        m_fft_items.delayed_peak_vec[b] = m_fft_items.delay_peak_vec[b].fifo(m_fft_items.peak_vec[b]);
                    }
                    info(*this, Audio::evt_spectrum, m_fft_items.delayed_display_vec, m_fft_items.delayed_peak_vec);
                }
            }
            m_fft_items.is_down = false;
        }
    } else { // !m_decoder

        if (m_fft_items.delayed_display_vec.size() != m_fft_items.NUM_BANDS) return; // init first
        if (m_fft_items.is_down) return;

        for (int b = 0; b < m_fft_items.NUM_BANDS; b++) {
            newVal(&m_fft_items.display_vec[b], 0, bars_attack_step, bars_release_step, bars_hold_cycles, &m_fft_items.bars_hold_vec[b]);
            newVal(&m_fft_items.peak_vec[b], 0, peak_attack_step, peak_release_step, peak_hold_cycles, &m_fft_items.peak_hold_vec[b]);
            m_fft_items.delayed_display_vec[b] = m_fft_items.delay_display_vec[b].fifo(m_fft_items.display_vec[b]);
            m_fft_items.delayed_peak_vec[b] = m_fft_items.delay_peak_vec[b].fifo(m_fft_items.peak_vec[b]);
        }
        info(*this, Audio::evt_spectrum, m_fft_items.delayed_display_vec, m_fft_items.delayed_peak_vec);

        uint16_t sum = 0;
        for (int b = 0; b < m_fft_items.NUM_BANDS; b++) {
            sum += m_fft_items.delayed_display_vec[b];
            sum += m_fft_items.delayed_peak_vec[b];
        }
        if (sum == 0) m_fft_items.is_down = true;
    }
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::Gain(int32_t* buff, size_t len) {
    /* important: these multiplications must all be signed ints, or the result will be invalid */
    int32_t* s32;
    for (int i = 0; i < len / 2; i++) {
        s32 = buff + (i * 2);
        s32[LEFTCHANNEL] *= m_audio_items.limiter[LEFTCHANNEL];
        s32[RIGHTCHANNEL] *= m_audio_items.limiter[RIGHTCHANNEL];
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::antiAutoMute(int32_t* buff, size_t len) {
    bool allZero = true;
    for (size_t i = 0; i < len; i++) {
        if ((buff[i *2] != 0) && (buff[i *2 + 1] != 0)) {
            allZero = false;
            break;
        }
    }
    if (allZero) {
        AUDIO_LOG_DEBUG("all zero");
        for (size_t i = 0; i < len; i += 2) {
            int32_t v = ((i >> 1) & 1) ? 256 : -256;
            buff[i] = v;
            buff[i + 1] = v;
        }
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::inBufferFilled() {
    // current audio input buffer fillsize in bytes
    return InBuff.bufferFilled();
}

// R409(b409): 主循环/连接任务专用，绝不因 audioTask 解大块持锁而阻塞。
uint32_t Audio::inBufferFilledNonBlocking() {
    return InBuff.bufferFilledNonBlocking();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::inBufferFree() {
    // current audio input buffer free space in bytes
    return InBuff.freeSpace();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getInBufferSize() {
    // current audio input buffer size in bytes
    return InBuff.getBufsize();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::stereo2mono(int32_t* buff, size_t len) {

    for (size_t i = 0; i + 1 < len; i += 2) {
        int64_t l = buff[i];
        int64_t r = buff[i + 1];
        int32_t m = (int32_t)((l + r) >> 1); // average, without overflow
        buff[i] = m;                         // Left
        buff[i + 1] = m;                     // Right
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
//            ***     D i g i t a l   b i q u a d r a t i c     f i l t e r     ***
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::IIR_calculateCoefficients() { // Infinite Impulse Response (IIR) filters

    AUDIO_LOG_DEBUG("gain gain_ls_db {}, gain gain_peq_db {}, gain gain_hs_db {}", m_audio_items.gain_ls_db, m_audio_items.gain_peq_db, m_audio_items.gain_hs_db);

    const float FcLS = settings.FREQ_LS_HZ;     // Frequency LowShelf(Hz)
    const float FcPKEQ = settings.FREQ_PEAK_HZ; // Frequency PeakEQ(Hz)
    const float FcHS = settings.FREQ_HS_HZ;     // Frequency HighShelf(Hz)
    const float QS = settings.QUALITY_SLOPE;    // Quality Slope (Shelf)

    float normFreqLS = FcLS / m_i2s_items.sampleRate;    // filter cut off frequency
    float normFreqPEQ = FcPKEQ / m_i2s_items.sampleRate; // filter center frequency
    float normFreqHS = FcHS / m_i2s_items.sampleRate;    // filter cut off frequency

    float total_boost_db = fmax(fmax(fmax(0, m_audio_items.gain_ls_db), m_audio_items.gain_peq_db), m_audio_items.gain_hs_db); // dynamic headroom
    m_audio_items.pre_gain = powf(10.0, -total_boost_db / 20);

    auto dsps_biquad_gen_peakingEQ_f32 = [&](float* c, float f, int8_t g, const float Q) -> void {
        float A = powf(10.0f, g / 40.0f);
        float w0 = 2.0f * M_PI * f;
        float cw = cosf(w0);
        float sw = sinf(w0);
        float alpha = sw / (2.0f * Q);
        float b0 = 1.0f + alpha * A;
        float b1 = -2.0f * cw;
        float b2 = 1.0f - alpha * A;
        float a0 = 1.0f + alpha / A;
        float a1 = -2.0f * cw;
        float a2 = 1.0f - alpha / A;
        c[0] = b0 / a0;
        c[1] = b1 / a0;
        c[2] = b2 / a0;
        c[3] = a1 / a0;
        c[4] = a2 / a0;
    };

    dsps_biquad_gen_lowShelf_f32(m_audio_items.coeffs[LOWSHELF], normFreqLS, m_audio_items.gain_ls_db, QS);
    dsps_biquad_gen_peakingEQ_f32(m_audio_items.coeffs[PEAKINGEQ], normFreqPEQ, m_audio_items.gain_peq_db, QS); // my own calc.
    dsps_biquad_gen_highShelf_f32(m_audio_items.coeffs[HIFGSHELF], normFreqHS, m_audio_items.gain_hs_db, QS);

    AUDIO_LOG_DEBUG("\n([{}, {}, {}], [1.0, {}, {}]), # LOWSHELF\n([{},  {},  {} ], [1.0, {},  {} ]), # PEAKINGEQ\n([{}, {}, {}], [1.0, {}, {}]), # HIGHSHELF\n", m_audio_items.coeffs[0][0],
                    m_audio_items.coeffs[0][1], m_audio_items.coeffs[0][2], m_audio_items.coeffs[0][3], m_audio_items.coeffs[0][4], m_audio_items.coeffs[1][0], m_audio_items.coeffs[1][1],
                    m_audio_items.coeffs[1][2], m_audio_items.coeffs[1][3], m_audio_items.coeffs[1][4], m_audio_items.coeffs[2][0], m_audio_items.coeffs[2][1], m_audio_items.coeffs[2][2],
                    m_audio_items.coeffs[2][3], m_audio_items.coeffs[2][4]);
    AUDIO_LOG_DEBUG("m_audio_items.pre_gain {}", m_audio_items.pre_gain);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::IIR_filter(int32_t* buff, size_t len) {
    int32_t* s32;
    float    s[2];
    for (int i = 0; i < len / 2; i++) {
        s32 = buff + (i * 2);
        s[LEFTCHANNEL] = (float)(s32[LEFTCHANNEL] * m_audio_items.pre_gain);
        s[RIGHTCHANNEL] = (float)(s32[RIGHTCHANNEL] * m_audio_items.pre_gain);
        dsps_biquad_sf32(s, s, 1, m_audio_items.coeffs[0], m_audio_items.state_biquad[0]);
        dsps_biquad_sf32(s, s, 1, m_audio_items.coeffs[1], m_audio_items.state_biquad[1]);
        dsps_biquad_sf32(s, s, 1, m_audio_items.coeffs[2], m_audio_items.state_biquad[2]);
        s32[LEFTCHANNEL] = (int32_t)std::clamp(s[LEFTCHANNEL], -2147483648.0f, 2147483647.0f);
        s32[RIGHTCHANNEL] = (int32_t)std::clamp(s[RIGHTCHANNEL], -2147483648.0f, 2147483647.0f);
    }
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
//    AAC - T R A N S P O R T S T R E A M
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
bool Audio::ts_parsePacket(uint8_t* packet, uint8_t* packetStart, uint8_t* packetLength) {

    bool log = false;

    const uint8_t TS_PACKET_SIZE = 188;
    const uint8_t PAYLOAD_SIZE = 184;
    const uint8_t PID_ARRAY_LEN = 4;

    (void)PAYLOAD_SIZE; // suppress [-Wunused-variable]

    if (packet == NULL) {
        if (log) AUDIO_LOG_WARN("parseTS reset");
        m_tspp.reset();
        return true;
    }

    // --------------------------------------------------------------------------------------------------------
    // 0. Byte SyncByte  | 0 | 1 | 0 | 0 | 0 | 1 | 1 | 1 | always bit pattern of 0x47
    //---------------------------------------------------------------------------------------------------------
    // 1. Byte           |PUSI|TP|   |PID|PID|PID|PID|PID|
    //---------------------------------------------------------------------------------------------------------
    // 2. Byte           |PID|PID|PID|PID|PID|PID|PID|PID|
    //---------------------------------------------------------------------------------------------------------
    // 3. Byte           |TSC|TSC|AFC|AFC|CC |CC |CC |CC |
    //---------------------------------------------------------------------------------------------------------
    // 4.-187. Byte      |Payload data if AFC==01 or 11  |
    //---------------------------------------------------------------------------------------------------------

    // PUSI Payload unit start indicator, set when this packet contains the first byte of a new payload unit.
    //      The first byte of the payload will indicate where this new payload unit starts.
    // TP   Transport priority, set when the current packet has a higher priority than other packets with the same PID.
    // PID  Packet Identifier, describing the payload data.
    // TSC  Transport scrambling control, '00' = Not scrambled.
    // AFC  Adaptation field control, 01 – no adaptation field, payload only, 10 – adaptation field only, no payload,
    //                                11 – adaptation field followed by payload, 00 – RESERVED for future use
    // CC   Continuity counter, Sequence number of payload packets (0x00 to 0x0F) within each stream (except PID 8191)

    // for(int i = 1; i < 188; i++) {printf("%02X ", packet[i - 1]); if(i && (i % 16 == 0)) printf("\n");}
    // printf("\n----------\n");

    if (packet[0] != 0x47) {
        AUDIO_LOG_ERROR("ts SyncByte not found, first bytes are 0x{:02X} 0x{:02X} 0x{:02X} 0x{:02X}", packet[0], packet[1], packet[2], packet[3]);
        stopSong();
        return false;
    }
    int PID = (packet[1] & 0x1F) << 8 | (packet[2] & 0xFF);
    if (log) AUDIO_LOG_INFO("PID: 0x{:04X} ({})", PID, PID);
    int PUSI = (packet[1] & 0x40) >> 6;
    if (log) AUDIO_LOG_INFO("Payload Unit Start Indicator: {}", PUSI);
    int AFC = (packet[3] & 0x30) >> 4;
    if (log) AUDIO_LOG_INFO("Adaption Field Control: {}", AFC);

    int AFL = -1;
    if ((AFC & 0b10) == 0b10) { // AFC '11' Adaptation Field followed
        AFL = packet[4] & 0xFF; // Adaptation Field Length
        if (log) AUDIO_LOG_INFO("Adaptation Field Length: {}", AFL);
    }
    int PLS = PUSI ? 5 : 4;      // PayLoadStart, Payload Unit Start Indicator
    if (AFL > 0) PLS += AFL + 1; // skip adaption field

    if (AFC == 2) { // The TS package contains only an adaptation Field and no user data.
        *packetStart = AFL + 1;
        *packetLength = 0;
        return true;
    }

    if (PID == 0) {
        // Program Association Table (PAT) - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        if (log) AUDIO_LOG_INFO("PAT");
        m_tspp.pidNumber = 0;
        m_tspp.pidOfAAC = 0;

        int startOfProgramNums = 8;
        int lengthOfPATValue = 4;
        int sectionLength = ((packet[PLS + 1] & 0x0F) << 8) | (packet[PLS + 2] & 0xFF);
        if (log) AUDIO_LOG_INFO("Section Length: {}", sectionLength);
        int program_number, program_map_PID;
        int indexOfPids = 0;
        (void)program_number; // [-Wunused-but-set-variable]
        for (int i = startOfProgramNums; i <= sectionLength; i += lengthOfPATValue) {
            program_number = ((packet[PLS + i] & 0xFF) << 8) | (packet[PLS + i + 1] & 0xFF);
            program_map_PID = ((packet[PLS + i + 2] & 0x1F) << 8) | (packet[PLS + i + 3] & 0xFF);
            if (log) AUDIO_LOG_INFO("Program Num: 0x{:04X}({}) PMT PID: 0x{:04X}({})", program_number, program_number, program_map_PID, program_map_PID);
            m_tspp.pids[indexOfPids++] = program_map_PID;
        }
        m_tspp.pidNumber = indexOfPids;
        *packetStart = 0;
        *packetLength = 0;
        return true;
    } else if (PID == m_tspp.pidOfAAC) {
        if (log) AUDIO_LOG_INFO("AAC");
        uint8_t posOfPacketStart = 4;
        if (AFL >= 0) {
            posOfPacketStart = 5 + AFL;
            if (log) AUDIO_LOG_INFO("posOfPacketStart: {}", posOfPacketStart);
        }
        // Packetized Elementary Stream (PES) - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        if (log) AUDIO_LOG_INFO("PES_DataLength {}", m_tspp.PES_DataLength);
        if (m_tspp.PES_DataLength > 0) {
            *packetStart = posOfPacketStart + m_tspp.fillData;
            *packetLength = TS_PACKET_SIZE - posOfPacketStart - m_tspp.fillData;
            if (log) AUDIO_LOG_INFO("packetlength {}", *packetLength);
            m_tspp.fillData = 0;
            m_tspp.PES_DataLength -= (*packetLength);
            return true;
        } else {
            int firstByte = packet[posOfPacketStart] & 0xFF;
            int secondByte = packet[posOfPacketStart + 1] & 0xFF;
            int thirdByte = packet[posOfPacketStart + 2] & 0xFF;
            // R732-P7（只读取证，节流水印）：PES 负载里真实音频帧头。AAC ADTS=FF F1/F9；MP3 帧=FF FB/F3。
            // 配合 P6 的 PMT streamType 一起判：文本猜的 codec 和码流真实帧一致与否，一眼可见。
            {
                static int r732lastFB = -1, r732lastSB = -1, r732lastMC = -1;
                if (firstByte != r732lastFB || secondByte != r732lastSB || (int)m_codec != r732lastMC) {
                    r732lastFB = firstByte; r732lastSB = secondByte; r732lastMC = (int)m_codec;
                    AUDIO_LOG_WARN("R732-P7 PES payload d0={:02X} d1={:02X} d2={:02X} m_codec={} (FFF1=AAC FFFB=MP3)",
                                   firstByte, secondByte, thirdByte, (int)m_codec);
                }
            }
            if (log) AUDIO_LOG_INFO("First 3 bytes: 0x{:02X}, 0x{:02X}, 0x{:02X}", firstByte, secondByte, thirdByte);
            if (firstByte == 0x00 && secondByte == 0x00 && thirdByte == 0x01) { // Packet start code prefix
                // --------------------------------------------------------------------------------------------------------
                // posOfPacketStart + 0...2     0x00, 0x00, 0x01                                          PES-Startcode
                //---------------------------------------------------------------------------------------------------------
                // posOfPacketStart + 3         0xE0 (Video) od 0xC0 (Audio)                              StreamID
                //---------------------------------------------------------------------------------------------------------
                // posOfPacketStart + 4...5     0xLL, 0xLL                                                PES Packet length
                //---------------------------------------------------------------------------------------------------------
                // posOfPacketStart + 6...7                                                               PTS/DTS Flags
                //---------------------------------------------------------------------------------------------------------
                // posOfPacketStart + 8         0xXX                                                      header length
                //---------------------------------------------------------------------------------------------------------

                uint8_t StreamID = packet[posOfPacketStart + 3] & 0xFF;
                if (StreamID >= 0xC0 && StreamID <= 0xDF) { ; } // okay ist audio stream
                if (StreamID >= 0xE0 && StreamID <= 0xEF) {
                    AUDIO_LOG_ERROR("video stream!");
                    return false;
                }
                int PES_PacketLength = ((packet[posOfPacketStart + 4] & 0xFF) << 8) + (packet[posOfPacketStart + 5] & 0xFF);
                if (log) AUDIO_LOG_INFO("PES PacketLength: {}", PES_PacketLength);
                bool PTS_flag = false;
                bool DTS_flag = false;
                int  flag_byte1 = packet[posOfPacketStart + 6] & 0xFF;
                int  flag_byte2 = packet[posOfPacketStart + 7] & 0xFF;
                (void)flag_byte2; // unused yet
                if (flag_byte1 & 0b10000000) PTS_flag = true;
                if (flag_byte1 & 0b00000100) DTS_flag = true;
                if (log && PTS_flag) AUDIO_LOG_INFO("PTS_flag is set");
                if (log && DTS_flag) AUDIO_LOG_INFO("DTS_flag is set");
                uint8_t PES_HeaderDataLength = packet[posOfPacketStart + 8] & 0xFF;
                if (log) AUDIO_LOG_INFO("PES_headerDataLength {}", PES_HeaderDataLength);

                m_tspp.PES_DataLength = PES_PacketLength;
                int startOfData = PES_HeaderDataLength + 9;
                if (posOfPacketStart + startOfData >= 188) { // only fillers in packet
                    if (log) AUDIO_LOG_INFO("posOfPacketStart + startOfData {}", posOfPacketStart + startOfData);
                    *packetStart = 0;
                    *packetLength = 0;
                    m_tspp.PES_DataLength -= (PES_HeaderDataLength + 3);
                    m_tspp.fillData = (posOfPacketStart + startOfData) - 188;
                    if (log) AUDIO_LOG_INFO("fillData {}", m_tspp.fillData);
                    return true;
                }
                if (log) AUDIO_LOG_INFO("First AAC data byte: {:02X}", packet[posOfPacketStart + startOfData]);
                if (log) AUDIO_LOG_INFO("Second AAC data byte: {:02X}", packet[posOfPacketStart + startOfData + 1]);
                *packetStart = posOfPacketStart + startOfData;
                *packetLength = TS_PACKET_SIZE - posOfPacketStart - startOfData;
                m_tspp.PES_DataLength -= (*packetLength);
                m_tspp.PES_DataLength -= (PES_HeaderDataLength + 3);
                return true;
            }
            if (firstByte == 0 && secondByte == 0 && thirdByte == 0) {
                // PES packet startcode prefix is 0x000000
                // skip such packets
                return true;
            }
        }
        if (posOfPacketStart == TS_PACKET_SIZE) {
            *packetStart = 0;
            *packetLength = 188;
            return true; // dummy packet (maybe contains "lorem ipsum ...")
        }

        *packetStart = 0;
        *packetLength = 0;
        AUDIO_LOG_ERROR("PES not found");
        return true;
    } else if (m_tspp.pidNumber) {
        //  Program Map Table (PMT) - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        for (int i = 0; i < m_tspp.pidNumber; i++) {
            if (PID == m_tspp.pids[i]) {
                if (log) AUDIO_LOG_DEBUG("PMT");
                int staticLengthOfPMT = 12;
                int sectionLength = ((packet[PLS + 1] & 0x0F) << 8) | (packet[PLS + 2] & 0xFF);
                if (log) AUDIO_LOG_DEBUG("Section Length: {}", sectionLength);
                int programInfoLength = ((packet[PLS + 10] & 0x0F) << 8) | (packet[PLS + 11] & 0xFF);
                if (log) AUDIO_LOG_DEBUG("Program Info Length: {}", programInfoLength);
                int cursor = staticLengthOfPMT + programInfoLength;
                while (cursor < sectionLength - 1) {
                    int streamType = packet[PLS + cursor] & 0xFF;
                    int elementaryPID = ((packet[PLS + cursor + 1] & 0x1F) << 8) | (packet[PLS + cursor + 2] & 0xFF);
                    // R732-P6（只读取证，节流水印）：TS 的 PMT 里 streamType 就是码流自身音频格式的铁证：
                    // 0x03=MPEG-1 Audio(MP3) 0x04=MPEG-2 Audio 0x0F=AAC ADTS 0x11=AAC LC ADTS。
                    // m_codec 若与它不符，即"文本猜错格式"。只在 streamType 变化时打，防每个分片刷屏。
                    {
                        static int r732lastST = -1;
                        static uint8_t r732lastCodec = 0xFF;
                        if (streamType != r732lastST || (int)m_codec != r732lastCodec) {
                            r732lastST = streamType;
                            r732lastCodec = (uint8_t)m_codec;
                            AUDIO_LOG_WARN("R732-P6 PMT streamType=0x{:02X} PID=0x{:04X} m_codec={} (03=MP3 0F/11=AAC)",
                                           streamType, elementaryPID, (int)m_codec);
                        }
                    }

                    if (streamType == 0x0F || streamType == 0x11 || streamType == 0x04) {
                        if (log) AUDIO_LOG_DEBUG("AAC PID discover");
                        m_tspp.pidOfAAC = elementaryPID;
                    }
                    int esInfoLength = ((packet[PLS + cursor + 3] & 0x0F) << 8) | (packet[PLS + cursor + 4] & 0xFF);
                    if (log) AUDIO_LOG_DEBUG("ES Info Length: 0x{:04X}", esInfoLength);
                    cursor += 5 + esInfoLength;
                }
            }
        }
        *packetStart = 0;
        *packetLength = 0;
        return true;
    }
    // PES received before PAT and PMT seen
    *packetStart = 0;
    *packetLength = 0;
    if (PID > 0) { return true; }
    return false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
//    W E B S T R E A M  -  H E L P   F U N C T I O N S
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
bool Audio::readMetadata(uint32_t maxBytes, uint16_t* readedBytes, bool first) {
    *readedBytes = 0;
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (first) {
        m_rmet.pos_ml = 0; // determines the current position in metaline
        m_rmet.metaDataSize = 0;
        m_rmet.res = 0;
        m_metadataBuff.clear();
        return true;
    }
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    if (!maxBytes) return false; // guard
    if (!m_rmet.metaDataSize) {
        int b = audioFileRead(); // First byte of metadata?
        if (b < 0) {
            AUDIO_LOG_WARN("client->read() failed ({})", b);
            return false;
        }
        m_rmet.metaDataSize = b * 16; // New count for metadata including length byte, max 4096
        m_rmet.pos_ml = 0;
        m_metadataBuff[m_rmet.pos_ml] = 0; // Prepare for new line
        *readedBytes = 1;
        maxBytes -= 1;
    }
    if (!m_rmet.metaDataSize) { return *readedBytes; } // metalen is 0

    int32_t a = audioFileRead((uint8_t*)&m_metadataBuff[m_rmet.pos_ml], min(m_rmet.metaDataSize - m_rmet.pos_ml, maxBytes));
    if (a > 0) {
        m_rmet.res += a;
        *readedBytes += a;
        m_rmet.pos_ml += a;
    }
    if (m_rmet.pos_ml == m_rmet.metaDataSize) {
        m_metadataBuff[m_rmet.pos_ml] = '\0';
        // m_metadataBuff.hex_dump(m_rmet.metaDataSize);
        if (m_metadataBuff.strlen() > 0) { // Any info present?
            // metaline contains artist and song name.  For example:
            // "StreamTitle='Don McLean - American Pie';StreamUrl='';"
            // Sometimes it is just other info like:
            // "StreamTitle='60s 03 05 Magic60s';StreamUrl='';"
            // Isolate the StreamTitle, remove leading and trailing quotes if present.
            latinToUTF8(m_metadataBuff);                             // convert to UTF-8 if necessary
            int pos = m_metadataBuff.index_of_icase("song_spot", 0); // remove some irrelevant infos
            if (pos > 3) {                                           // e.g. song_spot="T" MediaBaseId="0" itunesTrackId="0"
                m_metadataBuff[pos] = 0;
            }
            showstreamtitle(m_metadataBuff.get()); // Show artist and title if present in metadata
        }
        m_metacount = m_metaint;
        m_rmet.metaDataSize = 0;
        m_rmet.pos_ml = 0;
        m_metadataBuff[m_rmet.pos_ml] = 0; // Prepare for new line
    } else {
        return false; // not enough data, next round
    }
    m_metadataBuff.clear();
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int32_t Audio::getChunkSize(uint16_t* readedBytes, bool first) {

    // <chunk-size in hex>\r\n
    // <chunk-data\r\n
    // <chunk-size in hex>\r\n
    // <chunk-data\r\n
    // ...
    // 0\r\n
    // \r\n

    constexpr uint16_t CHUNK_LINE_LENGTH = 255;

    ps_ptr<char> hex_str;
    int16_t      idx1, idx2, idx3;
    int32_t      chunkSize = -1;

    if (first) {
        m_gchs.reset();
        return 0;
    }
    if (!m_gchs.chunkLine.valid()) m_gchs.chunkLine.calloc(CHUNK_LINE_LENGTH, "m_gchs1.chunkLine");

    auto hex_to_int = [&](ps_ptr<char> hexstr) -> int32_t {
        if (!hexstr.valid()) return -1;
        for (int i = 0; i < hexstr.strlen(); i++) {
            if (!isxdigit(hexstr[i])) return -1;
        }
        return hexstr.to_int32(16);
    };

    *readedBytes = 0;

    while (true) {
        int16_t b = audioFileRead();
        if (b == -1) { // need mor data
            chunkSize = -1;
            break;
        }

        m_gchs.chunkLine[m_gchs.position] = b;
        *readedBytes += 1;
        m_gchs.position += 1;

        if (m_gchs.chunkLine == "\r\n") { // skip CRLF
            m_gchs.chunkLine.clear();
            m_gchs.position = 0;
            AUDIO_LOG_DEBUG("skip CRLF");
        }

        if (m_gchs.position == CHUNK_LINE_LENGTH) {
            AUDIO_LOG_ERROR("ChunkLine is too long");
            m_gchs.chunkLine.hex_dump(CHUNK_LINE_LENGTH);
            goto error;
        }
        if (m_gchs.chunkLine.ends_with("\r\n") && m_gchs.chunkSize == -1) {
            idx1 = m_gchs.chunkLine.index_of(";");
            if (idx1 > 0) {                                                 // extension follows, e.g. "AF4;test=123\r\n"
                hex_str = m_gchs.chunkLine.substr(0, idx1);                 // "AF4;test=123\r\n" -> "AF4"
                ps_ptr<char> extension = m_gchs.chunkLine.substr(idx1 + 1); // "AF4;test=123\r\n" -> "test=123\r\n"
                extension = extension.substr(0, extension.strlen() - 2);    // "test=123\r\n" -> "test=123"
                if (extension != m_gchs.extension) {
                    m_gchs.extension = extension;
                    AUDIO_LOG_INFO("extension {}", m_gchs.extension);
                }
            } else {
                hex_str = m_gchs.chunkLine.substr(0, m_gchs.chunkLine.strlen() - 2); // "AF4\r\n" -> "AF4"
            }
            m_gchs.chunkSize = hex_to_int(hex_str); // "AF4" -> 2804
            if (m_gchs.chunkSize == -1) {
                AUDIO_LOG_ERROR("Invalid char in hex_str");
                hex_str.hex_dump(20);
                goto error;
            }
        }
        if (m_gchs.chunkSize > 0) {
            chunkSize = m_gchs.chunkSize;
            break;
        } else { // m_gchs1.chunkSize is 0
            if (m_gchs.chunkLine.ends_with("\r\n\r\n")) {
                idx1 = m_gchs.chunkLine.index_of("\r\n");
                idx2 = m_gchs.chunkLine.index_of("\r\n\r");
                if (idx1 == idx2) {
                    //  e.g. "000\r\n\r\n" or "0\r\n\r\n" or "0;end=true\r\n\r\n"
                } else { // can have trailer "0\r\nContent-MD5: abcdef\r\nServer: xyz\r\n\r\n"
                    m_gchs.trailer = m_gchs.chunkLine.substr(idx1 + 1, idx1 - idx2);
                    AUDIO_LOG_INFO("trailer {}", m_gchs.trailer);
                }
                chunkSize = 0;
                break;
            }
        }
    }

    AUDIO_LOG_DEBUG("chunkSize {}", chunkSize);
    if (chunkSize == -1) {
        if (m_gchs.timeStamp + 3000 < millis()) {
            AUDIO_LOG_WARN("timeout while get next chunkSize");
            m_gchs.timeStamp = millis();
        }
    }
    if (chunkSize >= 0) {
        m_gchs.chunkSize = -1;
        m_gchs.position = 0;
        m_gchs.chunkLine.clear();
        m_gchs.timeStamp = millis();
    }
    return chunkSize;

error:
    m_gchs.reset();
    return -100;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
bool Audio::readID3V1Tag() {
    if (m_codec != CODEC_MP3) return false;
    ps_ptr<char> chBuff;
    chBuff.alloc(256, "chBuff");

    const uint8_t* p = InBuff.getReadPtr();

    // Lambda for simplification
    auto readID3Field = [&](ps_ptr<char>& field, const uint8_t* src, size_t len, const char* label = nullptr) {
        field.alloc(len + 1, "field");
        memcpy(field.get(), src, len);
        field[len] = '\0';
        latinToUTF8(field);
        if (field.strlen() > 0 && label) {
            field.insert(label, 0);
            info(*this, Audio::evt_id3data, "{}", field.get());
        }
    };

    if (InBuff.bufferFilled() == 128 && startsWith((const char*)p, "TAG")) {
        ps_ptr<char> title, artist, album, year, comment;

        readID3Field(title, p + 3, 30, "Title: ");
        readID3Field(artist, p + 33, 30, "Artist: ");
        readID3Field(album, p + 63, 30, "Album: ");
        readID3Field(year, p + 93, 4, "Year: ");
        readID3Field(comment, p + 97, 30, "Comment: ");

        uint8_t zeroByte = p[125];
        uint8_t track = p[126];
        uint8_t genre8 = p[127];

        info(*this, Audio::evt_info, zeroByte ? "ID3 version: 1" : "ID3 Version 1.1");

        if (zeroByte == 0) {
            sprintf(chBuff.get(), "Track Number: %d", track);
            info(*this, Audio::evt_id3data, "{}", chBuff.get());
        }

        if (genre8 < 192) {
            sprintf(chBuff.get(), "Genre: %d", genre8);
            info(*this, Audio::evt_id3data, "{}", chBuff.get());
        }

        return true;
    }

    if (InBuff.bufferFilled() == 227 && startsWith((const char*)p, "TAG+")) { // "TAG+" "can exist as an extension, does not overwrite" TAG"
        info(*this, Audio::evt_info, "ID3 version: 1 - Enhanced TAG");

        ps_ptr<char> title, artist, album, genre;

        readID3Field(title, p + 4, 60, "Title: ");
        readID3Field(artist, p + 64, 60, "Artist: ");
        readID3Field(album, p + 124, 60, "Album: ");
        readID3Field(genre, p + 185, 30, "Genre: ");

        // optional expansion: speed, start-time, end-time
        return true;
    }

    return false;
    // [1] https://en.wikipedia.org/wiki/List_of_ID3v1_Genres
    // [2] https://en.wikipedia.org/wiki/ID3#ID3v1_and_ID3v1.1[5]
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
// R450: 记忆播放/断流续播的跳转统一在这里执行。connecttohost/connecttoFS 只把
// 位置写进 m_resumeFilePos；newInBuffStart 要求 controlCounter==100 并且
// m_audioDataStart/m_audioDataSize 已知，所以必须等头解析完再跳——旧代码在
// processWebFile/LocalFile 第一帧就调，守卫必然挡回，记忆播放因此一直从头播。
bool Audio::applyResumeAfterHeader(int32_t *newPos, bool allowMidPlay) {
    if (m_resumeFilePos < 0) return false;
    // R490: 播放中快进复用本函数时放开 controlCounter==100 守卫（播放中该值
    // 恒为 M4A_OKAY=100 或 MP3 头解析完的 100，但放开通用于所有 mid-play 场景；
    // 真正的「头已就绪」由下面 m_audioDataStart/m_audioDataSize 判定保证）。
    if (m_controlCounter != 100 && !allowMidPlay) return false;
    if (!m_audioDataStart && !m_audioDataSize) return false;
    if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
    const int32_t saved = m_resumeFilePos;
    // R450: 不能在 newInBuffStart() 之前清 m_resumeFilePos——里面的
    // m4a_correctResumeFilePos()/wav_correctResumeFilePos() 做帧对齐时还要读它，
    // 提前清成 -1 会对齐到错误位置。等跳转算完（无论成败）再清。
    // 记忆播放(g_memSeekPos 注入)失败要回退起点从头播、不切集；断流续播
    // (g_autoReconnectByte 注入)失败仍走原来的 src=3 重试路径，保持 b441 行为。
    // R456: 来源在注入那一刻已捕获到 m_resumeIsMemory，这里只读该成员——原写法
    // 读全局 g_autoReconnectSrc，但 NetRadio 主任务会在 bitrate>0 && isRunning
    // 时把它清零，两个任务竞态会把断流续播误判成记忆播放而「从头播」。
    const bool softFail = m_resumeIsMemory;
    // R490: allowMidPlay 一并透传给 newInBuffStart 放开其内部 controlCounter 守卫。
    // softFail 仍由 m_resumeIsMemory 决定：播放中消费点按 m_dataMode 设置该成员
    // （本地失败回退起点；网络失败走 src=3 续播，都保持播放不切集）。
    const int32_t pos = newInBuffStart(saved, softFail, allowMidPlay);
    if (newPos) *newPos = pos;
    m_resumeFilePos = -1;                    // 只跳一次
    if (pos < 0) {
        AUDIO_LOG_WARN("R450 resume jump failed at {} -> start at 0",
                       (unsigned long)saved);
        return false;
    }
    // R410: 用实际跳转后的字节位置还原进度换算基准，避免进度条从 0 开始。
    if (m_audioDataSize > 0 && pos >= (int32_t)m_audioDataStart)
        m_samples_since_start = (float)get_total_samples_in_file() *
            ((float)(pos - m_audioDataStart) / (float)m_audioDataSize);
    m_f_haveNewFilePos = true;
    m_f_allDataReceived = false;
    return true;
}
// ————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::newInBuffStart(int32_t resumeFilePos, bool softFail, bool allowMidPlay) {
    int32_t  offset;
    int32_t  bw;
    uint32_t buffFillValue;
    // R647 审查修复（H1b）：预读暂存缓冲（声明在函数顶，避免 goto 跨初始化）；
    // 15 秒网络预读移出解码临界区后先读到这里，拿锁后再提交进 InBuff。
    uint8_t* tmpBuff = nullptr;

    // R490: 播放中快进复用本函数时放开 controlCounter==100 守卫
    if (m_controlCounter != 100 && !allowMidPlay) {
        AUDIO_LOG_WARN("timeOffset not possible (1)");
        return -1;
    }
    if (m_resumeFilePos >= (int32_t)m_audioDataStart + m_audioDataSize) {
        AUDIO_LOG_WARN("timeOffset not possible (2)");
        return -1;
    }
    if ((m_codec == CODEC_M4A) && !m_stsz_position) {
        AUDIO_LOG_WARN("timeOffset not possible (3)");
        return -1;
    }

    if (resumeFilePos < (int32_t)m_audioDataStart) resumeFilePos = m_audioDataStart; // keep resumeFilePos within the audio data
    // R448: 续播读块 65535→32768 字节。原来一次要读满 64KB 才能做 codec 对齐，
    // 慢源单路连接实测仅 ~16KB/s，3 秒只能读 ~48KB → 读不满 → goto fail → 从头播。
    // 减半到 32KB 后，配合读超时放宽（见下 3000→8000ms），只需 ~4KB/s 即可完成
    // 续播预读，远低于实测单路吞吐；仍 > getMaxBlockSize（帧大小约 1KB），对齐安全。
    // R694(2026-12-15)：直播电台约每 10.5 秒被源站断一次、重连后靠本预读顶住
    // 解码。32KB 在 192kbps 下仅 ≈1.4 秒存量，重连握手那一下会抽空→「卡一下」。
    // R695(2026-12-15)：按流类型分级——阿龙要求按 320k/400k 电台流畅播放加缓冲：
    //   ① 网络电台直播流(isStream)：48KB→128KB。320kbps≈3.2s、400kbps≈2.6s 存量，
    //      直播源实测 ~25KB/s、15s 超时读满约 5s，充足；顶住重连握手空档。
    //   ② 播客/网盘文件(isFile)：恢复 32KB 原值——这类走慢连接（曾实测 8s 仅 17KB），
    //      读不满会 goto fail 从头播，加大反而有害；故博客/网盘完全不受本次改动影响。
    // 只动这一个预读块，不动 R681 取流水位/连接/变频/钩子；tmpBuff 临时 PSRAM
    // 用完即 free，零新增常驻堆。
    const uint32_t preReadTarget = isStream() ? 131072u : 32768u;
    buffFillValue = std::min<uint32_t>(m_audioDataStart + m_audioDataSize - resumeFilePos, preReadTarget);
    AUDIO_LOG_DEBUG("new InBuff start at m_resumeFilePos {}, m_audioDataStart {}, buffFillValue {}", m_resumeFilePos, m_audioDataStart, buffFillValue);
    if (buffFillValue < InBuff.getMaxBlockSize()) {
        AUDIO_LOG_WARN("timeOffset not possible (4)");
        return -1;
    }

    // --- enter critical area (R647 restructured) -----------------------
    // R647 审查修复（H1b）：原实现把 seek + 15 秒网络预读整个放进解码临界区：
    // ① xSemaphoreTake 不检查返回值（超时照闯入）；② 持锁网络读最长 15s，
    // 期间 netRadioTask 的 stopSong() 1000ms 等锁超时被迫走「跳过清理」分支
    // （停播丢失）。改为三段式：锁内置 m_f_lockInBuffer 挡住 audioTask 消费
    // → 放锁做 seek+网络预读（读进 PSRAM 暂存 tmpBuff）→ 重新拿锁提交 InBuff
    // 并做解码对齐。m_f_lockInBuffer 全程为 true，playAudioData 见它即跳过。
    if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(1000)) != pdTRUE) {
        AUDIO_LOG_WARN("R647 newInBuffStart: decode mutex busy -> fail");
        goto fail;
    }
    m_f_lockInBuffer = true;
    m_f_allDataReceived = false; // ------- prepare InBuff ------
    xSemaphoreGive(mutex_audioTaskIsDecoding);

    // R451: 原来完全忽略 seek 返回值。Range 真失败时（m_f_acceptRanges=false、
    // 206 校验失败、连接重试失败）代码会从旧位置继续读满 32KB 却按 resumeFilePos
    // 记读指针和进度基准 —— 正是"时间到了、内容没到"。这里失败直接走 fail：
    // 记忆播放回退起点从头播，断流续播走原 src=3 重试链，绝不假跳。
    if (audioFileSeek(resumeFilePos) < 0) {
        AUDIO_LOG_WARN("R451 resume seek failed at {}", (unsigned long)resumeFilePos);
        goto fail;
    }

    // R448/R457: 续播预读超时 3000→8000→15000ms。实测（2026-12-08 播客断流）
    // 头阶段只有 2 路 + 串行建连接占 CPU/堆时，8 秒只读到 17KB < 32KB → goto fail
    // → src=3 重试链 5 次全败 → IDLE「未在播放」。R457 已让头阶段一次派满 5 路，
    // 吞吐翻倍；这里再把窗口放宽到 15s，给慢源/低堆期留足余量，15s 仍远小于
    // g_autoReconnect 的 90s 兜底。R647：预读移出临界区读进 PSRAM 暂存，
    // 解码锁只在提交阶段短暂持有；失败 stopSong 走 ownMutex 路径不会死锁。
    tmpBuff = (uint8_t *)ps_malloc(buffFillValue);
    if (!tmpBuff) {
        AUDIO_LOG_WARN("R647 resume pre-read alloc failed ({})", (unsigned long)buffFillValue);
        goto fail;
    }
    bw = audioFileRead(tmpBuff, buffFillValue, 15000);
    if (bw != buffFillValue) goto fail;   // tmpBuff 由 fail 统一归还

    if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(1000)) != pdTRUE) {
        AUDIO_LOG_WARN("R647 newInBuffStart: decode mutex busy (2) -> fail");
        goto fail;
    }
    InBuff.reset();
    memcpy(InBuff.getWritePtr(), tmpBuff, (size_t)bw);
    free(tmpBuff);
    tmpBuff = nullptr;
    InBuff.bytesWritten(bw);

    switch (m_codec) {
        case CODEC_M4A: offset = m4a_correctResumeFilePos(); break;    //
        case CODEC_WAV: offset = wav_correctResumeFilePos(); break;    // WAV have 4-Byte-Boundaries
        case CODEC_MP3: offset = mp3_correctResumeFilePos(); break;    //
        case CODEC_FLAC: offset = flac_correctResumeFilePos(); break;  //
        case CODEC_VORBIS: offset = ogg_correctResumeFilePos(); break; // next OggS
        case CODEC_OPUS: offset = ogg_correctResumeFilePos(); break;   // next OggS
        default: offset = -1; break;                                   // unknoen coec
    }
    AUDIO_LOG_DEBUG("offset {}, readSpace {}", offset, InBuff.readSpace());

    if (offset >= 0) {
        m_decoder->clear();
        InBuff.bytesWasRead(offset);
        m_audioDataReadPtr = (resumeFilePos + offset) - m_audioDataStart;
        m_f_lockInBuffer = false;
        xSemaphoreGive(mutex_audioTaskIsDecoding);
        return resumeFilePos + offset;
    }
    xSemaphoreGive(mutex_audioTaskIsDecoding);

fail:
    // R647（H1b）：到达 fail 时解码锁必不在手（各分支已自行释放/从未持有）；
    // 预读暂存统一在此归还；softFail 兑底同样在锁外网络读。
    if (tmpBuff) { free(tmpBuff); tmpBuff = nullptr; }
    AUDIO_LOG_ERROR("timeOffset not possible (3)");
    // R450: 记忆播放的头后跳转失败不能 stopSong——那会被 NetRadio 当成歌播完
    // 直接切下一集，也不能打断流标志（会无限重连）。回退到音频数据起点重读
    // 一段缓冲，本集从头正常播，这是「低于提前量从头播」以外的兑底。
    if (softFail) {
        audioFileSeek(m_audioDataStart);
        // R647：InBuff 提交与解码状态清理重新拿锁；8 秒兑底预读读进 PSRAM 暂存。
        if (xSemaphoreTake(mutex_audioTaskIsDecoding, pdMS_TO_TICKS(1000)) == pdTRUE) {
            InBuff.reset();
            m_audioDataReadPtr = 0;              // 回退到音频起点：读指针同步归零
            if (m_decoder) m_decoder->clear();  // 丢掉跳转预读残留的解码状态
            const uint32_t want = m_audioDataSize ? std::min<uint32_t>(m_audioDataSize, 32768u) : 32768u;
            uint8_t *fb = (uint8_t *)ps_malloc(want);
            if (fb) {
                const uint32_t got = audioFileRead(fb, want, 8000);
                if (got) {
                    memcpy(InBuff.getWritePtr(), fb, (size_t)got);
                    InBuff.bytesWritten(got);
                }
                free(fb);
            }
            xSemaphoreGive(mutex_audioTaskIsDecoding);
        }
        m_f_lockInBuffer = false;
        g_autoReconnectByte = 0;
        g_autoReconnectSrc  = 0;
        return -1;
    }

    // R398(b403): 续播 seek 时读 65535 字节超时（慢源/连接瞬断）到这里。
    // 原来直接 stopSong() 让 m_f_running=false，NetRadio 的「!isRunning 即播完」
    // 会把这次中途读失败当成歌播完 → pod EOF 切下一集 → 进度归零。
    // 这里在停流前保存「要续播的字节位置」并打上标志（src=3），NetRadio 见标志
    // 就不当播完、改走续播重连，做到「从哪停从哪接」，不切集不归零。
    if (m_f_stream && resumeFilePos > 2) {
        g_autoReconnectByte = resumeFilePos;
        g_autoReconnectSrc  = 3;
        g_autoReconnectMs   = millis();
    }
    m_f_lockInBuffer = false;
    stopSong();
    return -1;
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
boolean Audio::streamDetection(uint32_t bytesAvail) {

    if (InBuff.bufferFilled() < InBuff.getMaxBlockSize()) {
        if (m_sdet.cnt_slow == 0) { m_sdet.tmr_slow = millis(); }
        m_sdet.cnt_slow++;
    } else {
        m_sdet.cnt_slow = 0;
        m_sdet.cnt_lost = 0;
    }

    // Low buffer for 2 seconds?
    if (m_sdet.cnt_slow && m_sdet.tmr_slow + 2000 < millis()) {

        m_sdet.tmr_slow = millis();

        info(*this, Audio::evt_info, "slow stream");

        m_sdet.cnt_slow = 0;
        m_sdet.cnt_lost++;
    }

    // If bytes are still arriving the stream is NOT lost.
    if (bytesAvail) { m_sdet.cnt_lost = 0; }

    // buffer sufficiently full
    if (InBuff.bufferFilled() > InBuff.getMaxBlockSize() * 2) { return true; }

    // Só depois de vários períodos realmente sem áudio
    // consideramos o stream perdido.
    if (m_sdet.cnt_lost >= 5) {

        // R377(b401): 库内部自动重连前保存进度，供 NetRadio 续播，避免归零从头播
        if (m_f_stream && m_audioCurrentTime > 2) {
            g_autoReconnectByte = getAudioFilePosition();
            g_autoReconnectSrc  = 2;
            g_autoReconnectMs   = millis();
        }
        info(*this, Audio::evt_info, "Stream lost -> reconnect");

        connecttohost(m_lastHost.get());

        m_sdet.cnt_slow = 0;
        m_sdet.cnt_lost = 0;

        return false;
    }

    return false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
uint32_t Audio::m4a_correctResumeFilePos() {
    // In order to jump within an m4a file, the exact beginning of an aac block must be found. Since m4a cannot be
    // streamed, i.e. there is no syncword, an imprecise jump can lead to a crash.

    if (!m_stsz_position) return m_audioDataStart; // guard

    typedef union {
        uint8_t  u8[4];
        uint32_t u32;
    } tu;
    tu uu = {};

    uint32_t i = 0, pos = m_audioDataStart;
    uint32_t filePtr = m_audioFilePosition;
    bool     found = false;
    audioFileSeek(m_stsz_position, m_stsz_numEntries * 4);

    auto read_next = [&]() -> int {
        int r = 0;
        int cnt = 0;
        while (true) {
            r = audioFileRead();
            if (r >= 0) break;
            vTaskDelay(10);
            cnt++;
            if (cnt > 300) {
                AUDIO_LOG_ERROR("timeout");
                break;
            }
        }
        return r;
    };

    while (i < m_stsz_numEntries) {
        i++;
        uu.u8[3] = read_next();
        uu.u8[2] = read_next();
        uu.u8[1] = read_next();
        uu.u8[0] = read_next();

        pos += uu.u32;
        if (pos >= m_resumeFilePos) {
            found = true;
            break;
        }
    }
    if (!found) return -1; // not found

    audioFileSeek(filePtr);       // restore file pointer
    return pos - m_resumeFilePos; // return the number of bytes to jump
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int32_t Audio::ogg_correctResumeFilePos() {
    // The starting point is the next OggS magic word
    if (InBuff.bufferFilled() < UINT16_MAX) return -1;
    vTaskDelay(1);
    // // AUDIO_LOG_INFO("in_resumeFilePos {}", resumeFilePos);

    auto find_sync_word = [&](uint8_t* pos, uint32_t av) -> int {
        int steps = 0;
        while (av--) {
            if (pos[steps] == 'O') {
                if (pos[steps + 1] == 'g') {
                    if (pos[steps + 2] == 'g') {
                        if (pos[steps + 3] == 'S') { // Check for the second part of magic word
                            return steps;            // Magic word found, return the number of steps
                        }
                    }
                }
            }
            steps++;
        }
        return -1; // Return -1 if OggS magic word is not found
    };

    uint8_t* readPtr = InBuff.getReadPtr();
    size_t   av = InBuff.readSpace();
    int32_t  steps = 0;

    if (av < InBuff.getMaxBlockSize()) return -1; // guard

    steps = find_sync_word(readPtr, av);
    if (steps == -1) return -1;
    return steps; // Return the number of steps to the sync word
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int32_t Audio::flac_correctResumeFilePos() {
    uint8_t* p = InBuff.getReadPtr();
    size_t   av = InBuff.readSpace();

    if (av < 32) return -1; // sicher gehen

    auto utf8_length = [&](uint8_t first) -> int {
        if ((first & 0x80) == 0x00) return 1; // 0xxxxxxx
        if ((first & 0xE0) == 0xC0) return 2; // 110xxxxx
        if ((first & 0xF0) == 0xE0) return 3; // 1110xxxx
        if ((first & 0xF8) == 0xF0) return 4; // 11110xxx
        if ((first & 0xFC) == 0xF8) return 5; // 111110xx
        if ((first & 0xFE) == 0xFC) return 6; // 1111110x
        if (first == 0xFE) return 7;          // 11111110
        return -1;                            // invalid UTF-8
    };

    // FLAC CRC-8
    auto crc8_update = [](uint8_t crc, uint8_t data) -> uint8_t {
        crc ^= data;
        for (int i = 0; i < 8; ++i) {
            if (crc & 0x80)
                crc = (crc << 1) ^ 0x07;
            else
                crc <<= 1;
        }
        return crc;
    };

    for (size_t i = 0; i + 14 < av; ++i) {
        // 14-Bit-Sync: 0xFFF8 oder 0xFFF9 (last 2 Bits variable!)
        uint8_t b0 = p[i + 0]; // 11111111  sync
        uint8_t b1 = p[i + 1]; // 111111rb  sync         r-reserved    b-blocking strategy
        if (b0 != 0xFF) continue;
        if ((b1 & 0xFE) != 0xF8) continue;

        uint8_t b2 = p[i + 2]; // bbbbssss   b-blocksize   s samplerate
        uint8_t blocksize_code = (b2 & 0xF0) >> 4;
        uint8_t samplerate_code = (b2 & 0x0F);

        uint8_t b3 = p[i + 3]; // ccccsssr   c-channel assignment, s sample size, r reserved
        uint8_t channel_assign = (b3 & 0xF0) >> 4;
        uint8_t bps_code = (b3 & 0x0E) >> 1; // bits per sample
        uint8_t reserved_bit = b3 & 0x01;    // has to be 0

        if (reserved_bit != 0) continue;
        if (channel_assign >= 11) continue; // 11-15 reserved
        if (bps_code == 0x07) continue;     // reserved

        size_t pos = i + 4; // first byte of UTF8
        int    len = utf8_length(p[pos]);
        if (len < 1 || pos + len >= av) continue; // invalid/incomplete header

        size_t crc_end = pos + len; // this is where the CRC byte lives

        AUDIO_LOG_DEBUG("samplerate_code {}, bps_code {} channel_assign {}, reserved_bit {}", samplerate_code, bps_code, channel_assign, reserved_bit);
        AUDIO_LOG_DEBUG("b0 {}, b1 {}, b2 {}, b3 {}", b0, b1, b2, b3);

        uint8_t crc = 0;
        for (size_t k = i; k < crc_end; ++k) crc = crc8_update(crc, p[k]);

        if (crc != p[crc_end]) continue;

        // === When we get here: 99.9999% certain it’s a real frame ===
        AUDIO_LOG_DEBUG(">>> REAL FLAC-FRAME found at offset {}", i);
        return (int32_t)i;
    }

    return -1; // No frame found in the first 64 KB
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int32_t Audio::mp3_correctResumeFilePos() {

    int32_t  steps = 0;
    int32_t  sumSteps = 0;
    uint8_t* pos = InBuff.getReadPtr();
    size_t   av = InBuff.readSpace();

    if (av < InBuff.getMaxBlockSize()) return -1; // guard

    while (true) {
        steps = m_decoder->findSyncWord(pos, av);
        if (steps == 0) break;
        if (steps == -1) return -1;
        pos += steps;
        sumSteps += steps;
    }
    // AUDIO_LOG_INFO("found sync word at {}  sync1 = 0x{:02X}, sync2 = 0x{;02X}", readPtr - pos, *readPtr, *(readPtr + 1));
    return sumSteps; // return the position of the first byte of the frame
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
int32_t Audio::wav_correctResumeFilePos() {
    int32_t pos = m_resumeFilePos;
    uint8_t offset = 0;
    ;
    // WAV must be on 4 byte limit
    while (pos % 4 != 0) {
        offset++;
        pos++;
    }
    if (pos >= m_audioDataStart + m_audioDataSize) return 0;
    return offset;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————-
uint8_t Audio::determineCodec(uint8_t presumed_codec) {
    if (presumed_codec == CODEC_OGG) {
        // if we have contentType == application/ogg; codec cn be OPUS, FLAC or VORBIS
        // let's have a look, what it is
        uint8_t res = CODEC_NONE;
        int     idx = -1;
        idx = specialIndexOf(InBuff.getReadPtr(), "OggS", 127);
        AUDIO_LOG_DEBUG("idx {}", idx);
        if (idx == 0) {
            idx = specialIndexOf(InBuff.getReadPtr(), "OpusHead", 127);
            if (idx >= 28) { res = CODEC_OPUS; }
            idx = specialIndexOf(InBuff.getReadPtr(), "fLaC", 127);
            if (idx >= 28) { res = CODEC_FLAC; }
            idx = specialIndexOf(InBuff.getReadPtr(), "vorbis", 127);
            if (idx >= 28) { res = CODEC_VORBIS; }

            if (isFile()) { m_lastGranulePosition = getLastGranulePosition(res); } // VORBIS or OPUS only
            AUDIO_LOG_DEBUG("lastGranulePosition {}", m_lastGranulePosition);
        }
        return res;
    }

    // R732-P3（只读取证）：HLS/TS 直接沿用 presumed_codec，不做任何字节嗅探。
    // 若此值来自猜测（M3U8 文本/Content-Type）而非码流本身，就是"不能自动适配格式"的入口。
    if (m_playlistFormat == FORMAT_M3U8) {
        AUDIO_LOG_WARN("R732-P3 HLS skip-sniff: presumed={} m3u8Codec={} codec={}",
                       (int)presumed_codec, (int)m_m3u8Codec, (int)m_codec);
        return presumed_codec; // HLS or TS, nothing todo
    }
    if (m_streamType != ST_WEBSTREAM) return presumed_codec;    // is webfile, nothing todo

    if (presumed_codec == CODEC_AAC || presumed_codec == CODEC_MP3) { // only webstream, is AAC or MP3?
        uint8_t* data = InBuff.getReadPtr();
        uint8_t  b0 = data[0];
        uint8_t  b1 = data[1];
        int8_t   mimeType = CODEC_NONE;
        if (b0 == 0xFF && (b1 & 0xF6) == 0xF0) { // AAC ADTS
            mimeType = CODEC_AAC;
        }

        else if (b0 == 0x56 && (b1 & 0xE0) == 0xE0) { // AAC LATM
            mimeType = CODEC_AAC;
        }

        else if (b0 == 0xFF && (b1 & 0xE0) == 0xE0) { // MP3
            uint8_t layer = (b1 >> 1) & 0x03;
            if (layer != 0) { // layer must not be "reserved".
                mimeType = CODEC_MP3;
            }
        }

        if (presumed_codec == mimeType) return presumed_codec;
        if (mimeType == CODEC_NONE) return presumed_codec; // is not AAC or MP3
        info(*this, Audio::evt_info, "contentType is {}, but {} found", codecname[presumed_codec], codecname[mimeType]);
        return mimeType;
    }

    return presumed_codec; // all other (native FLAC or WAV)
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
const char* Audio::getVersion() {
    trim(audioI2SVers);
    return audioI2SVers + 8;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::get_info() {

    bool any = false;
    while (true) {
        // Pull one item out of the queue while holding the lock, then release
        // the lock before invoking the callback. audio_info_callback() may call
        // back into the Audio API (e.g. connecttohost() from an Audio::evt_eof handler),
        // which in turn calls info()/enqueueInfo() and needs to lock mutex_info
        // again. Holding the lock across the callback would deadlock (mutex_info
        // is a plain std::mutex, not recursive).
        audiolib::InfoItem item;
        {
            std::lock_guard<std::mutex> lock(mutex_info);
            if (m_info_queue.queue.empty()) break;
            item = std::move(m_info_queue.queue.front());
            m_info_queue.queue.pop_front();
        }
        any = true;

        msg_t        i = {0};
        ps_ptr<char> msg = item.msg;
        i.msg = msg.c_get();
        i.e = (event_t)item.e;
        ps_ptr<char> evtstr = item.s;
        i.s = evtstr.c_get();
        i.arg1 = item.arg1;
        i.arg2 = item.arg2;
        i.i2s_num = m_i2s_items.i2s_num;
        i.vec1 = item.vec1;
        i.vec2 = item.vec2;

        audio_info_callback(i);
    }
    return any;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void Audio::trim(char* str) {
    char* start = str; // keep the original pointer
    char* end;
    while (isspace((unsigned char)*start)) start++; // find the first non-space character

    if (*start == 0) { // all characters were spaces
        str[0] = '\0'; // return a empty string
        return;
    }

    end = start + strlen(start) - 1; // find the end of the string

    while (end > start && isspace((unsigned char)*end)) end--;
    end[1] = '\0'; // Null-terminate the string after the last non-space character

    // Move the trimmed string to the beginning of the memory area
    memmove(str, start, strlen(start) + 1); // +1 for '\0'
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::startsWith(const char* base, const char* str) {
    // fb
    char c;
    while ((c = *str++) != '\0')
        if (c != *base++) return false;
    return true;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::indexOf(const char* base, const char* str, int startIndex) {
    // fbi
    const char* p = base;
    for (; startIndex > 0; startIndex--)
        if (*p++ == '\0') return -1;
    char* pos = strstr(p, str);
    if (pos == nullptr) return -1;
    return pos - base;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::indexOf(const char* base, char ch, int startIndex) {
    // fb
    const char* p = base;
    for (; startIndex > 0; startIndex--)
        if (*p++ == '\0') return -1;
    char* pos = strchr(p, ch);
    if (pos == nullptr) return -1;
    return pos - base;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int Audio::specialIndexOf(uint8_t* base, const char* str, int baselen, bool exact) {
    int result = 0;                       // seek for str in buffer or in header up to baselen, not nullterninated
    if (strlen(str) > baselen) return -1; // if exact == true seekstr in buffer must have "\0" at the end
    for (int i = 0; i < baselen - strlen(str); i++) {
        result = i;
        for (int j = 0; j < strlen(str) + exact; j++) {
            if (*(base + i + j) != *(str + j)) {
                result = -1;
                break;
            }
        }
        if (result >= 0) break;
    }
    return result;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t Audio::min3(int32_t a, int32_t b, int32_t c) {
    uint32_t min_val = a;
    if (b < min_val) min_val = b;
    if (c < min_val) min_val = c;
    return min_val;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
//  some other functions
uint64_t Audio::bigEndian(uint8_t* base, uint8_t numBytes, uint8_t shiftLeft) {
    uint64_t result = 0; // Use uint64_t for greater caching
    if (numBytes < 1 || numBytes > 8) return 0;
    for (int i = 0; i < numBytes; i++) {
        result |= (uint64_t)(*(base + i)) << ((numBytes - i - 1) * shiftLeft); // Make sure the calculation is done correctly
    }
    if (result > SIZE_MAX) {
        log_e("range overflow");
        return 0;
    }
    return result;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool Audio::b64encode(const char* source, uint16_t sourceLength, char* dest) {
    size_t size = base64_encode_expected_len(sourceLength) + 1;
    // R220（阿龙长期规矩）：临时缓冲也走 PSRAM，内部堆一点不沾。
    char*  buffer = (char*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer) {
        base64_encodestate _state;
        base64_init_encodestate(&_state);
        int len = base64_encode_block(&source[0], sourceLength, &buffer[0], &_state);
        base64_encode_blockend((buffer + len), &_state);
        memcpy(dest, buffer, strlen(buffer));
        dest[strlen(buffer)] = '\0';
        free(buffer);
        return true;
    }
    return false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
ps_ptr<char> Audio::urlencode(const char* str, bool spacesOnly) {
    if (!str) { return {}; } // Enter is zero

    // Reserve memory for the result (3x the length of the input string, worst-case)
    size_t       inputLength = strlen(str);
    size_t       bufferSize = inputLength * 3 + 1; // Worst-case-Szenario
    ps_ptr<char> encoded;
    encoded.alloc(bufferSize, "encoded");
    if (!encoded.valid()) { return {}; } // memory allocation failed

    const char* p_input = str;               // Copy of the input pointer
    char*       p_encoded = encoded.get();   // pointer of the output buffer
    size_t      remainingSpace = bufferSize; // remaining space in the output buffer

    while (*p_input) {
        if (isalnum((unsigned char)*p_input)) {
            // adopt alphanumeric characters directly
            if (remainingSpace > 1) {
                *p_encoded++ = *p_input;
                remainingSpace--;
            } else {
                return {}; // security check failed
            }
        } else if (spacesOnly && *p_input != 0x20) {
            // Nur Leerzeichen nicht kodieren
            if (remainingSpace > 1) {
                *p_encoded++ = *p_input;
                remainingSpace--;
            } else {
                return {}; // security check failed
            }
        } else {
            // encode unsafe characters as '%XX'
            if (remainingSpace > 3) {
                int written = snprintf(p_encoded, remainingSpace, "%%%02X", (unsigned char)*p_input);
                if (written < 0 || written >= (int)remainingSpace) {
                    return {}; // error writing to buffer
                }
                p_encoded += written;
                remainingSpace -= written;
            } else {
                return {}; // security check failed
            }
        }
        p_input++;
    }

    // Null-terminieren
    if (remainingSpace > 0) {
        *p_encoded = '\0';
    } else {
        return {}; // security check failed
    }
    encoded.shrink_to_fit();
    return encoded;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// separate task for decoding and outputting the data. 'playAudioData()' is started periodically and fetches the data from the InBuffer. This ensures
// that the I2S-DMA is always sufficiently filled, even if the Arduino 'loop' is stuck.
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————

void Audio::setAudioTaskCore(uint8_t coreID) { // Recommendation:If the ARDUINO RUNNING CORE is 1, the audio task should be core 0 or vice versa
    if (coreID > 1) return;
    stopAudioTask();
    xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ);
    m_audioTaskCoreId = coreID;
    xSemaphoreGive(mutex_audioTask);
    startAudioTask();
}

void Audio::startAudioTask() {
    if (m_f_audioTaskIsRunning) {
        AUDIO_LOG_DEBUG("audio task is already running.");
        return;
    }
    AUDIO_LOG_INFO("start audio task.");
    m_f_audioTaskIsRunning = true;

    m_audioTaskHandle = xTaskCreateStaticPinnedToCore(&Audio::audioTaskWrapper, /* Function to implement the task */
                                                      "PeriodicTask",           /* Name of the task */
                                                      AUDIO_STACK_SIZE,         /* Stack size in words */
                                                      this,                     /* Task input parameter */
                                                      5,                        /* Priority of the task */
                                                      xAudioStack,              /* Task stack */
                                                      &xAudioTaskBuffer,        /* Memory for the task's control block */
                                                      m_audioTaskCoreId         /* Core where the task should run */
    );
}

uint32_t Audio::getStackHighWaterMark() {
    if (!m_audioTaskHandle) return 0;
    return (uint32_t)uxTaskGetStackHighWaterMark(m_audioTaskHandle);
}

void Audio::stopAudioTask() {
    if (!m_f_audioTaskIsRunning) {
        AUDIO_LOG_DEBUG("audio task is not running.");
        return;
    }
    AUDIO_LOG_INFO("stop audio task.");
    // R526（代码审查 M1）：原实现从调用者任务直接 vTaskDelete 固定在另一核的
    // 音频任务，而 audioTask() 末尾又会 vTaskDelete(nullptr) 自删，存在双重删除
    // 与静态 TCB(xAudioTaskBuffer) 立即被复用破坏 Idle 终止链表的风险。改为：
    // 只置运行标志，由音频任务自己在退出前置句柄为 null 并自删；这里最多等
    // 200ms，仅在超时（任务未响应）时才兜底强制删除。
    m_f_audioTaskIsRunning = false;
    // R647 审查修复（L9）：注释承诺「最多等 200ms」而原实现 20×1tick=20ms 相差
    // 10 倍；改为每轮等 10ms、共 20 轮 = 最多 200ms，与注释一致。
    for (int waited = 0; waited < 20 && m_audioTaskHandle != nullptr; ++waited)
        vTaskDelay(pdMS_TO_TICKS(10));         // 最多 200ms 等音频任务自删
    xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ);
    if (m_audioTaskHandle != nullptr) {
        // 兜底：任务未在窗口内自删（异常卡住），才强制删除。
        TaskHandle_t h = m_audioTaskHandle;
        m_audioTaskHandle = nullptr;
        vTaskDelete(h);
    }
    xSemaphoreGive(mutex_audioTask);
}

void Audio::audioTaskWrapper(void* param) {
    Audio* audioRunner = static_cast<Audio*>(param);
    audioRunner->audioTask();
}

void Audio::audioTask() {
    while (m_f_audioTaskIsRunning) {
        vTaskDelay(1 / portTICK_PERIOD_MS); // periodically every x ms
        if (m_f_I2S_init) performAudioTask();
    }
    // R526: 自删前先把自己的句柄清 null，通知 stopAudioTask 已安全退出，
    // 避免它再跨核强制删除（双重删除/静态 TCB 复用风险）。
    xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ);
    if (m_audioTaskHandle == xTaskGetCurrentTaskHandle())
        m_audioTaskHandle = nullptr;
    xSemaphoreGive(mutex_audioTask);
    vTaskDelete(nullptr); // Delete this task
}

void Audio::performAudioTask() {
    int32_t dummy[2] = {0};
    if (m_decoder) {
        xSemaphoreTake(mutex_audioTask, 0.3 * configTICK_RATE_HZ);
        playAudioData();
        xSemaphoreGive(mutex_audioTask);
        // R647 审查修复（M3）：decodeError 在解码临界区内只置 m_f_restartPending，
        // 真正的重连（connecttohost 含 DNS+TCP/TLS 握手，慢时 20s）移到这里执行
        // ——此刻解码锁已释放，netRadioTask 的 stopSong()/换台不再被长持锁钉死。
        if (m_f_restartPending) {
            m_f_restartPending = false;
            connecttohost(m_lastHost.get());
        }
        gain_ramp();
        // fade_out_levels(false);
        return;
    } else {
        gain_ramp();
        if (SamplesBuff.bufferFilled()) {
            playChunk();
        } else {
            if (settings.VU_LEVEL) calculateVUlevel(dummy, 0);  // fade out
            if (settings.SPECTRUM) calculateSpectrum(dummy, 0); // fade out
        }
        vTaskDelay(50);
        return;
    }
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t Audio::getHighWatermark() {
    UBaseType_t highWaterMark = uxTaskGetStackHighWaterMark(m_audioTaskHandle);
    return highWaterMark; // bytes (R647 审查修复 L10 同款：ESP-IDF StackType_t = uint8_t)
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
