/*
 * Audio.h
 *
 */

#pragma once
#pragma GCC optimize("Ofast")
#include "audiolib_structs.hpp"
#include "buffers.hpp"
#include "esp_arduino_version.h"
#include "esp_dsp.h"
#include "peripherial/bluetooth.h"
#include "psram_unique_ptr.hpp"
#include <Arduino.h>
#include <FFat.h>
#include <FS.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <SD.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <atomic>
#include <charconv>
#include <codecvt>
#include <deque>
#include <driver/i2s_std.h>
#include <esp32-hal-log.h>
#include <functional>
#include <libb64/cencode.h>
#include <locale>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#ifndef I2S_GPIO_UNUSED
    #define I2S_GPIO_UNUSED -1 // = I2S_PIN_NO_CHANGE in IDF < 5
#endif

extern __attribute__((weak)) void audio_process_raw_samples(int32_t* outBuff, int16_t validSamples);            // before volume, gain and equalizer, record audiodata
extern __attribute__((weak)) void audio_process_i2s(int32_t* outBuff, int16_t validSamples, bool* continueI2S); // after volume, gain and equalizer, send via BT
extern char                       audioI2SVers[];
class Decoder; // prototype

//----------------------------------------------------------------------------------------------------------------------

class Audio {
  private:
    AudioBuffer InBuff; // instance of input buffer
    RingBuffer  SamplesBuff;
    BT_Source   bt_source;

  public:
    Audio(uint8_t i2sPort = I2S_NUM_0);
    ~Audio();
    std::mutex mutex_info; // mutex_info as member

    // Audio event type descriptions
    static constexpr std::array<const char*, 17> eventStr = {
        "info",            // evt_info
        "id3data",         // evt_id3data
        "eof",             // evt_eof
        "station_name",    // evt_name
        "icy_description", // evt_icydescription
        "streamtitle",     // evt_streamtitle
        "bitrate (b/s)",   // evt_bitrate
        "icy_url",         // evt_icyurl
        "icy_logo",        // evt_icylogo
        "genre",           // evt_genre
        "lasthost",        // evt_lasthost
        "cover_image",     // evt_image
        "lyrics",          // evt_lyrics
        "log",             // evt_log
        "VU",              // evt_vu
        "BANDS",           // evt_spectrum
        "BT",              // evt_bt
    };

    typedef enum {
        evt_info = 0,
        evt_id3data,
        evt_eof,
        evt_name,
        evt_icydescription,
        evt_streamtitle,
        evt_bitrate,
        evt_icyurl,
        evt_icylogo,
        evt_genre,
        evt_lasthost,
        evt_image,
        evt_lyrics,
        evt_log,
        evt_vu,
        evt_spectrum,
        evt_bt,
    } event_t;

    typedef struct _msg { // used in info(audio_info_callback());
        const char*           msg = nullptr;
        const char*           s = nullptr;
        event_t               e = (event_t)0; // event type
        int32_t               i2s_num = 0;
        int32_t               arg1 = 0;
        int32_t               arg2 = 0;
        std::vector<uint32_t> vec1 = {}; // apic [pos, len, pos, len, pos, len, ....]
        std::vector<uint32_t> vec2 = {};
    } msg_t;
    inline static std::function<void(msg_t i)> audio_info_callback;
    using VolumeCurveFn = std::function<float(float t)>;
    // -------------------------------------------------------------------
    typedef enum : uint32_t { SR_ORIGIN = 0, SR_44100 = 44100, SR_48000 = 48000 } OutputSR_t;

    bool             openai_speech(const char* api_key, const char* model, const char* input, const char* instructions, const char* voice, const char* response_format, const char* speed);
    audiolib::hwoe_t dismantle_host(const char* host);
    bool             connecttohost(const char* host, const char* user = nullptr, const char* pwd = nullptr);
    bool             connecttospeech(const char* speech, const char* lang);
    bool             connecttoFS(fs::FS& fs, const char* path, int32_t fileStartTime = -1);
    void             setConnectionTimeout(uint16_t timeout_ms, uint16_t timeout_ms_ssl);
    // R152: 自定义 HTTP User-Agent。有些 WebDAV 服务端（如数据胶囊）按客户端
    // 类型放行，默认的 Mozilla UA 会被 403「Client type mismatch」拒掉；
    // 传空串恢复默认。只影响本库自己发的请求，对普通电台流无副作用。
    void             setHttpUserAgent(const char* ua);
    void             setInsecure();
    void             setCACert(const char* rootCA);
    // R394: 音频流经注入的取流钩子。库本身不依赖具体实现，由 sketch 注入
    // 「打开 / 关闭」回调；openFn 返回 nullptr 表示该 host 走库内原生直连。
    using StreamOpenFn  = NetworkClient* (*)(const char* host, uint16_t port, bool ssl);
    using StreamCloseFn = void (*)(NetworkClient* client);
    static void      setStreamHooks(StreamOpenFn openFn, StreamCloseFn closeFn);
    // Last TLS error of the secure stream (mbedTLS code; also fills a readable
    // description). Used by the network player's 运行日志 when an HTTPS
    // station cannot connect.
    int              lastTlsError(char* buf, size_t size) { return clientsecure.lastError(buf, size); }
    bool             setAudioPlayTime(uint16_t sec);
    bool             setTimeOffset(int sec);
    bool             setPinout(uint8_t BCLK, uint8_t LRC, uint8_t DOUT, int8_t MCLK = I2S_GPIO_UNUSED);
    bool             pauseResume();
    bool             isRunning() { return m_f_running; }
    bool             releaseInBuff();   // R683: 停播空闲时归还 InBuff 的 PSRAM（public，NetRadio 回收调用）
    void             loop();
    uint32_t         stopSong(bool skipNetwork = false);  // R191y: 外部喂数据模式跳过 m_client 访问（换台 panic）
    void             forceMono(bool m);
    void             setOutputSampleRate(OutputSR_t sr);
    void             setBalance(float balance = 0.0f);
    void             setVolumeSteps(uint8_t steps);
    uint8_t          getVolumeSteps();
    void             setVolume(uint8_t vol, uint8_t curve = 0);
    void             setVolumeCurve(VolumeCurveFn curve);
    uint8_t          getVolume();
    void             setMute(bool mute);
    bool             getMute();
    int32_t          getI2sPort();
    uint32_t         getStackHighWaterMark(); // audio task: free stack, in BYTES
                                               // (R647 审查修复 L10：ESP-IDF 的 StackType_t 是 uint8_t，本函数返回字节；勿再按 words 误算)
    uint32_t         getFileSize();
    uint32_t         getSampleRate();
    uint8_t          getBitsPerSample();
    uint8_t          getChannels();
    uint32_t         getBitRate();
    uint32_t         get_total_samples_in_file();
    uint32_t         getAudioFileDuration();
    uint32_t         getAudioCurrentTime();
    uint32_t         getAudioFilePosition();
    bool             setAudioFilePosition(uint32_t pos);
    uint32_t         inBufferFilled();  // returns the number of stored bytes in the inputbuffer
    uint32_t         inBufferFilledNonBlocking();  // R409: 拿不到 InBuff 锁时返回缓存值，主循环专用
    uint32_t         getAudioFilePositionNonBlocking(); // R409: 同上，断流看护专用
    uint32_t         inBufferFree();    // returns the number of free bytes in the inputbuffer
    uint32_t         getInBufferSize(); // returns the size of the inputbuffer in bytes
    void             inBufferStatus() { InBuff.showStatus(); }
    void             samplesBufferStatus() { SamplesBuff.showStatus(); }
    void             setTone(float gainLowPass, float gainBandPass, float gainHighPass);
    void             setI2SCommFMT_LSB(bool commFMT);
    int              getCodec() { return m_codec; }
    const char*      getCodecname() { return codecname[m_codec]; }
    // R191p: 外部喂数据模式（网络电视单连接复用）。
    // 让本 Audio 对象进入 MP3 流播放状态，但由调用方把 MP3 字节写进输入缓冲，
    // 而不是由库自己开 HTTP 连接去拉流。原有 connecttohost()/网络电台路径完全不受影响。
    bool             beginExternalMP3();                       // 初始化 MP3 decoder + 进入 stream 状态
    void             resetExternalMP3();                       // R191ae: 换台轻量复位——只清 InBuff + decoder 状态，不销毁 decoder/不等锁
    size_t           feedExternalMP3(const uint8_t* data, size_t len); // 写入 InBuff，返回实际写入字节
    void             endExternalMP3();                         // 结束外部流（等价 stopSong）
    // True when the M4A carried an SBR/PS extension (HE-AAC): the AAC core is
    // AAC-LC but at half the sample rate, which this decoder cannot play.
    bool             isM4AHeAac() { return m_M4A_sbr; }
    // 只解 HE-AAC 的 AAC-LC 核心层：SBR/PS 增强丢弃，采样率减半，但能出声。
    void             forceAacLcCore(bool on) { m_forceAacLcCore = on; }
    // moov after mdat ("non progressive"): this library cannot finish such a
    // header and would wait for the whole header timeout, so the application
    // fails it fast with a clear message instead.
    bool             isM4ANonProgressive() { return (m_codec == CODEC_M4A) && m_m4aHdr.mdat_seen && !m_m4aHdr.progressive; }
    const char*      getVersion();
    // —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————

