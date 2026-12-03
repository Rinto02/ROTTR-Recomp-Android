// S41: waveOut device queue (see waveout.h).
#include "audio/waveout.h"

#include <algorithm>

namespace rottr {

namespace {

float volumeGain(uint32_t leftRight) {
    const uint32_t left = leftRight & 0xFFFF;
    const uint32_t right = (leftRight >> 16) & 0xFFFF;
    const double average = (static_cast<double>(left) + right) / 2.0;
    return static_cast<float>(average / 65535.0);
}

}  // namespace

WaveOutDevice::WaveOutDevice(VoiceMixer& mixer) : mixer_(mixer) {}

WaveOutDevice::~WaveOutDevice() {
    for (Entry& entry : entries_) releaseVoice(entry);
    entries_.clear();
    hasCurrent_ = false;
}

void WaveOutDevice::releaseVoice(Entry& entry) {
    if (entry.voice != 0) {
        mixer_.removeVoice(entry.voice);
        entry.voice = 0;
    }
}

uint32_t WaveOutDevice::open(const PcmFormat& format) {
    if (open_) return kWaveMmsyserrAllocated;
    if (!pcmSupported(format)) return kWaveWaverrBadformat;
    // The engine mixes stereo; mono sources are duplicated by the mixer.
    if (format.channels == 0 || format.channels > 2)
        return kWaveWaverrBadformat;
    format_ = format;
    open_ = true;
    paused_ = false;
    volume_ = 0xFFFFFFFF;
    completedFrames_ = 0;
    entries_.clear();
    done_.clear();
    current_ = 0;
    hasCurrent_ = false;
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::close() {
    if (!open_) return kWaveMmsyserrInvalhandle;
    if (!entries_.empty() || hasCurrent_) return kWaveWaverrStillplaying;
    open_ = false;
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::prepareHeader(uint32_t flags,
                                      uint32_t* newFlags) const {
    if (!open_) return kWaveMmsyserrInvalhandle;
    uint32_t result = flags & ~(kWavehdrDone | kWavehdrInqueue);
    result |= kWavehdrPrepared;
    if (newFlags != nullptr) *newFlags = result;
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::unprepareHeader(uint64_t address, uint32_t flags,
                                        uint32_t* newFlags) {
    if (!open_) return kWaveMmsyserrInvalhandle;
    for (const Entry& entry : entries_) {
        if (entry.address == address) return kWaveWaverrStillplaying;
    }
    if ((flags & kWavehdrPrepared) == 0) return kWaveWaverrUnprepared;
    if (newFlags != nullptr) *newFlags = flags & ~kWavehdrPrepared;
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::writeHeader(uint64_t address, uint64_t data,
                                    uint32_t bytes, uint32_t flags,
                                    uint32_t* newFlags) {
    if (!open_) return kWaveMmsyserrInvalhandle;
    if ((flags & kWavehdrPrepared) == 0) return kWaveWaverrUnprepared;
    if (bytes == 0 || data == 0) return kWaveMmsyserrInvalparam;
    if ((flags & (kWavehdrBeginloop | kWavehdrEndloop)) != 0)
        return kWaveMmsyserrNotsupported;
    const uint32_t frameBytes = pcmFrameBytes(format_);
    if (frameBytes == 0 || bytes % frameBytes != 0)
        return kWaveWaverrBadformat;
    for (const Entry& entry : entries_)
        if (entry.address == address) return kWaveMmsyserrInvalparam;

    const VoiceMixer::VoiceId voice =
        mixer_.addVoice(format_, volumeGain(volume_));
    if (voice == 0) return kWaveMmsyserrNomem;
    if (!mixer_.attachGuestBuffer(voice, data, bytes)) {
        mixer_.removeVoice(voice);
        return kWaveMmsyserrInvalparam;
    }
    Entry entry;
    entry.address = address;
    entry.data = data;
    entry.bytes = bytes;
    entry.flags = (flags & ~(kWavehdrDone | kWavehdrInqueue)) |
                  kWavehdrPrepared | kWavehdrInqueue;
    entry.voice = voice;
    entries_.push_back(entry);
    if (!hasCurrent_) startNext();
    if (newFlags != nullptr) *newFlags = entry.flags;
    return kWaveMmsyserrNoerror;
}

void WaveOutDevice::startNext() {
    if (paused_) return;
    while (current_ < entries_.size() && entries_[current_].started) ++current_;
    if (current_ >= entries_.size()) return;
    Entry& entry = entries_[current_];
    if (entry.voice == 0) return;
    if (!mixer_.start(entry.voice)) {
        // Nothing decodable: finish it immediately instead of pretending to
        // play silence forever.
        entry.started = true;
        std::vector<Completed> out;
        finishCurrent(&out);
        done_.insert(done_.end(), out.begin(), out.end());
        return;
    }
    entry.started = true;
    hasCurrent_ = true;
}

void WaveOutDevice::finishCurrent(std::vector<Completed>* out) {
    if (current_ >= entries_.size()) {
        hasCurrent_ = false;
        return;
    }
    Entry& entry = entries_[current_];
    const uint32_t frameBytes = pcmFrameBytes(format_);
    if (entry.started && frameBytes != 0) {
        // Account only the frames that were really played, so position stays
        // truthful when a buffer is reset early.
        const uint64_t played = mixer_.samplesPlayed(entry.voice);
        const uint64_t frames = entry.bytes / frameBytes;
        completedFrames_ += played < frames ? played : frames;
    }
    const uint32_t doneFlags = (entry.flags | kWavehdrDone |
                                kWavehdrPrepared) &
                               ~kWavehdrInqueue;
    releaseVoice(entry);
    if (out != nullptr) out->push_back(Completed{entry.address, doneFlags});
    hasCurrent_ = false;
    ++current_;
}

uint32_t WaveOutDevice::pause() {
    if (!open_) return kWaveMmsyserrInvalhandle;
    paused_ = true;
    if (hasCurrent_ && current_ < entries_.size() &&
        entries_[current_].started) {
        mixer_.stop(entries_[current_].voice);
    }
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::restart() {
    if (!open_) return kWaveMmsyserrInvalhandle;
    paused_ = false;
    if (hasCurrent_ && current_ < entries_.size() &&
        entries_[current_].started) {
        mixer_.start(entries_[current_].voice);
    } else {
        startNext();
    }
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::reset() {
    if (!open_) return kWaveMmsyserrInvalhandle;
    paused_ = false;
    const uint32_t frameBytes = pcmFrameBytes(format_);
    for (Entry& entry : entries_) {
        if (entry.started && entry.voice != 0 && frameBytes != 0) {
            const uint64_t played = mixer_.samplesPlayed(entry.voice);
            const uint64_t frames = entry.bytes / frameBytes;
            completedFrames_ += played < frames ? played : frames;
        }
        const uint32_t doneFlags = (entry.flags | kWavehdrDone |
                                    kWavehdrPrepared) &
                                   ~kWavehdrInqueue;
        releaseVoice(entry);
        done_.push_back(Completed{entry.address, doneFlags});
    }
    entries_.clear();
    current_ = 0;
    hasCurrent_ = false;
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::setVolume(uint32_t leftRight) {
    if (!open_) return kWaveMmsyserrInvalhandle;
    volume_ = leftRight;
    const float gain = volumeGain(volume_);
    for (const Entry& entry : entries_)
        if (entry.voice != 0) mixer_.setVolume(entry.voice, gain);
    return kWaveMmsyserrNoerror;
}

uint32_t WaveOutDevice::positionBytes() const {
    if (!open_) return 0;
    uint64_t frames = completedFrames_;
    if (hasCurrent_ && current_ < entries_.size() &&
        entries_[current_].started && entries_[current_].voice != 0) {
        frames += mixer_.samplesPlayed(entries_[current_].voice);
    }
    const uint64_t bytes = frames * pcmFrameBytes(format_);
    return bytes > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes);
}

size_t WaveOutDevice::pendingHeaders() const {
    return entries_.size();
}

bool WaveOutDevice::playing() const {
    if (!open_ || paused_ || !hasCurrent_ || current_ >= entries_.size())
        return false;
    const Entry& entry = entries_[current_];
    return entry.started && entry.voice != 0 && mixer_.playing(entry.voice);
}

size_t WaveOutDevice::collectCompleted(std::vector<Completed>* out) {
    if (out == nullptr) return 0;
    size_t moved = 0;
    if (open_ && !paused_ && hasCurrent_ && current_ < entries_.size()) {
        Entry& entry = entries_[current_];
        const uint32_t frameBytes = pcmFrameBytes(format_);
        const uint64_t frames =
            frameBytes == 0 ? 0 : entry.bytes / frameBytes;
        if (entry.started && entry.voice != 0 &&
            (mixer_.samplesPlayed(entry.voice) >= frames ||
             !mixer_.playing(entry.voice))) {
            std::vector<Completed> finished;
            finishCurrent(&finished);
            for (const Completed& item : finished) {
                out->push_back(item);
                ++moved;
            }
            startNext();
        }
    }
    for (const Completed& item : done_) {
        out->push_back(item);
        ++moved;
    }
    done_.clear();
    return moved;
}

}  // namespace rottr
