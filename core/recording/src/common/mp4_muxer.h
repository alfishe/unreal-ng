#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <fstream>

/// Native MP4 muxer for H.264/HEVC video with optional AAC audio
/// Writes ftyp, mdat, moov atoms in that order (moov at end for streaming writes)
class Mp4Muxer
{
public:
    enum class Codec { H264, HEVC };

    Mp4Muxer();
    ~Mp4Muxer();

    /// Times are in 1/1000 of a frame at @p fps (frame n = n * 1000); a frame rate of no whole number (a machine's
    /// 48.83 Hz) keeps its fraction to 1/1000 Hz
    bool open(const std::string& filename, Codec codec, uint32_t width, uint32_t height, double fps);

    /// Enable audio track (call before writing any frames)
    /// @param sampleRate Audio sample rate (e.g., 44100)
    /// @param channels Number of channels (1 or 2)
    /// @param audioSpecificConfig AAC AudioSpecificConfig (2 bytes for AAC-LC)
    void enableAudio(uint32_t sampleRate, uint32_t channels, const std::vector<uint8_t>& audioSpecificConfig);

    /// Write a video frame (decode order) with its presentation time in timescale units (frame n = n * 1000). Gaps are
    /// allowed (a picture that did not change is not sent: it lasts until the next one). The decode times are the
    /// presentation times sorted (from 0), each frame's duration runs to the next one's, the last one lasts a frame;
    /// ctts holds PTS - DTS (B-frame reordering)
    bool writeVideoFrame(const uint8_t* data, size_t size, bool keyframe, int64_t pts);

    /// Write an audio frame (raw AAC without ADTS header)
    /// @param data AAC frame data
    /// @param size Frame size in bytes
    /// @param pts Presentation timestamp in audio samples
    bool writeAudioFrame(const uint8_t* data, size_t size, int64_t pts);

    /// Legacy alias for writeVideoFrame
    bool writeFrame(const uint8_t* data, size_t size, bool keyframe, int64_t pts)
    { return writeVideoFrame(data, size, keyframe, pts); }

    bool close();

private:
    void writeFtyp();
    void writeMoov();
    struct VideoTiming;
    void writeVideoTrak(std::vector<uint8_t>& moov, uint32_t trackId, uint32_t duration, const VideoTiming& timing);
    void writeAudioTrak(std::vector<uint8_t>& moov, uint32_t trackId, uint32_t duration);
    void writeBox(const char* type, const std::vector<uint8_t>& data);
    void writeU8(std::vector<uint8_t>& buf, uint8_t val);
    void writeU16(std::vector<uint8_t>& buf, uint16_t val);
    void writeU32(std::vector<uint8_t>& buf, uint32_t val);
    void writeU64(std::vector<uint8_t>& buf, uint64_t val);
    void writeBytes(std::vector<uint8_t>& buf, const void* data, size_t len);
    void writeStr(std::vector<uint8_t>& buf, const char* str);

    // Extract parameter sets from Annex-B bitstream
    bool extractParameterSets(const uint8_t* data, size_t size);
    std::vector<uint8_t> convertAnnexBToAvcc(const uint8_t* data, size_t size);

    std::ofstream _file;
    Codec _codec = Codec::H264;
    uint32_t _width = 0;
    uint32_t _height = 0;
    uint32_t _timescale = 0;

    // Video track
    struct FrameInfo {
        uint64_t offset;
        uint32_t size;
        bool keyframe;
        int64_t pts;
    };
    std::vector<FrameInfo> _videoFrames;
    /// The decode times, durations and PTS - DTS offsets of _videoFrames, worked out at close (writeMoov)
    struct VideoTiming {
        std::vector<int64_t> dts;
        std::vector<uint32_t> durations;
        std::vector<int32_t> ctts;
        int64_t duration = 0;  ///< the track's: the last decode time plus the last duration
        bool hasCtts = false;
    };
    VideoTiming videoTiming() const;

    // Audio track
    struct AudioFrameInfo {
        uint64_t offset;
        uint32_t size;
        int64_t pts;  // In audio samples
    };
    std::vector<AudioFrameInfo> _audioFrames;
    bool _hasAudio = false;
    uint32_t _audioSampleRate = 0;
    uint32_t _audioChannels = 0;
    std::vector<uint8_t> _audioSpecificConfig;

    uint64_t _mdatStart = 0;
    uint64_t _mdatSize = 0;

    // Video parameter sets (SPS/PPS for H.264, VPS/SPS/PPS for HEVC)
    std::vector<uint8_t> _sps;
    std::vector<uint8_t> _pps;
    std::vector<uint8_t> _vps;
    bool _gotParams = false;
};