  private:
    // ------- PRIVATE MEMBERS ----------------------------------------

    enum class HeaderResult {
        Continue,
        ContentTypeSeen,
        Redirect,
        Error,
    };

    bool                      i2s_config();
    std::unique_ptr<Decoder>  createDecoder(const std::string& type);
    void                      destroy_decoder();
    void                      latinToUTF8(ps_ptr<char>& buff, bool UTF8check = true);
    void                      htmlToUTF8(char* str);
    void                      setDefaults(); // free buffers and set defaults
    int32_t                   audioFileRead();
    int32_t                   audioFileRead(uint16_t timeout_ms);
    int32_t                   audioFileRead(uint8_t* buff, size_t len);
    int32_t                   audioFileRead(uint8_t* buff, size_t len, uint16_t timeout_ms);
    int32_t                   audioFileSeek(uint32_t position, size_t len = 0);
    void                      initInBuff();
    bool                      httpPrint(const char* host);
    bool                      httpRange(uint32_t range, uint32_t length = UINT32_MAX);
    bool                      drainRangeResponse(); // R172: 消费完有界响应后才能复用 TLS 连接
    void                      processLocalFile();
    void                      processWebStream();
    void                      processWebFile();
    void                      processWebStreamTS();
    void                      processWebStreamHLS();
    void                      playAudioData();
    bool                      readPlayListData();
    ps_ptr<char>              parsePlaylist_M3U();
    ps_ptr<char>              parsePlaylist_PLS();
    ps_ptr<char>              parsePlaylist_ASX();
    ps_ptr<char>              parsePlaylist_M3U8();
    uint16_t                  accomplish_m3u8_url();
    int16_t                   prepare_first_m3u8_url(ps_ptr<char>& playlistBuff);
    ps_ptr<char>              m3u8redirection(uint8_t* codec);
    void                      showCodecParams();
    int                       findNextSync(uint8_t* data, size_t len);
    uint32_t                  decodeError(int8_t res, uint8_t* data, int32_t bytesDecoded);
    uint32_t                  decodeContinue(int8_t res, uint8_t* data, int32_t bytesDecoded, int32_t* bytesLeft);
    int                       sendBytes(uint8_t* data, size_t len);
    void                      setDecoderItems();
    uint32_t                  calculate_average_bitrate(uint64_t sum_bytes_in, uint64_t sum_samples);
    void                      calculateAudioTime(uint16_t bytes_decoder_in, uint16_t samples_decoder_out);
    void                      showID3Tag(const char* tag, const char* val);
    size_t                    readAudioHeader(uint32_t bytes);
    int                       read_WAV_Header(uint8_t* data, size_t len);
    int                       read_FLAC_Header(uint8_t* data, size_t len);
    int                       read_ID3_Header(uint8_t* data, size_t len);
    int                       read_M4A_Header(uint8_t* data, size_t len);
    size_t                    process_m3u8_ID3_Header(uint8_t* packet);
    bool                      setSampleRate(uint32_t hz);
    bool                      setBitsPerSample(int bits);
    bool                      setChannels(int channels);
    uint32_t                  resampleI2Soutput(audiolib::resampler_t& resampler, int32_t* input, uint32_t inputSamples, int32_t* output);
    void                      cacheSamples();
    void                      playChunk();
    void                      calculateVUlevel(int32_t* buff, size_t len);
    void                      calculateSpectrum(int32_t* buff, size_t len);
    void                      Gain(int32_t* buff, size_t len);
    void                      antiAutoMute(int32_t* buff, size_t len);
    void                      stereo2mono(int32_t* buff, size_t len);
    void                      IIR_filter(int32_t* buff, size_t len);
    void                      gain_ramp();
    void                      calculateVolumeLimits();
    void                      showstreamtitle(char* ml);
    bool                      parseContentType(ps_ptr<char> ct);
    std::vector<ps_ptr<char>> readHeader();
    HeaderResult              parseHeaderLine(ps_ptr<char> name, ps_ptr<char> value, ps_ptr<char>& redirectUrl);
    bool                      parseHttpResponseHeader();
    bool                      parseHttpRangeHeader(uint32_t position);
    bool                      initializeDecoder();
    esp_err_t                 I2Sstart();
    esp_err_t                 I2Sstop();
    void                      zeroI2Sbuff();
    void                      reconfigI2S();
    void                      IIR_calculateCoefficients();
    uint32_t                  streamavail() { return m_client ? m_client->available() : 0; }
    bool                      ts_parsePacket(uint8_t* packet, uint8_t* packetStart, uint8_t* packetLength);
    uint64_t                  getLastGranulePosition(uint8_t codec);

