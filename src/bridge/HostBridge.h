// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Bridge
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2024-2026 Bryan Biedenkapp, N2PLL
 *
 */
/**
 * @file HostBridge.h
 * @ingroup bridge
 * @file HostBridge.cpp
 * @ingroup bridge
 */
#if !defined(__HOST_BRIDGE_H__)
#define __HOST_BRIDGE_H__

#include "Defines.h"
#include "common/concurrent/deque.h"
#include "common/dmr/data/EmbeddedData.h"
#include "common/dmr/lc/LC.h"
#include "common/dmr/lc/PrivacyLC.h"
#include "common/nxdn/lc/RTCH.h"
#include "common/nxdn/Crypto.h"
#include "common/p25/Crypto.h"
#include "common/network/udp/Socket.h"
#include "common/network/RTPHeader.h"
#include "common/yaml/Yaml.h"
#include "common/RingBuffer.h"
#include "common/Timer.h"
#include "common/Clock.h"
#include "vocoder/MBEDecoder.h"
#include "vocoder/MBEEncoder.h"
#define MINIAUDIO_IMPLEMENTATION
#include "audio/miniaudio.h"
#include "mdc/mdc_decode.h"
#include "network/PeerNetwork.h"
#include "RtsPttController.h"
#include "CtsCorController.h"

#include <chrono>
#include <string>
#include <mutex>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#else
#include <pthread.h>
#endif // defined(_WIN32)

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

#define NO_BIT_STEAL 0

#define ECMODE_NOISE_SUPPRESS 0x40
#define ECMODE_AGC 0x2000

#define DECSTATE_SIZE 2048
#define ENCSTATE_SIZE 6144

#define USRP_HEADER_LENGTH 32

const uint8_t FULL_RATE_MODE = 0x00U;
const uint8_t HALF_RATE_MODE = 0x01U;

const uint8_t TX_MODE_DMR = 1U;
const uint8_t TX_MODE_P25 = 2U;
const uint8_t TX_MODE_ANALOG = 3U;
const uint8_t TX_MODE_NXDN = 4U;


// ---------------------------------------------------------------------------
//  Global Functions
// ---------------------------------------------------------------------------

/**
 * @brief Helper callback, called when audio data is available.
 * @param device
 * @param output
 * @param input
 * @param frameCount
 */
void audioCallback(ma_device* device, void* output, const void* input, ma_uint32 frameCount);

/**
 * @brief Helper callback, called when MDC packets are detected.
 * @param frameCount 
 * @param op MDC Opcode.
 * @param arg MDC Argument.
 * @param unitID Unit ID.
 * @param extra0 1st extra byte.
 * @param extra1 2nd extra byte.
 * @param extra2 3rd extra byte.
 * @param extra3 4th extra byte.
 * @param context 
 */
void mdcPacketDetected(int frameCount, mdc_u8_t op, mdc_u8_t arg, mdc_u16_t unitID,
    mdc_u8_t extra0, mdc_u8_t extra1, mdc_u8_t extra2, mdc_u8_t extra3, void* context);

// ---------------------------------------------------------------------------
//  Structure Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Represents the data required for a network packet handler thread.
 * @ingroup bridge
 */
struct NetPacketRequest {
    uint32_t srcId;                         //!< Source Address
    uint32_t dstId;                         //!< Destination Address

    network::frame::RTPHeader rtpHeader;    //!< RTP Header

    int pcmLength = 0U;                     //!< Length of PCM data buffer
    uint8_t* pcm = nullptr;                 //!< Raw PCM buffer
};

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief This class implements the core service logic.
 * @ingroup bridge
 */
class HOST_SW_API HostBridge {
public:
    /**
     * @brief Initializes a new instance of the HostBridge class.
     * @param confFile Full-path to the configuration file.
     */
    HostBridge(const std::string& confFile);
    /**
     * @brief Finalizes a instance of the HostBridge class.
     */
    ~HostBridge();

    /**
     * @brief Executes the main host processing loop.
     * @returns int Zero if successful, otherwise error occurred.
     */
    int run();

private:
    friend void ::audioCallback(ma_device* device, void* output, const void* input, ma_uint32 frameCount);
    friend void ::mdcPacketDetected(int frameCount, mdc_u8_t op, mdc_u8_t arg, mdc_u16_t unitID,
        mdc_u8_t extra0, mdc_u8_t extra1, mdc_u8_t extra2, mdc_u8_t extra3, void* context);

