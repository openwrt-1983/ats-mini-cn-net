/*
 *  aac_decoder.cpp
 *  faad2 - ESP32 adaptation
 *  Created on: 12.09.2023
 *  Updated on: 12.10.2026
 */

#include "aac_decoder.h"
#include "Arduino.h"
#include "libfaad/neaacdec.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
AACDecoder::AACDecoder(Audio& audioRef) : Decoder(audioRef), audio(audioRef)
{
    // R224：解码器对象（含 960 个 ps_ptr，约 23KB）整体放 PSRAM；
    // 失败不回退内部堆，init() 会据此拒绝启动。
    m_neaacdec.alloc("NeaacDecoder");
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool AACDecoder::init(size_t outBuffSize) {
    if(!m_neaacdec) return false;   // R224：PSRAM 分配失败，禁止内部堆回退
    m_hAac = m_neaacdec->NeAACDecOpen();
    m_conf = m_neaacdec->NeAACDecGetCurrentConfiguration(m_hAac);
    if (m_conf) { m_conf->outputFormat = FAAD_FMT_32BIT; }

    if (m_hAac && m_conf) m_f_decoderIsInit = true;
    m_f_firstCall = false;
    m_f_setRaWBlockParams = false;
    m_outBuffSize = outBuffSize;
    return m_f_decoderIsInit;
}
void AACDecoder::clear() {
    return; // nothing todo
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void AACDecoder::reset() {
    m_neaacdec->NeAACDecClose(m_hAac);
    m_hAac = NULL;
    m_f_decoderIsInit = false;
    m_f_firstCall = false;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool AACDecoder::isValid() {
    return m_f_decoderIsInit;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoder::findSyncWord(uint8_t* buf, int32_t nBytes) {
    const int MIN_ADTS_HEADER_SIZE = 7;
    if (buf == nullptr || nBytes < MIN_ADTS_HEADER_SIZE) { return -1; }

    auto validate = [MIN_ADTS_HEADER_SIZE](const uint8_t* buf, int32_t bytesAvailable) -> bool { // check the ADTS header for validity
        if (bytesAvailable < MIN_ADTS_HEADER_SIZE) { return false; }

        // Layer (bits 14-15) must be 00
        if ((buf[1] & 0x06) != 0x00) { return false; }

        // Sampling Frequency Index (Bits 18-21) cannot be invalid
        uint8_t sampling_frequency_index = (buf[2] & 0x3C) >> 2;
        if (sampling_frequency_index > 12) { return false; }

        // Frame length (bits 30-42) must be at least the header size
        int frame_length = ((buf[3] & 0x03) << 11) | (buf[4] << 3) | ((buf[5] & 0xE0) >> 5);
        if (frame_length < MIN_ADTS_HEADER_SIZE) { return false; }

        return true;
    };

    /* find byte-aligned syncword (12 bits = 0xFFF) */
    for (int32_t i = 0; i <= nBytes - MIN_ADTS_HEADER_SIZE; i++) {
        if ((buf[i + 0] & SYNCWORDH) == SYNCWORDH && (buf[i + 1] & SYNCWORDL) == SYNCWORDL) {
            int32_t bytesAvailable = nBytes - i;
            if (!validate(&buf[i], bytesAvailable)) { continue; }

            int frame_length = ((buf[i + 3] & 0x03) << 11) | (buf[i + 4] << 3) | ((buf[i + 5] & 0xE0) >> 5);
            if (i + frame_length + 1 >= nBytes) {
                return -1; // Puffergrenze überschritten, kein gültiger Header
            }
            /* find a second byte-aligned syncword (12 bits = 0xFFF) */
            if ((buf[i + frame_length + 0] & SYNCWORDH) == SYNCWORDH && (buf[i + frame_length + 1] & SYNCWORDL) == SYNCWORDL) { return i; }
        }
    }

    return -1;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint8_t AACDecoder::getChannels() {
    return m_aacChannels;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t AACDecoder::getSampleRate() {
    return m_aacSamplerate;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t AACDecoder::getOutputSamples() {
    return m_validSamples;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint8_t AACDecoder::getBitsPerSample() {
    return 16;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t AACDecoder::getBitRate() {
    uint32_t br = getBitsPerSample() * getChannels() * getSampleRate();
    return (br / m_compressionRatio);
    ;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t AACDecoder::getAudioDataStart() {
    return 0; // nothing todo
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
uint32_t AACDecoder::getAudioFileDuration() {
    return 0; // nothing todo
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
const char* AACDecoder::getStreamTitle() {
    return nullptr; // nothing todo
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
const char* AACDecoder::whoIsIt() {
    return "AAC";
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
error_info_t AACDecoder::getErrorMessage(int8_t err) {
    return m_neaacdec->NeAACDecGetErrorMessage(abs(err));
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void AACDecoder::setAudioSpecificConfig(const uint8_t* asc, size_t len) {
    if (!asc || !len) {
        m_ascLen = 0;
        return;
    }
    if (len > sizeof(m_asc)) len = sizeof(m_asc);
    memcpy(m_asc, asc, len);
    m_ascLen = (uint8_t)len;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoder::decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf) {

    void* sample_buffer = outbuf;
    if (m_f_firstCall == false) {
        // R182 diag: 首次解码时打印 ASC 传递状态，定位《序言》为何不走 NEWAAC 初始化分支。
        AAC_LOG_WARN("R182diag decode first: rawParams={} ascLen={} asc0={:02X} asc1={:02X}",
                     (int)m_f_setRaWBlockParams, (int)m_ascLen,
                     (unsigned)m_asc[0], (unsigned)m_asc[1]);
        if (m_f_setRaWBlockParams) { // set raw AAC values, e.g. for M4A config.
            m_f_setRaWBlockParams = false;
            m_conf->defSampleRate = m_aacSamplerate;
            m_conf->outputFormat = FAAD_FMT_32BIT;
            m_conf->useOldADTSFormat = 1;
            m_conf->defObjectType = 2;
            m_neaacdec->NeAACDecSetConfiguration(m_hAac, m_conf);

            int8_t err = -1;
            if (m_ascLen > 2) {
                // R182（注释 R647 修正）：HE-AAC / SBR 流。ASC 里可能带 SBR 的
                // sync extension（如 13 90 56 e5 a0）宣告 SBR，但 R574 已关闭
                // SBR_DEC/PS_DEC——本固件里的 libfaad 没有 SBR 解码路径，这里喂
                // 原始 ASC 也不会启用 SBR，只走 LC 核心解码（半采样率出声、略闷）。
                // 传原始 ASC verbatim 的目的仅是对齐帧参数（SFI/声道/帧长）；
                // R182 时写的「libfaad has full SBR_DEC support」与现状不符，
                // 防再被拿来当「SBR 可用」的依据。
                err = m_neaacdec->NeAACDecInit2(m_hAac, m_asc, m_ascLen,
                                               &m_aacSamplerate, &m_aacChannels);
                AAC_LOG_WARN("NeAACDecInit2(original ASC) len={} err={} sr={} ch={}",
                             m_ascLen, (int)err, m_aacSamplerate, (unsigned)m_aacChannels);
                // R647 审查修复：C4 —— ASC 主 AOT=5（显式 SBR 信令的 HE-AAC v1）
                // 在 SBR_DEC 关闭的 libfaad 里 ObjectTypesTable[5]=0，Init2 直接
                // 失败、流无法起播。降级重试一次：把 m_asc 首字节高 5 位的 AOT
                // 改写为 2（LC）后原样重传（显式 SBR 信令头降级为裸 LC；若 ASC
                // 带 SBR 扩展字段，只改这一个字节、其余原样传——SBR_DEC 关闭路径
                // 对多出来的位不解析，GASpecificConfig 位移读数多数落回默认帧长
                // 1024，采样率/声道仍由正确位置的字段决定）。仅在「原样初始化已
                // 失败且首字节 AOT==5」时触发，其它 AOT 路径不经此分支；重试
                // 仍失败则与降级前同样报错，不会更糟。
                if (err != 0 && ((m_asc[0] >> 3) & 0x1F) == 5) {
                    m_asc[0] = (uint8_t)((2 << 3) | (m_asc[0] & 0x07));
                    err = m_neaacdec->NeAACDecInit2(m_hAac, m_asc, m_ascLen,
                                                   &m_aacSamplerate, &m_aacChannels);
                    AAC_LOG_WARN("AOT=5 降级 AAC-LC 重试 Init2: err={} sr={} ch={}",
                                 (int)err, m_aacSamplerate, (unsigned)m_aacChannels);
                }
            } else if (m_ascLen == 2) {
                // Plain AAC-LC: keep the original byte-for-byte behaviour so
                // episodes that already play cannot regress.
                uint8_t chCfg = (m_asc[1] >> 3) & 0x0F;
                if (!chCfg) chCfg = m_aacChannels ? m_aacChannels : 2;
                uint8_t sfi = (uint8_t)(((m_asc[0] & 0x07) << 1) | (m_asc[1] >> 7));
                if (sfi > 12) sfi = m_neaacdec->get_sr_index(m_aacSamplerate);
                uint8_t specificInfo[2];
                createAudioSpecificConfig(specificInfo, 2, sfi, chCfg);
                err = m_neaacdec->NeAACDecInit2(m_hAac, specificInfo, 2,
                                               &m_aacSamplerate, &m_aacChannels);
            } else {
                uint8_t specificInfo[2];
                createAudioSpecificConfig(specificInfo, m_aacProfile,
                                          m_neaacdec->get_sr_index(m_aacSamplerate), m_aacChannels);
                err = m_neaacdec->NeAACDecInit2(m_hAac, specificInfo, 2,
                                               &m_aacSamplerate, &m_aacChannels);
            }
            (void)err;
        } else {
            m_neaacdec->NeAACDecSetConfiguration(m_hAac, m_conf);
            int8_t err = m_neaacdec->NeAACDecInit(m_hAac, inbuf, *bytesLeft, &m_aacSamplerate, &m_aacChannels);
            (void)err;
        }
        m_f_firstCall = true;
    }

    m_neaacdec->NeAACDecDecode2(m_hAac, &m_frameInfo, inbuf, *bytesLeft, &sample_buffer, 4608 * 2 * sizeof(int32_t));
    *bytesLeft -= m_frameInfo.bytesconsumed;
    m_validSamples = m_frameInfo.samples;
    int8_t err = 0 - m_frameInfo.error;
    m_compressionRatio = (float)m_frameInfo.samples * 2 / m_frameInfo.bytesconsumed;
    if (err < 0) {
        if (err == -100)
            return AAC_ID3_HDR; // ID3 header found
        else {
            if (getErrorMessage(abs(err)).level == AAC_ERROR) AAC_LOG_ERROR("{}", getErrorMessage(abs(err)).text);
            if (getErrorMessage(abs(err)).level == AAC_WARN) AAC_LOG_WARN("{}", getErrorMessage(abs(err)).text);
            if (getErrorMessage(abs(err)).level == AAC_INFO) AAC_LOG_INFO("{}", getErrorMessage(abs(err)).text);
            if (getErrorMessage(abs(err)).level == AAC_DEBUG) AAC_LOG_DEBUG("{}", getErrorMessage(abs(err)).text);
            if (getErrorMessage(abs(err)).level == AAC_VERBOSE) AAC_LOG_VERBOSE("{}", getErrorMessage(abs(err)).text);
        }
    } else {
        if (m_aacChannels == 1 && !m_frameInfo.isPS) { // ESP32-S3 and -P4 has ParametricStereo activated
            for (int32_t i = m_validSamples - 1; i >= 0; i--) {
                int32_t sample = outbuf[i];
                outbuf[i * 2] = sample;
                outbuf[i * 2 + 1] = sample;
            }
        }
    }
    return err;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void AACDecoder::setRawBlockParams(uint8_t channels, uint32_t sampleRate, uint8_t dummy1, uint32_t profile, uint32_t dummy2) {
    m_f_setRaWBlockParams = true;
    m_aacChannels = channels;     // 1: Mono, 2: Stereo
    m_aacSamplerate = sampleRate; // 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000
    m_aacProfile = profile;       // 1: AAC Main, 2: AAC LC (Low Complexity), 3: AAC SSR (Scalable Sample Rate), 4: AAC LTP (Long Term Prediction)
    return;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
std::vector<uint32_t> AACDecoder::getMetadataBlockPicture() {
    std::vector<uint32_t> a;
    return a;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
const char* AACDecoder::arg1() { // AAC format
    m_arg1.assign("AAC HeaderFormat: ");
    if (m_frameInfo.header_type == 0)
        m_arg1.append("RAW");
    else if (m_frameInfo.header_type == 1)
        m_arg1.append("ADIF"); /* single ADIF header at the beginning of the file */
    else if (m_frameInfo.header_type == 2)
        m_arg1.append("ADTS"); /* ADTS header at the beginning of each frame */
    else
        m_arg1.append("unknown");
    return m_arg1.c_get();
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
const char* AACDecoder::arg2() {
    if (m_frameInfo.sbr == 1) return "upsampled SBR";
    if (m_frameInfo.sbr == 2) return "downsampled SBR";
    if (m_frameInfo.sbr == 3) return "no SBR used, but file is upsampled by a factor 2";
    return "without SBR";
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoder::val1() { // Parametric Stereo
    return m_frameInfo.isPS;
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoder::val2() { // Spectral Band Replication
    return m_frameInfo.sbr;  // NO_SBR           0 /* no SBR used in this file */
                             // SBR_UPSAMPLED    1 /* upsampled SBR used */
                             // SBR_DOWNSAMPLED  2 /* downsampled SBR used */
                             // NO_SBR_UPSAMPLED 3 /* no SBR used, but file is upsampled by a factor 2 anyway */
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void AACDecoder::createAudioSpecificConfig(uint8_t* config, uint8_t audioObjectType, uint8_t samplingFrequencyIndex, uint8_t channelConfiguration) {
    config[0] = (audioObjectType << 3) | (samplingFrequencyIndex >> 1);
    config[1] = (samplingFrequencyIndex << 7) | (channelConfiguration << 3);
}
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// extern uint8_t NeaacDecoder::get_sr_index(const uint32_t samplerate);
// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