    //+++ create a T A S K  for playAudioData(), output via I2S +++
  public:
    void     setAudioTaskCore(uint8_t coreID);
    uint32_t getHighWatermark();

  private:
    void        startAudioTask(); // starts a task for decode and play
    void        stopAudioTask();  // stops task for audio
    static void audioTaskWrapper(void* param);
    void        audioTask();
    void        performAudioTask();

    //+++ H E L P   F U N C T I O N S +++
    bool                   readMetadata(uint32_t b, uint16_t* readedBytes, bool first = false);
    int32_t                getChunkSize(uint16_t* readedBytes, bool first = false);
    bool                   readID3V1Tag();
    // R450: softFail=true 时跳转失败不 stopSong，而是回退到音频起点重读（从头播）
    // R490: allowMidPlay=true 时放开 controlCounter==100 守卫，供播放中快进复用
    int32_t                newInBuffStart(int32_t resumeFilePos, bool softFail = false, bool allowMidPlay = false);
    // R450: 头解析完成后统一执行记忆播放/断流续播的跳转，避免前置调用被守卫挡掉
    // R490: allowMidPlay=true 时放开 controlCounter==100 守卫，供播放中快进复用
    bool                   applyResumeAfterHeader(int32_t *newPos, bool allowMidPlay = false);
    boolean                streamDetection(uint32_t bytesAvail);
    uint32_t               m4a_correctResumeFilePos();
    int32_t                ogg_correctResumeFilePos();
    int32_t                flac_correctResumeFilePos();
    int32_t                mp3_correctResumeFilePos();
    int32_t                wav_correctResumeFilePos();
    uint8_t                determineCodec(uint8_t presumed_codec);
    bool                   get_info();
    void                   trim(char* str);
    bool                   startsWith(const char* base, const char* str);
    int                    indexOf(const char* base, const char* str, int startIndex = 0);
    int                    indexOf(const char* base, char ch, int startIndex = 0);
    int                    specialIndexOf(uint8_t* base, const char* str, int baselen, bool exact = false);
    int32_t                min3(int32_t a, int32_t b, int32_t c);
    uint64_t               bigEndian(uint8_t* base, uint8_t numBytes, uint8_t shiftLeft = 8);
    bool                   b64encode(const char* source, uint16_t sourceLength, char* dest);
    ps_ptr<char>           urlencode(const char* str, bool spacesOnly);
    audiolib::BiquadCoeffs makeButterworthLPF_Q31(float fs);

  private:
    enum : int { APLL_AUTO = -1, APLL_ENABLE = 1, APLL_DISABLE = 0 };
    enum : int { EXTERNAL_I2S = 0, INTERNAL_DAC = 1, INTERNAL_PDM = 2 };
    enum : int { FORMAT_NONE = 0, FORMAT_M3U = 1, FORMAT_PLS = 2, FORMAT_ASX = 3, FORMAT_M3U8 = 4 }; // playlist formats
    const char* plsFmtStr[5] = {"NONE", "M3U", "PLS", "ASX", "M3U8"};                                // playlist format string
    enum : int { AUDIO_NONE, HTTP_RESPONSE_HEADER, HTTP_RANGE_HEADER, AUDIO_DATA, AUDIO_LOCALFILE, AUDIO_PLAYLISTINIT, AUDIO_PLAYLISTHEADER, AUDIO_PLAYLISTDATA };
    const char* dataModeStr[8] = {"AUDIO_NONE", "HTTP_RESPONSE_HEADER", "HTTP_RANGE_HEADER", "AUDIO_DATA", "AUDIO_LOCALFILE", "AUDIO_PLAYLISTINIT", "AUDIO_PLAYLISTHEADER", "AUDIO_PLAYLISTDATA"};
    enum : int { FLAC_BEGIN = 0, FLAC_MAGIC = 1, FLAC_MBH = 2, FLAC_SINFO = 3, FLAC_PADDING = 4, FLAC_APP = 5, FLAC_SEEK = 6, FLAC_VORBIS = 7, FLAC_CUESHEET = 8, FLAC_PICTURE = 9, FLAC_OKAY = 100 };
    enum : int { MP3_BEGIN = 0, MP3_ID3HEADER, MP3_NEXTID3, MP3_EXTHEADER, MP3_ID3FRAME, MP3_FRAMESIZE, MP3_SKIP, MP3_TAG, MP3_SYLT, MP3_ID3V22, MP3_LASTFRAMES, MP3_XING, MP3_OKAY = 100 };
    enum : int {
        M4A_BEGIN = 0,
        M4A_FTYP = 1,
        M4A_CHK = 2,
        M4A_MOOV = 3,
        M4A_FREE = 4,
        M4A_TRAK = 5,
        M4A_MDAT = 6,
        M4A_ILST = 7,
        M4A_MP4A = 8,
        M4A_ESDS = 9,
        M4A_MDIA = 10,
        M4A_MINF = 11,
        M4A_STBL = 12,
        M4A_STSD = 13,
        M4A_UDTA = 14,
        M4A_STSZ = 15,
        M4A_META = 16,
        M4A_MDHD = 17,
        M4A_CHPL = 18,
        M4A_AMRDY = 99,
        M4A_OKAY = 100,
    };
    enum : int { CODEC_NONE = 0, CODEC_WAV = 1, CODEC_MP3 = 2, CODEC_AAC = 3, CODEC_M4A = 4, CODEC_FLAC = 5, CODEC_OPUS = 6, CODEC_VORBIS = 7, CODEC_OGG = 8 };
    const char* codecname[10] = {"unknown", "WAV", "MP3", "AAC", "M4A", "FLAC", "OPUS", "VORBIS", "OGG"};
    const float est_compression[10] = {1.0f, 1.0f, 11.0f, 9.0f, 9.0f, 2.0f, 12.0f, 8.0f, 1.0f};
    enum : int { ST_NONE = 0, ST_WEBFILE = 1, ST_WEBSTREAM = 2 };
    const char* streamTypeStr[3] = {"NONE", "WEBFILE", "WEBSTREAM"};
    typedef enum { LEFTCHANNEL = 0, RIGHTCHANNEL = 1 } SampleIndex;
    typedef enum { LOWSHELF = 0, PEAKINGEQ = 1, HIFGSHELF = 2 } FilterType;

  private:
    typedef struct _filter {
        float a0;
        float a1;
        float a2;
        float b1;
        float b2;
    } filter_t;

    typedef struct _pis_array {
        int number;
        int pids[4];
    } pid_array;