    const std::string& m_confFile;
    yaml::Node m_conf;

    network::PeerNetwork* m_network;
    network::udp::Socket* m_udpAudioSocket;

    uint32_t m_srcId;
    uint32_t m_srcIdOverride;
    bool m_overrideSrcIdFromMDC;
    bool m_overrideSrcIdFromUDP;
    bool m_resetCallForSourceIdChange;
    uint32_t m_dstId;
    uint8_t m_slot;

    std::string m_identity;

    uint32_t m_netId;
    uint32_t m_sysId;

    bool m_grantDemand;

    uint8_t m_txMode;
    bool m_duplicateToAnalog;
    uint16_t m_dupAnalogRtpSeq;

    float m_rxAudioGain;
    float m_vocoderDecoderAudioGain;
    bool m_vocoderDecoderAutoGain;

    float m_txAudioGain;
    float m_vocoderEncoderAudioGain;

    bool m_trace;
    bool m_debug;

    uint8_t m_tekAlgoId;
    uint16_t m_tekKeyId;
    bool m_requestedTek;

    p25::crypto::P25Crypto* m_p25Crypto;
    nxdn::crypto::NXDNCrypto* m_nxdnCrypto;
    uint8_t m_nxdnCipherType;

    bool m_localAudio;

    float m_voxSampleLevel;
    uint16_t m_dropTimeMS;
    Timer m_localDropTime;
    Timer m_udpDropTime;
    std::chrono::steady_clock::time_point m_lastUDPFrame;

    bool m_detectAnalogMDC1200;

    bool m_preambleLeaderTone;
    uint16_t m_preambleTone;
    uint16_t m_preambleLength;

    ma_context m_maContext;
    ma_device_info* m_maPlaybackDevices;
    ma_device_info* m_maCaptureDevices;
    ma_device_config m_maDeviceConfig;
    ma_device m_maDevice;

    ma_waveform m_maSineWaveform;
    ma_waveform_config m_maSineWaveConfig;

    RingBuffer<short> m_inputAudio;
    RingBuffer<short> m_outputAudio;
    concurrent::deque<NetPacketRequest*> m_udpPackets;

    vocoder::MBEDecoder* m_decoder;
    vocoder::MBEEncoder* m_encoder;

    mdc_decoder_t* m_mdcDecoder;
    
    bool m_udpAudio;
    bool m_udpMetadata;
    uint16_t m_udpSendPort;
    std::string m_udpSendAddress;
    uint16_t m_udpReceivePort;
    std::string m_udpReceiveAddress;

    bool m_udpRTPFrames;
    bool m_udpIgnoreRTPTiming;
    bool m_udpRTPContinuousSeq;
    bool m_udpUseULaw;
    bool m_udpUsrp;
    bool m_udpFrameTiming;
    uint32_t m_udpFrameTimeout;
    uint32_t m_udpFrameCnt;

    /*
    ** Digital Mobile Radio
    */

    dmr::data::EmbeddedData m_dmrEmbeddedData;
    dmr::lc::LC m_rxDMRLC;
    dmr::lc::PrivacyLC m_rxDMRPILC;
    uint8_t* m_ambeBuffer;
    uint32_t m_ambeCount;
    uint32_t m_dmrSeqNo;
    uint8_t m_dmrN;

    /*
    ** Project 25
    */

    p25::lc::LC m_rxP25LC;
    P25DEF::DUID::E m_rxP25LastDUID; // last accepted network LDU; TDU before voice.
    uint8_t* m_netLDU1;
    uint8_t* m_netLDU2;
    uint32_t m_p25SeqNo;
    uint8_t m_p25N;

    /*
    ** NXDN
    */

    nxdn::lc::RTCH m_rxNXDNLC;
    nxdn::lc::RTCH m_rxNXDNSACCHLC;
    uint8_t m_rxNXDNSACCHData[9U];
    uint8_t m_rxNXDNSACCHMask;
    bool m_rxNXDNPendingMI;
    uint8_t m_rxNXDNNextMI[nxdn::defines::MI_LENGTH_BYTES];
    uint8_t* m_nxdnAMBE;
    uint32_t m_nxdnSeqNo;
    uint8_t m_nxdnN;

