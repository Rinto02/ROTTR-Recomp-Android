// S41: waveOut device queue.
//
// WINMM's waveOut* API hands the host WAVEHDR blocks of PCM and expects them to
// play in order, to be marked WHDR_DONE when they finish, and to report real
// position, pause/restart/reset and volume. This class keeps that state over
// the shared voice mixer, so a written header really reaches the output ring.
//
// It is independent of guest memory (the caller reads/writes WAVEHDR) and of
// Android, so the queue logic is host-testable.
#pragma once

#include "voice_mixer.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rottr {

// WINMM result codes.
constexpr uint32_t kWaveMmsyserrNoerror = 0;
constexpr uint32_t kWaveMmsyserrBaddeviceid = 2;
constexpr uint32_t kWaveMmsyserrAllocated = 4;
constexpr uint32_t kWaveMmsyserrInvalhandle = 5;
constexpr uint32_t kWaveMmsyserrNodriver = 6;
constexpr uint32_t kWaveMmsyserrNomem = 7;
constexpr uint32_t kWaveMmsyserrNotsupported = 8;
constexpr uint32_t kWaveMmsyserrInvalparam = 11;
constexpr uint32_t kWaveWaverrBadformat = 32;
constexpr uint32_t kWaveWaverrStillplaying = 33;
constexpr uint32_t kWaveWaverrUnprepared = 34;

// WAVEHDR flag bits.
constexpr uint32_t kWavehdrDone = 0x00000001;
constexpr uint32_t kWavehdrPrepared = 0x00000002;
constexpr uint32_t kWavehdrBeginloop = 0x00000004;
constexpr uint32_t kWavehdrEndloop = 0x00000008;
constexpr uint32_t kWavehdrInqueue = 0x00000010;

class WaveOutDevice {
public:
    explicit WaveOutDevice(VoiceMixer& mixer);
    ~WaveOutDevice();

    WaveOutDevice(const WaveOutDevice&) = delete;
    WaveOutDevice& operator=(const WaveOutDevice&) = delete;

    // Opens a device for `format` (mono/stereo, 8..32-bit PCM or float).
    uint32_t open(const PcmFormat& format);
    // Fails with WAVERR_STILLPLAYING while any header is written or playing.
    uint32_t close();
    bool isOpen() const { return open_; }
    const PcmFormat& format() const { return format_; }

    // WAVEHDR flag transitions. Returns the documented error code on failure.
    uint32_t prepareHeader(uint32_t flags, uint32_t* newFlags) const;
    uint32_t unprepareHeader(uint64_t address, uint32_t flags,
                             uint32_t* newFlags);
    // Queues a prepared header; its guest data plays when the previous headers
    // finish. Returns WHDR_INQUEUE|WHDR_PREPARED in newFlags.
    uint32_t writeHeader(uint64_t address, uint64_t data, uint32_t bytes,
                         uint32_t flags, uint32_t* newFlags);

    uint32_t pause();
    uint32_t restart();
    // Stops playback and marks every queued header done.
    uint32_t reset();
    uint32_t setVolume(uint32_t leftRight);
    uint32_t volume() const { return volume_; }
    // Bytes of PCM played since the device was opened (or last reset).
    uint32_t positionBytes() const;
    size_t pendingHeaders() const;
    bool playing() const;

    struct Completed {
        uint64_t address = 0;
        uint32_t flags = 0;
    };
    // Moves finished headers (stopped or played to the end) into `out` so the
    // caller can write WHDR_DONE into guest memory.
    size_t collectCompleted(std::vector<Completed>* out);

private:
    struct Entry {
        uint64_t address = 0;
        uint64_t data = 0;
        uint32_t bytes = 0;
        uint32_t flags = 0;
        VoiceMixer::VoiceId voice = 0;
        bool started = false;
    };

    void startNext();
    void releaseVoice(Entry& entry);
    void finishCurrent(std::vector<Completed>* out);

    VoiceMixer& mixer_;
    PcmFormat format_{};
    bool open_ = false;
    bool paused_ = false;
    uint32_t volume_ = 0xFFFFFFFF;
    uint64_t completedFrames_ = 0;
    std::vector<Entry> entries_;
    size_t current_ = 0;
    bool hasCurrent_ = false;
    std::vector<Completed> done_;
};

}  // namespace rottr