  public:
    struct audioSettings {
        uint16_t     DMA_DESC_NUM = 32;                // i2s - dma;  number of I2S DMA buffer
        uint16_t     DMA_FRAME_NUM = 256;              // i2s - dma;  number of frames in one DMA buffer
        uint16_t     FREQ_LS_HZ = 500;                 // IIR Filter: lowshelf
        uint16_t     FREQ_PEAK_HZ = 1800;              // IIR Filter: peakingEQ
        uint16_t     FREQ_HS_HZ = 6000;                // IIR Filter: highshelf
        float        QUALITY_SLOPE = 0.707;            // IIR Filter: quality (all shelfes)
        bool         IIR_FILTER = true;                // IIR Filter: true -> IIR filter (highshelf, bandpass, lowshelf) are enabled
        uint8_t      VU_BARS_ATTACK_STEP = 200;        // vu-meter:   bars rising steps
        uint8_t      VU_BARS_RELEASE_STEP = 30;        // vu-meter:   bars falling steps
        uint8_t      VU_BARS_HOLD_CYCLES = 1;          // vu-meter:   bars hold_cycles
        uint8_t      VU_PEAK_ATTACK_STEP = 200;        // vu-meter:   peak rising steps
        uint8_t      VU_PEAK_RELEASE_STEP = 10;        // vu-meter:   peak falling steps
        uint8_t      VU_PEAK_HOLD_CYCLES = 2;          // vu-meter:   peak hold_cycles
        bool         VU_LEVEL = false;                 // vu-meter:   true -> vu meter is enabled
        uint8_t      SP_BARS_ATTACK_STEP = 100;        // spectrum:   bars rising steps
        uint8_t      SP_BARS_RELEASE_STEP = 20;        // spectrum:   bars falling steps
        uint8_t      SP_BARS_HOLD_CYCLES = 1;          // spectrum:   bars hold_cycles
        uint8_t      SP_PEAK_ATTACK_STEP = 200;        // spectrum:   peak rising steps
        uint8_t      SP_PEAK_RELEASE_STEP = 10;        // spectrum:   peak falling steps
        uint8_t      SP_PEAK_HOLD_CYCLES = 2;          // spectrum:   peak hold_cycles
        bool         SPECTRUM = false;                 // true: spectrum analyzer is enabled
        bool         VOLUME_CONTROL = true;            // true: volume and balance control is enabled
        bool         ANTI_AUTOMUTE = false;            // deactivate DAC Zero-Data-Detect-Mechanism, e.g. PCM510xA (after 1025 LRCKs with zero I2S)
        float        VOL_FADING_SPEED = 50.0;          // mute, volume fading 1.0f (fast) ... 100.0f (slow)
        uint32_t     BUFFER_TRESHOLD_HLS = UINT16_MAX; // Level at which the HLS-TS stream starts and is reloaded
        // R702(2026-12-16): HLS-TS 分片「续拉水位」，与上面的起播门槛拆开。
        // 旧逻辑续拉判据= BUFFER_TRESHOLD_HLS*2 (128KB≈5s)，直播每片边界必见底。
        // 本值只被 processWebStreamTS() 的两处续拉判据使用，起播判据仍用
        // BUFFER_TRESHOLD_HLS，抬高水位不会把起播一起拖慢。默认 128KB = 旧行为。
        uint32_t     HLS_TS_RELOAD_LEVEL = UINT16_MAX * 2;
        // R711(2026-12-16): 普通 HLS（AAC 分片，processWebStreamHLS，如中国之声）
        // 的分片续拉水位，与 TS 流的 HLS_TS_RELOAD_LEVEL 拆开。旧逻辑续拉判据
        // = BUFFER_TRESHOLD_HLS*2 (128KB≈5s)，而每片≈253KB(192kbps 约 10s)，
        // 必然「每片边界见底」→ 取下一片有空窗 → 周期性静音（哑一下）。
        // 本值只被 processWebStreamHLS() 的分片续拉判据使用；起播门槛仍用
        // BUFFER_TRESHOLD_HLS，抬高不会拖慢首声。默认 384KB(≈1.5 片)，经
        // hlsTsReloadLevel() 夹到 InBuff 75% 防写满死等。零新增分配。
        uint32_t     HLS_RELOAD_LEVEL = 384u * 1024u;
        bool         BT_SOURCE = false;                // activate Bluetooth source (only ESP32_S31)
        ps_ptr<char> BT_DEV_NANE = "";                 // set the name of your BT speaker;
    } settings;

    std::atomic<uint32_t> m_dmaFreeDesc = 0;

  private:
    File                m_audiofile;
    NetworkClient       client;
    NetworkClientSecure clientsecure;
    NetworkClient*      m_client = nullptr;
    NetworkClient*      m_streamClient = nullptr;   // R394: 当前音频流使用的注入连接（无则 nullptr）
    static StreamOpenFn  s_streamOpen;
    static StreamCloseFn s_streamClose;
    NetworkClient*      openStreamClient(const char* host, uint16_t port, bool ssl);
    void                releaseStreamClient();

    SemaphoreHandle_t mutex_audioTask;
    SemaphoreHandle_t mutex_audioTaskIsDecoding;
    // R534（第二轮复审低危）：句柄被音频任务与主任务跨任务轮询读写，加 volatile
    // 保证可见性，与 m_f_audioTaskIsRunning 口径一致。
    volatile TaskHandle_t m_audioTaskHandle = nullptr;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

    i2s_chan_handle_t m_i2s_tx_handle = {};
    i2s_chan_config_t m_i2s_chan_cfg = {}; // stores I2S channel values
    i2s_std_config_t  m_i2s_std_cfg = {};  // stores I2S driver values

#pragma GCC diagnostic pop

    std::vector<ps_ptr<char>> m_playlistContent; // m3u8 playlist buffer from responseHeader
    std::vector<ps_ptr<char>> m_playlistURL;     // m3u8 streamURLs buffer
    std::deque<ps_ptr<char>>  m_linesWithURL;    // extract from m_playlistContent, contains URL and MediaSequenceNumber
    std::vector<ps_ptr<char>> m_linesWithEXTINF; // extract from m_playlistContent, contains length and metadata
    std::vector<ps_ptr<char>> m_syltLines;       // SYLT line table
    std::vector<uint32_t>     m_syltTimeStamp;   // SYLT time table

    static const uint8_t m_tsPacketSize = 188;
    static const uint8_t m_tsHeaderSize = 4;