    /*
    ** Analog
    */

    uint8_t m_analogN;

    // RTS PTT Control
    bool m_rtsPttEnable;
    std::string m_rtsPttPort;
    RtsPttController* m_rtsPttController;
    bool m_rtsPttActive;
    // Timestamp of last audio written to output and hold-off before clearing PTT
    system_clock::hrc::hrc_t m_lastAudioOut;
    uint32_t m_rtsPttHoldoffMs;

    // CTS COR Detection
    bool m_ctsCorEnable;
    std::string m_ctsCorPort;
    CtsCorController* m_ctsCorController;
    bool m_ctsCorActive;
    bool m_ctsCorInvert; // if true, COR LOW triggers (instead of HIGH)
    Timer m_ctsPadTimeout; // drives silence padding while CTS is active
    uint32_t m_ctsCorHoldoffMs; // hold-off time before clearing COR after it deasserts

    bool m_audioDetect;
    bool m_trafficFromUDP;
    uint32_t m_udpSrcId;
    uint32_t m_udpDstId;
    bool m_callInProgress;
    bool m_ignoreCall;
    uint8_t m_callAlgoId;
    uint64_t m_rxStartTime;
    uint32_t m_rxStreamId;
    uint32_t m_txStreamId;

    uint8_t m_detectedSampleCnt;

    Timer m_networkWatchdog;

    static bool s_running;

    bool m_rtpInitialFrame;
    uint16_t m_rtpSeqNo;
    uint32_t m_rtpTimestamp;

    uint16_t m_udpNetPktSeq;
    uint16_t m_udpNetLastPktSeq;

    uint32_t m_usrpSeqNo;

    static std::mutex s_audioMutex;
    static std::mutex s_networkMutex;

    void* m_decoderState;
    uint16_t m_dcMode;
    void* m_encoderState;
    uint16_t m_ecMode;

    bool m_useExternalVocoder;

    int m_frameLengthInBits;
    int m_frameLengthInBytes;

#if defined(_WIN32)
    HINSTANCE m_ambeDLL;

    typedef void(__cdecl* Tambe_init_dec)(void* state, short mode);
    typedef short(__cdecl* Tambe_get_dec_mode)(void* state);
    typedef uint32_t(__cdecl* Tambe_voice_dec)(short* samples, short sampleLength, short* packedCodeword, short bitSteal, uint16_t cmode, short n, void* state);
    typedef void(__cdecl* Tambe_init_enc)(void* state, short mode, short initialize);
    typedef short(__cdecl* Tambe_get_enc_mode)(void* state);
    typedef uint32_t(__cdecl* Tambe_voice_enc)(short* packedCodeword, short bitSteal, short* samples, short sampleLength, uint16_t cmode, short n, short, void* state);

    /**
     * @brief Helper to initialize the use of the external AMBE.DLL binary for DVSI USB-3000.
     */
    void initializeAMBEDLL();
#else
    void* m_ambeHandle;

    typedef void(*Tambe_init_dec)(void* state, short mode);
    typedef short(*Tambe_get_dec_mode)(void* state);
    typedef uint32_t(*Tambe_voice_dec)(short* samples, short sampleLength, short* packedCodeword, short bitSteal, uint16_t cmode, short n, void* state);
    typedef void(*Tambe_init_enc)(void* state, short mode, short initialize);
    typedef short(*Tambe_get_enc_mode)(void* state);
    typedef uint32_t(*Tambe_voice_enc)(short* packedCodeword, short bitSteal, short* samples, short sampleLength, uint16_t cmode, short n, short, void* state);

    /**
     * @brief Helper to initialize the use of the external AMBE binary for DVSI USB-3000.
     */
    void initializeAMBELib();
#endif // defined(_WIN32)
    /**
     * @brief Helper to determine whether the loaded external vocoder library provides the
     *  initialization and voice functions for both encoding and decoding.
     * @returns bool True if all required functions were resolved; otherwise, false.
     */
    bool hasExternalVocoderAPI() const;
    /**
     * @brief Initialize the AMBE decoder.
     * @param[out] state Buffer containing the decoder state to initialize.
     * @param mode AMBE mode; FULL (0) or HALF (1).
     */
    Tambe_init_dec ambe_init_dec;