    std::unique_ptr<Decoder> m_decoder = {};
    ps_ptr<int32_t>          m_outBuff;         // Interleaved L/R
    ps_ptr<int32_t>          m_resamplesBuff;   // Interleaved L/R
    ps_ptr<int32_t>          m_i2sWorkBuff;     // between SamülesBuff and i2s_channel_write()
    ps_ptr<char>             m_metadataBuff;    // icy-metadata max (16 * 256 + 1) bytes
    ps_ptr<char>             m_httpRespHdrBuff; // store http response header
    ps_ptr<char>             m_basicAuth;       // base64(user:pwd)，httpRange/httpPrint 复用
    ps_ptr<char>             m_ibuff;           // used in log_info()
    ps_ptr<char>             m_lastHost;        // Store the last URL to a webstream
    ps_ptr<char>             m_currentHost;     // can be changed by redirection or playlist
    ps_ptr<char>             m_m3u8_host;
    ps_ptr<char>             m_speechtxt;   // stores tts text
    ps_ptr<char>             m_streamTitle; // stores the last StreamTitle
    ps_ptr<char>             m_streamURL;   // stores the last StreamURL
    ps_ptr<char>             m_playlistBuff;
    ps_ptr<char>             m_content_type;
    VolumeCurveFn            m_volumeCurve = nullptr;

    const uint16_t m_plsBuffEntryLen = 256;        // length of each entry in playlistBuff
    int            m_LFcount = 0;                  // Detection of end of header
    uint32_t       m_audioFilePosition = 0;        // current position, counts every readed byte
    uint32_t       m_audioDataReadPtr = 0;         // used in playAudioData
    uint32_t       m_audioFileSize = 0;            // local and web files
    uint32_t       m_rangeResponseEnd = UINT32_MAX; // R172: 当前有界 Range 响应的末字节（含）
    int            m_readbytes = 0;                // bytes read
    uint32_t       m_metacount = 0;                // counts down bytes between metadata
    int            m_controlCounter = 0;           // Status within readID3data() and readWaveHeader()
    uint8_t        m_timeoutCounter = 0;           // timeout counter
    uint8_t        m_bitsPerSample = 16;           // bitsPerSample
    uint8_t        m_channels = 2;                 //
    uint8_t        m_playlistFormat = 0;           // M3U, PLS, ASX
    uint8_t        m_r738Refetch = 0;              // R738: HLS 会话内连续源站 4xx/5xx 重取清单计数（成功清零）
    uint8_t        m_codec = CODEC_NONE;           //
    uint8_t        m_m3u8Codec = CODEC_AAC;        // codec of m3u8 stream
    uint8_t        m_expectedCodec = CODEC_NONE;   // set in connecttohost (e.g. http://url.mp3 -> CODEC_MP3)
    uint8_t        m_expectedPlsFmt = FORMAT_NONE; // set in connecttohost (e.g. streaming01.m3u) -> FORMAT_M3U)
    uint8_t        m_streamType = ST_NONE;         //
    uint8_t        m_ID3Size = 0;                  // lengt of ID3frame - ID3header
    uint8_t        m_audioTaskCoreId = 0;          //
    uint8_t        m_M4A_objectType = 0;           // set in read_M4A_Header
    uint8_t        m_M4A_chConfig = 0;             // set in read_M4A_Header
    bool           m_M4A_sbr = false;              // HE-AAC SBR/PS extension present
    bool           m_forceAacLcCore = true;        // R182A(2026-11-28 17:04 方案 A)：完整 7 字节 ASC 喂 libfaad 会启用其 SBR 解码器，实测解 SBR 帧连报 Invalid channels/PCE/Channel coupling 错误并触发 panic_abort(PC0x40384464)。方案 A = 剥掉 SBR sync extension，只喂 2 字节 AAC-LC 核心（R179 的 m_f_stream 门槛已修，这次能真正走到解码）。代价 44.1k→22.05k、高频略闷。设 false 可回退到完整 ASC 路径做对照。
    uint8_t        m_M4A_asc[32] = {0};            // esds AudioSpecificConfig, SBR/PS included
    uint8_t        m_M4A_ascLen = 0;
    uint16_t       m_M4A_sampleRate = 0;           // set in read_M4A_Header
    uint32_t       m4aHdrStallSince = 0;           // R215：非渐进 m4a 头部「ASC 已知但 stsz 未到」的停摆起始时刻，0=未停摆
    int16_t        m_validSamples = 0;             //
    int16_t        m_curSample = 0;                //
    uint16_t       m_dataMode = 0;                 // Statemaschine
    uint16_t       m_streamTitleHash = 0;          // remember streamtitle, ignore multiple occurence in metadata
    uint16_t       m_timeout_ms = 250;             //
    uint16_t       m_timeout_ms_ssl = 2700;        //
    uint32_t       m_metaint = 0;                  // Number of databytes between metadata
    uint32_t       m_chunkcount = 0;               // Counter for chunked transfer
    uint32_t       m_t0 = 0;                       // store millis(), is needed for a small delay
    uint32_t       m_bytesNotConsumed = 0;         // pictures or something else that comes with the stream
    uint64_t       m_lastGranulePosition = 0;      // necessary to calculate the duration in OPUS and VORBIS

    uint32_t m_nominal_bitrate = 0;       // given br from header
    uint32_t m_avr_bitrate = 0;           // average bitrate, median calculated by VBR
    uint32_t m_total_samples_in_file = 0; // given or calculated from header
    uint32_t m_avr_samples_in_file = 0;   // average total samples in file, estimated
    uint32_t m_audio_file_duration = 0;   // seconds
    uint32_t m_avr_file_duration = 0;     // average duration in seconds, estimated
    uint32_t m_samples_since_start = 0;   //

    int32_t  m_resumeFilePos = -1;       // the return value from stopSong(), (-1) is idle
    // R456: 本次 m_resumeFilePos 的来源（在注入那一刻捕获，避免跨任务全局标志竞态）
    // true=用户主动记忆播放(失败从头播不切集)；false=断流续播 src=1/2/3(失败走重试链)
    bool     m_resumeIsMemory = false;
    // R490: 播放中(m_f_stream=true)的快进/快退请求。setTimeOffset 只写目标位置，
    // 由 processWebFile/processLocalFile 在取流前消费（此时 m_f_stream 已 true，
    // 旧代码只在 !m_f_stream 分支里查 m_resumeFilePos，播放中永不消费 -> 假跳转）。
    bool     m_f_seekPending = false;
    // R647 审查修复（M3/M5）：解码器内部要求的重连延迟标志（decodeError 在解码
    // 临界区内只置位，performAudioTask 在释放解码锁后消费，避免在临界区内同步
    // 做最长 20 秒的 connecttohost）；m_redirectCount 为本轮连接的 HTTP 重定向
    // 计数（connecttohost 入口清零，上限 5 防循环重定向源站把取流钉死）。
    volatile bool m_f_restartPending = false;
    uint8_t       m_redirectCount = 0;
    int32_t  m_fileStartTime = -1;       // may be set in connecttoFS()
    uint16_t m_m3u8_targetDuration = 10; //
    uint32_t m_stsz_numEntries = 0;      // num of entries inside stsz atom (uint32_t)
    uint32_t m_stsz_position = 0;        // pos of stsz atom within file

    bool       m_f_haveNewFilePos = false;        // user changed the file position
    bool       m_f_I2S_init = false;              //
    bool       m_f_unsync = false;                // set within ID3 tag but not used
    bool       m_f_exthdr = false;                // ID3 extended header
    bool       m_f_ssl = false;                   //
    bool       m_f_running = false;               //
    bool       m_f_firstCall = false;             // InitSequence for processWebstream and processLokalFile
    bool       m_f_firstLoop = false;             // InitSequence in loop()
    bool       m_f_firstPlayCall = false;         // InitSequence for playAudioData
    bool       m_f_lastFramesLogged = false;      // diagnostics: last-frame notice sent once
    bool       m_f_firstCacheSamplesCall = false; // InitSequence for cacheSamples
    bool       m_f_first_vu_call = false;         // InitSequence for calculateVUlevel
    bool       m_f_firstChunkCall = false;        // InitSequence for playChunk
    bool       m_f_first_fft_call = false;        // InitSequence for calculateSpectrum
    bool       m_f_ID3v1TagFound = false;         // ID3v1 tag found
    bool       m_f_chunked = false;               // Station provides chunked transfer
    bool       m_f_firstmetabyte = false;         // True if first metabyte (counter)
    bool       m_f_playing = false;               // valid mp3 stream recognized
    bool       m_f_tts = false;                   // text to speech
    bool       m_f_ogg = false;                   // OGG stream
    bool       m_f_forceMono = false;             // if true stereo -> mono
    bool       m_f_rtsp = false;                  // set if RTSP is used (m3u8 stream)
    bool       m_f_m3u8data = false;              // used in processM3U8entries
    bool       m_f_continue = false;              // next m3u8 chunk is available
    bool       m_f_ts = true;                     // transport stream
    bool       m_f_m4aID3dataAreRead = false;     // has the m4a-ID3data already been read?
    bool       m_f_psramFound = false;            // set in constructor, result of psramInit()
    bool       m_f_timeout = false;               //
    volatile bool m_f_audioTaskIsRunning = false;    // R526: 跨任务读写（音频任务/主任务），volatile 保证可见
    bool       m_f_allDataReceived = false;       //
    bool       m_f_stream = false;                // stream ready for output?
    bool       m_f_decode_ready = false;          // if true data for decode are ready
    bool       m_f_eof = false;                   // end of file
    bool       m_f_lockInBuffer = false;          // lock inBuffer for manipulation
    bool       m_f_audioTaskIsDecoding = false;   //
    bool       m_f_acceptRanges = false;          //
    bool       m_f_reset_m3u8Codec = true;        // reset codec for m3u8 stream
    bool       m_f_connectionClose = false;       // set in parseHeaderLine
    bool       m_f_m4aRangeSession = false;       // R172: M4A 有界 Range + TLS 连接复用
    bool       m_f_i2s_channel_enabled = false;   // true if enabled
    bool       m_f_alternative_user_agent = false;
    char       m_httpUserAgent[64] = {0};  // R152: 自定义 UA，空 = 用默认值
    bool       m_f_mute = false;
    uint32_t   m_audioCurrentTime = 0;  // seconds
    uint32_t   m_audioDataStart = 0;    // in bytes
    uint16_t   m_fading_counter = 0;    // fade VU and Spectrum
    OutputSR_t m_output_sr = SR_ORIGIN; // output samplerate
    size_t     m_audioDataSize = 0;     //
    size_t     m_ibuffSize = 0;         // log buffer size for audio_info()
    size_t     m_i2s_bytesWritten = 0;  // set in i2s_write() but not used
    size_t     m_work_words = 0;        // calculated in setPinout()
    uint8_t    m_m3u8TargetDurationSec = 5; // R722: RFC 8216 #EXT-X-TARGETDURATION(秒)，默认5、clamp 2~20

    pid_array m_pidsOfPMT;
    int16_t   m_pidOfAAC;
    uint8_t   m_packetBuff[m_tsPacketSize];
    int16_t   m_pesDataLength = 0;

    // audiolib structs
    audiolib::ID3Hdr_t     m_ID3Hdr;
    audiolib::pwsHLS_t     m_pwsHLS;
    audiolib::pplM3u8_t    m_pplM3U8;
    audiolib::m4aHdr_t     m_m4aHdr;
    audiolib::plCh_t       m_plCh;
    audiolib::caSa_t       m_caSa;
    audiolib::lVar_t       m_lVar;
    audiolib::prlf_t       m_prlf;
    audiolib::cab_t        m_cab;
    audiolib::cat_t        m_cat;
    audiolib::ifCh_t       m_ifCh;
    audiolib::tspp_t       m_tspp;
    audiolib::pwst_t       m_pwst;
    audiolib::gchs_t       m_gchs;
    audiolib::pwf_t        m_pwf;
    audiolib::pad_t        m_pad;
    audiolib::sbyt_t       m_sbyt;
    audiolib::rmet_t       m_rmet;
    audiolib::pwsts_t      m_pwsst;
    audiolib::rwh_t        m_rwh;
    audiolib::rflh_t       m_rflh;
    audiolib::phreh_t      m_phreh;
    audiolib::phrah_t      m_phrah;
    audiolib::sdet_t       m_sdet;
    audiolib::fnsy_t       m_fnsy;
    audiolib::audioItems_t m_audio_items;
    // last inputs calculateVolumeLimits() ran against, so gain_ramp() can skip a repeat
    bool                  m_limiterComputed = false;
    float                 m_lastLimiterVolume = 0.0f;
    float                 m_lastLimiterBalance = 0.0f;
    audiolib::vu_items_t  m_vu_items;
    audiolib::fft_items_t m_fft_items;
    audiolib::i2s_items_t m_i2s_items;
    audiolib::resampler_t m_resampler;

    struct info_queue_t {
        std::deque<audiolib::InfoItem> queue;
        void                           reset() { queue.clear(); }
    } m_info_queue;

    inline uint8_t sampleToVU(int32_t sample) {
        uint32_t mag;
        if (sample < 0)
            mag = (uint32_t)(-(int64_t)sample);
        else
            mag = (uint32_t)sample;
        return std::min<uint32_t>(mag >> 23, 255);
    }

    inline bool isFile() {
        if (m_dataMode == AUDIO_LOCALFILE) return true;
        if (m_streamType == ST_WEBFILE && m_playlistFormat != FORMAT_M3U8) return true;
        return false;
    }

    inline bool isStream() {
        if (m_streamType == ST_WEBSTREAM || m_playlistFormat == FORMAT_M3U8) return true;
        return false;
    }