    /**
     * @brief Get the current operating state of the AMBE decoder.
     * @param[out] state Buffer containing the decoder state.
     * @returns short Operational mode.
     */
    Tambe_get_dec_mode ambe_get_dec_mode;

    /**
     * @brief Decode AMBE codeword into PCM samples.
     * @param[out] samples Audio Output (in short samples)
     * @param[in] sampleLength Length of sample buffer.
     * @param[in] packedCodeword AMBE codewords.
     * @param[in] bitSteal
     * @param[in] cmode
     * @param[in] n
     * @param[in] state Buffer containing the decoder state.
     * @returns uint32_t
     */
    Tambe_voice_dec ambe_voice_dec;

    /**
     * @brief Initialize the AMBE decoder.
     * @param[out] state Buffer containing the ebncoder state to initialize.
     * @param mode AMBE mode; FULL (0) or HALF (1).
     * @param initialize Flag to initialize encoder state fully, 1 to initialize, 0 to not.
     */
    Tambe_init_enc ambe_init_enc;

    /**
     * @brief Get the current operating state of the AMBE encoder.
     * @param[out] state Buffer containing the decoder state.
     * @returns short Operational mode.
     */
    Tambe_get_enc_mode ambe_get_enc_mode;

    /**
     * @brief Decode AMBE codeword into PCM samples.
     * @param[out] packedCodeword AMBE codewords.
     * @param[in] bitSteal
     * @param[in] samples Audio Output (in short samples)
     * @param[in] sampleLength Length of sample buffer.
     * @param[in] cmode
     * @param[in] n
     * @param[in]
     * @param[in] state Buffer containing the decoder state.
     * @returns uint32_t
     */
    Tambe_voice_enc ambe_voice_enc;

    /**
     * @brief Helper to unpack the codeword bytes into codeword bits for use with the AMBE decoder.
     * @param[out] codewordBits Codeword bits.
     * @param[in] codeword Codeword bytes.
     * @param lengthInBytes Length of codeword in bytes.
     * @param lengthBits Length of codeword in bits.
     */
    void unpackBytesToBits(short* codewordBits, const uint8_t* codeword, int lengthBytes, int lengthBits);
    /**
     * @brief Helper to unpack the codeword bytes into codeword bits for use with the AMBE decoder.
     * @param[out] codewordBits Codeword bits.
     * @param[in] codeword Codeword bytes.
     * @param lengthInBytes Length of codeword in bytes.
     * @param lengthBits Length of codeword in bits.
     */
    void unpackBytesToBits(uint8_t* codewordBits, const uint8_t* codeword, int lengthBytes, int lengthBits);
    /**
     * @brief Decodes the given MBE codewords to PCM samples using the decoder mode.
     * @param[in] codeword 
     * @param codewordLength 
     * @param[out] samples 
     * @returns int 
     */
    int ambeDecode(const uint8_t* codeword, uint32_t codewordLength, short* samples);

    /**
     * @brief Helper to pack the codeword bits into codeword bytes for use with the AMBE encoder.
     * @param[in] codewordBits Codeword bits.
     * @param[out] codeword Codeword bytes.
     * @param lengthInBytes Length of codeword in bytes.
     * @param lengthBits Length of codeword in bits.
     */
    void packBitsToBytes(const short* codewordBits, uint8_t* codeword, int lengthBytes, int lengthBits);
    /**
     * @brief Helper to pack the codeword bits into codeword bytes for use with the AMBE encoder.
     * @param[in] codewordBits Codeword bits.
     * @param[out] codeword Codeword bytes.
     * @param lengthInBytes Length of codeword in bytes.
     * @param lengthBits Length of codeword in bits.
     */
    void packBitsToBytes(const uint8_t* codewordBits, uint8_t* codeword, int lengthBytes, int lengthBits);
    /**
     * @brief Encodes the given PCM samples using the encoder mode to MBE codewords.
     * @param[in] samples 
     * @param sampleLength 
     * @param[out] codeword 
     * @returns int
     */
    void ambeEncode(const short* samples, uint32_t sampleLength, uint8_t* codeword);

    /**
     * @brief Reads basic configuration parameters from the INI.
     * @returns bool True, if configuration was read successfully, otherwise false.
     */
    bool readParams();
    /**
     * @brief Initializes network connectivity.
     * @returns bool True, if network connectivity was initialized, otherwise false.
     */
    bool createNetwork();

    /**
     * @brief Helper to process UDP audio.
     */
    void processUDPAudio();

    /**
     * @brief Helper to write UDP audio to the UDP audio socket.
     * @param srcId Source ID.
     * @param dstId Destination ID.
     * @param pcm PCM audio buffer.
     * @param pcmLength Length of PCM audio buffer.
     */
    void writeUDPAudio(uint32_t srcId, uint32_t dstId, uint8_t* pcm, uint32_t pcmLength);

    /**
     * @brief Helper to process an In-Call Control message.
     * @param command In-Call Control Command.
     * @param dstId Destination ID.
     * @param slotNo DMR slot.
     */
    void processInCallCtrl(network::NET_ICC::ENUM command, uint32_t dstId, uint8_t slotNo);

    /**
     * @brief Helper to generate USRP end of transmission
     */
    void sendUsrpEot();

    /**
     * @brief Helper to generate the single-tone preamble tone.
     */
    void generatePreambleTone();

    /**
     * @brief Helper to generate outgoing RTP headers.
     * @param msgLen Message Length.
     * @param rtpSeq RTP Sequence.
     * @returns uint8_t* Buffer containing the encoded RTP headers.
     */
    uint8_t* generateRTPHeaders(uint8_t msgLen, uint16_t& rtpSeq);

    /**
     * @brief Helper to end a local or UDP call.
     * @param srcId 
     * @param dstId 
     */
    void callEnd(uint32_t srcId, uint32_t dstId);

    /**
     * @brief Helper to process a FNE KMM TEK response.
     * @param ki Key Item.
     * @param algId Algorithm ID.
     * @param keyLength Length of key in bytes.
     */
    void processTEKResponse(p25::kmm::KeyItem* ki, uint8_t algId, uint8_t keyLength);

    /**
     * @brief Helper to initialize RTS PTT control.
     * @returns bool True, if RTS PTT was initialized successfully, otherwise false.
     */
    bool initializeRtsPtt();
    /**
     * @brief Helper to initialize CTS COR detection.
     * @returns bool True, if CTS COR was initialized successfully, otherwise false.
     */
    bool initializeCtsCor();
    /**
     * @brief Helper to assert RTS PTT (start transmission).
     */
    void assertRtsPtt();
    /**
     * @brief Helper to deassert RTS PTT (stop transmission).
     */
    void deassertRtsPtt();

    /**
     * @brief Entry point to audio processing thread.
     * @param arg Instance of the thread_t structure.
     * @returns void* (Ignore)
     */
    static void* threadAudioProcess(void* arg);

    /**
     * @brief Entry point to UDP audio processing thread.
     * @param arg Instance of the thread_t structure.
     * @returns void* (Ignore)
     */
    static void* threadUDPAudioProcess(void* arg);

    /**
     * @brief Entry point to network processing thread.
     * @param arg Instance of the thread_t structure.
     * @returns void* (Ignore)
     */
    static void* threadNetworkProcess(void* arg);

    /**
     * @brief Helper to reset IMBE buffer with null frames.
     * @param data Buffer containing frame data.
     * @param encrypted Flag indicating whether or not the data is encrypted.
     */
    void resetWithNullAudio(uint8_t* data, bool encrypted);

    /**
     * @brief Helper to send silence audio frames.
     * @param srcId Source ID.
     * @param dstId Destination ID.
     */
    void padSilenceAudio(uint32_t srcId, uint32_t dstId);

    /**
     * @brief Entry point to call watchdog handler thread.
     * @param arg Instance of the thread_t structure.
     * @returns void* (Ignore)
     */
    static void* threadCallWatchdog(void* arg);
    /**
     * @brief Entry point to CTS COR monitor thread.
     * @param arg Instance of the thread_t structure.
     * @returns void* (Ignore)
     */
    static void* threadCtsCorMonitor(void* arg);