    // —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
  private:
    static int32_t extract_last_number(std::string_view s) {
        auto is_space = [](char c) { return std::isspace(static_cast<unsigned char>(c)); };
        auto is_digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)); };
        auto it = s.end();
        // skip trailing whitespace
        while (it != s.begin() && is_space(*(it - 1))) { --it; }
        auto end = it;
        // Reading numbers backwards
        while (it != s.begin() && is_digit(*(it - 1))) { --it; }
        // optional sign
        if (it != s.begin()) {
            char c = *(it - 1);
            if (c == '+' || c == '-') { --it; }
        }
        // found nothing?
        if (it == end) { return 0; }
        // There must be a leading space or a space before the number
        if (it != s.begin() && !is_space(*(it - 1))) { return 0; }
        int32_t value{};
        auto [ptr, ec] = std::from_chars(it, end, value);
        // Was the full parse successful?
        if (ec == std::errc{} && ptr == end) { return value; }
        return 0;
    }

    static bool enqueueInfo(Audio& instance, event_t e, ps_ptr<char>&& msg, int32_t arg1 = 0, int32_t arg2 = 0, std::vector<uint32_t>&& vec1 = {}, std::vector<uint32_t>&& vec2 = {}) {

        std::lock_guard<std::mutex> lock(instance.mutex_info);
        if (!audio_info_callback) return false;
        if (instance.m_info_queue.queue.size() >= 1000) {
            log_e("infoqueue is full");
            return false;
        }
        audiolib::InfoItem item;
        item.s = eventStr[e];
        item.e = static_cast<uint8_t>(e);
        item.msg = std::move(msg);
        item.arg1 = arg1;
        item.arg2 = arg2;
        item.vec1 = std::move(vec1);
        item.vec2 = std::move(vec2);

        instance.m_info_queue.queue.push_back(std::move(item));
        return true;
    }

  public:
    // R584(2026-12-12): 首帧解码就绪标志（processWebFile/processLocalFile 在
    // 「头已解析 + InBuff 超过 1 个 maxBlockSize」时置 m_f_stream=true，即库自己
    // 判定可以出声的时刻）。只读暴露给 NetRadio 起播判据用，不改任何行为。
    inline bool isStreamReady() { return m_f_stream; }

    //-------------------------------------------------------------------------------------------------------------------
    template <typename... Args> static bool info(Audio& instance, event_t e, const char* fmt, Args&&... args) {

        ps_ptr<char> result;
        result.assignf(fmt, std::forward<Args>(args)...);
        if (!result.get()) return false;
        int32_t number = extract_last_number(result.c_get());
        return enqueueInfo(instance, e, std::move(result), number);
    }
    //-------------------------------------------------------------------------------------------------------------------
    static bool info(Audio& instance, event_t e, const std::vector<uint32_t>& v, const std::vector<uint32_t>& p = {}) {
        ps_ptr<char> txt;
        switch (e) {
            case Audio::evt_image: txt.assignf("APIC found at pos {}", v[0]); break;
            case Audio::evt_vu: txt.assignf("l: {:03}, r: {:03}, pl: {:03}, pr: {:03}", v[0], v[1], v[2], v[3]); break;
            case Audio::evt_spectrum:
                txt.assignf("0...14: {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}, {:03}", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8],
                            v[9], v[10], v[11], v[12], v[13], v[14]);
                break;
            default: txt.assign("???"); break;
        }
        return enqueueInfo(instance, e, std::move(txt), 0, 0, std::vector<uint32_t>(v), std::vector<uint32_t>(p));
    }
    //----------------------------------------------------------------------------------------------------------------------

  private:
    static bool bt_info_callback(void* context, uint16_t event, ps_ptr<char>&& message) {
        if (!context || !message.get()) return false;

        Audio& instance = *static_cast<Audio*>(context);

        int32_t number = extract_last_number(message.c_get());

        return enqueueInfo(instance, static_cast<event_t>(event), std::move(message), number);
    }
    //----------------------------------------------------------------------------------------------------------------------
  public:
    template <typename... Args> static void AUDIO_LOG_IMPL(uint8_t level, const char* path, int line, const char* func, const char* fmt, Args&&... args) {

#define ANSI_ESC_RESET   "\033[0m"
#define ANSI_ESC_BLACK   "\033[30m"
#define ANSI_ESC_RED     "\033[31m"
#define ANSI_ESC_GREEN   "\033[32m"
#define ANSI_ESC_YELLOW  "\033[33m"
#define ANSI_ESC_BLUE    "\033[34m"
#define ANSI_ESC_MAGENTA "\033[35m"
#define ANSI_ESC_CYAN    "\033[36m"
#define ANSI_ESC_WHITE   "\033[37m"

        ps_ptr<char> logStr = path;
        while (logStr.contains("/")) { logStr.remove_before('/', false); }
        // R741a: Windows 反斜杠路径同样剥到文件名——b718 在云电脑编译时 __FILE__
        // 是 C:\atsclone\... 绝对路径，剥不掉导致 110B 日志槽被路径占满，
        // R737 状态码/R733 格式等关键取证值全部被截断看不到。
        while (logStr.contains("\\")) { logStr.remove_before('\\', false); }
        logStr.appendf(":{} {}] ", line, func ? func : "");
        logStr.insert("[", 0);

        // Errors and warnings are always dispatched: the application forwards
        // them into its own log page (the release build has CORE_DEBUG_LEVEL=0,
        // which used to drop them before the callback could see them).
        if (level == 1) {
            logStr.append(ANSI_ESC_RED);
        } else if (level == 2) {
            logStr.append(ANSI_ESC_YELLOW);
        } else if (level == 3 && CORE_DEBUG_LEVEL >= 3) {
            logStr.append(ANSI_ESC_GREEN);
        } else if (level == 4 && CORE_DEBUG_LEVEL >= 4) {
            logStr.append(ANSI_ESC_CYAN);
        } // debug
        else if (level == 5 && CORE_DEBUG_LEVEL >= 4) {
            logStr.append(ANSI_ESC_WHITE);
        } // verbose
        else
            return;

        int add_len = std::snprintf(nullptr, 0, fmt, std::forward<Args>(args)...);
        if (add_len > 0) {
            logStr.appendf(fmt, std::forward<Args>(args)...); // <-- neue appendf()
        }
        logStr.append(ANSI_ESC_RESET);

        msg_t msg;
        msg.msg = logStr.get();
        const char* tag[7] = {"", "LOGE", "LOGW", "LOGI", "LOGD", "LOGV", ""};
        msg.s = tag[level];
        msg.e = Audio::evt_log;

        if (audio_info_callback)
            audio_info_callback(msg);
        else {
            if (level == 1)
                log_e("%s", logStr.c_get());
            else if (level == 2)
                log_w("%s", logStr.c_get());
            else if (level == 3)
                log_i("%s", logStr.c_get());
            else if (level == 4)
                log_d("%s", logStr.c_get());
            else
                log_v("%s", logStr.c_get());
        }
        logStr.reset();
    }

// Macro for comfortable calls
#define AUDIO_LOG_ERROR(fmt, ...) AUDIO_LOG_IMPL(1, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#define AUDIO_LOG_WARN(fmt, ...)  AUDIO_LOG_IMPL(2, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#define AUDIO_LOG_INFO(fmt, ...)  AUDIO_LOG_IMPL(3, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#define AUDIO_LOG_DEBUG(fmt, ...) AUDIO_LOG_IMPL(4, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
};
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// 📌📌📌  D E C O D E R  📌📌📌
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
class Decoder {
  public:
    virtual ~Decoder() = default;
    virtual bool                  init(size_t outBuffSize) = 0;
    virtual void                  clear() = 0;
    virtual void                  reset() = 0;
    virtual bool                  isValid() = 0;
    virtual int32_t               findSyncWord(uint8_t* buf, int32_t nBytes) = 0;
    virtual uint8_t               getChannels() = 0;
    virtual uint32_t              getSampleRate() = 0;
    virtual uint8_t               getBitsPerSample() = 0;
    virtual uint32_t              getBitRate() = 0;
    virtual uint32_t              getAudioDataStart() = 0;
    virtual uint32_t              getAudioFileDuration() = 0;
    virtual uint32_t              getOutputSamples() = 0;
    virtual int32_t               decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf1) = 0;
    virtual void                  setRawBlockParams(uint8_t param1, uint32_t param2, uint8_t param3, uint32_t param4, uint32_t param5) = 0;
    // AAC/M4A only: hand the original esds AudioSpecificConfig to the decoder so
    // SBR/PS (HE-AAC) is initialised. Other decoders ignore it.
    virtual void                  setAudioSpecificConfig(const uint8_t* asc, size_t len) { (void)asc; (void)len; }
    virtual const char*           getStreamTitle() = 0;
    virtual const char*           whoIsIt() = 0;
    virtual std::vector<uint32_t> getMetadataBlockPicture() = 0;
    virtual const char*           arg1() = 0; // decoder specific
    virtual const char*           arg2() = 0; // decoder specific
    virtual int32_t               val1() = 0; // decoder specific
    virtual int32_t               val2() = 0; // decoder specific

  protected:
    Decoder(Audio& audioRef) : audio(audioRef) {}
    Audio& audio; // protected reference, usable by all subclasses
  private:
    Decoder() = delete; // Deactivate default constructor explicitly (optional but good against abuse)
};
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// 📌📌📌  A U T O L O G G E R     for detecting memory leaks  📌📌📌
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
/* usage
    void myFunction(){
        HEAP_GUARD();  // <--- automatic check
        my code ...
        my code ...
    }

    { // Or in small critical code blocks:
        HEAP_GUARD();
        fill_content(inbuf, to_read);
    }
*/

struct _HeapGuardSnapshot {
    size_t      free_dram_before{};
    size_t      free_psram_before{};
    bool        integrity_before{};
    const char* func{};
    bool        active{false};

    _HeapGuardSnapshot(const char* f) : func(f), active(true) {
        free_dram_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        free_psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        integrity_before = heap_caps_check_integrity_all(true);
        if (!integrity_before) {
            printf(ANSI_ESC_RED "HEAPGUARD [%s] ❌ Heap corruption detected BEFORE!" ANSI_ESC_RESET "\n", func);
        } else {
            printf(ANSI_ESC_GREEN "HEAPGUARD [%s] Begin: DRAM=%u, PSRAM=%u" ANSI_ESC_RESET "\n", func, (unsigned)free_dram_before, (unsigned)free_psram_before);
        }
    }

    ~_HeapGuardSnapshot() {
        if (!active) return; // falls moved / deaktiviert
        size_t free_dram_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t free_psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        bool   ok = heap_caps_check_integrity_all(true);

        int delta_dram = (int)(free_dram_after - free_dram_before);
        int delta_psram = (int)(free_psram_after - free_psram_before);

        if (!ok) {
            printf(ANSI_ESC_RED "HEAPGUARD [%s] ❌ Heap corruption detected AFTER!" ANSI_ESC_RESET "\n", func);
        } else {
            printf(ANSI_ESC_GREEN "HEAPGUARD [%s] ✅ Heap OK | ΔDRAM=%+d | ΔPSRAM=%+d" ANSI_ESC_RESET "\n", func, delta_dram, delta_psram);
        }
    }
};
#define HEAP_GUARD() _HeapGuardSnapshot _heapguard_instance_##__LINE__(__func__)
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// 📌📌📌  A U T O P R O F I L E R    RAII-class for timekeeping  📌📌📌
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
/* usage
    void decodeNative(uint8_t* inbuf, int bytesLeft, uint8_t* outbuf) {
        PROFILE_SCOPE_N(1000);  // automatically measures 1000 views on average

        // ... my code ...
    }

    {   // Or in small critical code blocks:
        PROFILE_SCOPE_N(100);  // measures this block over 100 runs
        do_fft_processing(data);
    }
*/
class _AutoProfiler {
  public:
    _AutoProfiler(const char* name, uint32_t report_interval) : tag(name), N(report_interval) { start = esp_timer_get_time(); }

    ~_AutoProfiler() {
        uint64_t elapsed = esp_timer_get_time() - start;
        sum += elapsed;
        count++;
        if (max_dt < elapsed) max_dt = elapsed;

        if (count >= N) {
            double avg_us = (double)sum / count;
            printf(ANSI_ESC_CYAN "PROFILER [%s] avg: %.2f µs over %lu runs, max %lu µs" ANSI_ESC_RESET "\n", tag, avg_us, count, max_dt);
            sum = 0;
            count = 0;
            max_dt = 0;
        }
    }

  private:
    const char*            tag;
    uint32_t               N;
    uint64_t               start;
    static inline uint32_t max_dt = 0;
    static inline uint64_t sum = 0;
    static inline uint32_t count = 0;
};

// R377(b401) 库内部自动重连续播信号：内部 connecttohost（MP3_NEED_RESTART /
// streamDetection）重连前保存已消费字节 + 来源，NetRadio tick 等新流 br 就绪后
// 据此 setAudioFilePosition 续播，消除"归零从头播"。0 = 无待续播。
extern volatile uint32_t g_autoReconnectByte;
extern volatile uint8_t  g_autoReconnectSrc;   // 1=MP3_NEED_RESTART 2=streamDetection
extern volatile uint32_t g_autoReconnectMs;
// R449: 记忆播放前置注入位置（下次打开从上次位置续播，回退 30 秒留缓冲余量）
extern volatile uint32_t g_memSeekPos;

// Macro for automatic use with function name
#define PROFILE_SCOPE_N(N) _AutoProfiler _prof_instance_##__LINE__(__func__, N)
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