    // Digital Mobile Radio (HostBridge.DMR.cpp)
    /**
     * @brief Helper to process DMR network traffic.
     * @param buffer 
     * @param length 
     */
    void processDMRNetwork(uint8_t* buffer, uint32_t length);
    /**
     * @brief Helper to decode DMR network traffic audio frames.
     * @param ambe 
     * @param srcId 
     * @param dstId 
     * @param dmrN 
     */
    void decodeDMRAudioFrame(uint8_t* ambe, uint32_t srcId, uint32_t dstId, uint8_t dmrN);
    /**
     * @brief Helper to encode DMR network traffic audio frames.
     * @param pcm 
     * @param forcedSrcId 
     * @param forcedDstId 
     */
    void encodeDMRAudioFrame(uint8_t* pcm, uint32_t forcedSrcId = 0U, uint32_t forcedDstId = 0U);

    // Project 25 (HostBridge.P25.cpp)
    /**
     * @brief Helper to process P25 network traffic.
     * @param buffer 
     * @param length 
     */
    void processP25Network(uint8_t* buffer, uint32_t length);
    /**
     * @brief Helper to decode P25 network traffic audio frames.
     * @param ldu 
     * @param srcId 
     * @param dstId 
     * @param p25N LDU number, 1 or 2.
     * @param silence Emit silence while advancing the missing LDU audio interval.
     */
    void decodeP25AudioFrame(uint8_t* ldu, uint32_t srcId, uint32_t dstId, uint8_t p25N, bool silence = false);
    /**
     * @brief Helper to encode P25 network traffic audio frames.
     * @param pcm 
     * @param forcedSrcId 
     * @param forcedDstId 
     */
    void encodeP25AudioFrame(uint8_t* pcm, uint32_t forcedSrcId = 0U, uint32_t forcedDstId = 0U);
    /**
     * @brief Helper to encrypt a transmitted P25 IMBE codeword with the loaded TEK.
     *  The keystream advances by one IMBE frame per call, and after the last
     *  frame of an LDU2 the next MI and keystream are generated. When no TEK is
     *  loaded the codeword is left unchanged.
     * @param[in,out] imbe Raw IMBE codeword (RAW_IMBE_LENGTH_BYTES) to encrypt in place.
     * @param p25N Voice frame position within the LDU1/LDU2 superframe (0 - 17).
     */
    void cryptP25AudioFrame(uint8_t* imbe, uint8_t p25N);
    /**
     * @brief Helper to determine whether P25 encryption is configured but the TEK
     *  has not yet been received from the network.
     * @returns bool True if encrypted P25 transmission must be held; otherwise, false.
     */
    bool isP25TEKPending() const;

    // NXDN (HostBridge.NXDN.cpp)
    /**
     * @brief Helper to process NXDN network traffic.
     * @param buffer
     * @param length
     */
    void processNXDNNetwork(uint8_t* buffer, uint32_t length);
    /**
     * @brief Helper to decode NXDN network traffic audio frames.
     * @param frame
     * @param srcId
     * @param dstId
     * @param nxdnN
     */
    void decodeNXDNAudioFrame(uint8_t* frame, uint32_t srcId, uint32_t dstId, uint8_t nxdnN);
    /**
     * @brief Helper to encode NXDN network traffic audio frames.
     * @param pcm
     * @param forcedSrcId
     * @param forcedDstId
     */
    void encodeNXDNAudioFrame(uint8_t* pcm, uint32_t forcedSrcId = 0U, uint32_t forcedDstId = 0U);

    // Analog (HostBridge.Analog.cpp)
    /**
     * @brief Helper to process analog network traffic.
     * @param buffer
     * @param length
     */
    void processAnalogNetwork(uint8_t* buffer, uint32_t length);
    /**
     * @brief Helper to encode analog network traffic audio frames.
     * @param pcm
     * @param forcedSrcId
     * @param forcedDstId
     */
    void encodeAnalogAudioFrame(uint8_t* pcm, uint32_t forcedSrcId = 0U, uint32_t forcedDstId = 0U);
};

#endif // __HOST_BRIDGE_H__
