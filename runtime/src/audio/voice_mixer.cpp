// S40: PCM voice mixer (see voice_mixer.h).
#include "audio/voice_mixer.h"

#include <cmath>
#include <cstring>

namespace rottr {

namespace {

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool isFloatTag(uint16_t tag, uint16_t subTag) {
    if (tag == 3) return true;
    return tag == 0xFFFE && subTag == 3;
}

bool isPcmTag(uint16_t tag, uint16_t subTag) {
    if (tag == 1) return true;
    return tag == 0xFFFE && subTag == 1;
}

float gainFromDb(int32_t hundredthsDb) {
    if (hundredthsDb >= 0) return 1.0f;
    if (hundredthsDb <= -10000) return 0.0f;
    const double db = static_cast<double>(hundredthsDb) / 100.0;
    return static_cast<float>(std::pow(10.0, db / 20.0));
}

}  // namespace

bool parsePcmFormat(const void* bytes, size_t size, PcmFormat* out) {
    if (out == nullptr) return false;
    *out = PcmFormat{};
    if (bytes == nullptr || size < 16) return false;
    const uint8_t* p = static_cast<const uint8_t*>(bytes);
    PcmFormat format;
    format.formatTag = readU16(p + 0);
    format.channels = readU16(p + 2);
    format.sampleRate = readU32(p + 4);
    format.blockAlign = readU16(p + 12);
    format.bitsPerSample = readU16(p + 14);
    if (size >= 18) {
        const uint16_t cbSize = readU16(p + 16);
        if (format.formatTag == 0xFFFE && size >= 40 && cbSize >= 22) {
            // WAVEFORMATEXTENSIBLE: SubFormat is the first 16-bit half of the
            // Data1 GUID field at offset 24.
            format.subFormatTag = readU16(p + 24);
        }
    }
    if (format.channels == 0 || format.channels > 8) return false;
    if (format.sampleRate < 4000 || format.sampleRate > 384000) return false;
    if (format.bitsPerSample != 8 && format.bitsPerSample != 16 &&
        format.bitsPerSample != 24 && format.bitsPerSample != 32)
        return false;
    const uint32_t implied = static_cast<uint32_t>(format.channels) *
                             (format.bitsPerSample / 8u);
    if (format.blockAlign == 0)
        format.blockAlign = static_cast<uint16_t>(implied);
    else if (format.blockAlign != implied)
        return false;
    if (!isPcmTag(format.formatTag, format.subFormatTag) &&
        !isFloatTag(format.formatTag, format.subFormatTag))
        return false;
    *out = format;
    return true;
}

bool pcmSupported(const PcmFormat& format) {
    if (format.channels == 0 || format.channels > 8) return false;
    if (format.sampleRate == 0) return false;
    if (format.bitsPerSample != 8 && format.bitsPerSample != 16 &&
        format.bitsPerSample != 24 && format.bitsPerSample != 32)
        return false;
    if (!isPcmTag(format.formatTag, format.subFormatTag) &&
        !isFloatTag(format.formatTag, format.subFormatTag))
        return false;
    // 32-bit float only; 8/24-bit float has no defined layout here.
    if (isFloatTag(format.formatTag, format.subFormatTag) &&
        format.bitsPerSample != 32)
        return false;
    return true;
}

uint32_t pcmFrameBytes(const PcmFormat& format) {
    if (format.blockAlign != 0) return format.blockAlign;
    return static_cast<uint32_t>(format.channels) *
           (format.bitsPerSample / 8u);
}

float pcmVolumeToGain(int32_t hundredthsDb) {
    return gainFromDb(hundredthsDb);
}

namespace {

bool decodePcmFrame(const PcmFormat& format, const uint8_t* src, float* out) {
    const uint32_t channels = format.channels;
    const bool isFloat = isFloatTag(format.formatTag, format.subFormatTag);
    switch (format.bitsPerSample) {
        case 8:
            if (isFloat) return false;
            for (uint32_t c = 0; c < channels; ++c)
                out[c] = (static_cast<int>(src[c]) - 128) / 128.0f;
            return true;
        case 16:
            if (isFloat) return false;
            for (uint32_t c = 0; c < channels; ++c) {
                int16_t sample = static_cast<int16_t>(readU16(src + c * 2));
                out[c] = static_cast<float>(sample) / 32768.0f;
            }
            return true;
        case 24:
            if (isFloat) return false;
            for (uint32_t c = 0; c < channels; ++c) {
                const uint8_t* p = src + c * 3;
                int32_t sample = static_cast<int32_t>(
                        (static_cast<uint32_t>(p[0]) << 8) |
                        (static_cast<uint32_t>(p[1]) << 16) |
                        (static_cast<uint32_t>(p[2]) << 24));
                out[c] = static_cast<float>(sample / 256.0) / 8388608.0f;
            }
            return true;
        case 32:
            for (uint32_t c = 0; c < channels; ++c) {
                const uint32_t raw = readU32(src + c * 4);
                if (isFloat) {
                    float sample = 0.0f;
                    std::memcpy(&sample, &raw, sizeof(sample));
                    out[c] = sample;
                } else {
                    const int32_t sample = static_cast<int32_t>(raw);
                    out[c] = static_cast<float>(sample) / 2147483648.0f;
                }
            }
            return true;
        default:
            return false;
    }
}

// Adds one source frame into an interleaved output frame. Mono is duplicated
// into the first two output channels; other layouts map channel by channel.
void addMapped(float* out, uint32_t outChannels, const float* frame,
               uint32_t srcChannels, float gain) {
    if (srcChannels == 1) {
        const float value = frame[0] * gain;
        out[0] += value;
        if (outChannels > 1) out[1] += value;
        return;
    }
    const uint32_t mapped = srcChannels < outChannels ? srcChannels : outChannels;
    for (uint32_t c = 0; c < mapped; ++c) out[c] += frame[c] * gain;
}

}  // namespace

bool pcmToFloat(const PcmFormat& format, const void* src, size_t srcBytes,
                float* out, size_t outSamples, size_t* framesDecoded) {
    if (framesDecoded != nullptr) *framesDecoded = 0;
    if (src == nullptr || out == nullptr || outSamples == 0) return false;
    if (!pcmSupported(format)) return false;
    const uint32_t frameBytes = pcmFrameBytes(format);
    if (frameBytes == 0) return false;
    const size_t frames = srcBytes / frameBytes;
    const size_t samples = frames * format.channels;
    const size_t count = samples < outSamples ? samples : outSamples;
    const uint8_t* bytes = static_cast<const uint8_t*>(src);
    float frame[8];
    for (size_t i = 0; i + format.channels <= count; i += format.channels) {
        if (!decodePcmFrame(format, bytes + (i / format.channels) * frameBytes,
                            frame))
            return false;
        std::memcpy(out + i, frame, format.channels * sizeof(float));
    }
    if (framesDecoded != nullptr)
        *framesDecoded = count / format.channels;
    return true;
}

VoiceMixer& audioVoiceMixer() {
    static VoiceMixer mixer;
    return mixer;
}

void audioVoiceMix(float* out, size_t frames, uint32_t channels) {
    if (out == nullptr || frames == 0 || channels == 0) return;
    audioVoiceMixer().mix(out, frames, channels, 48000);
}

VoiceMixer::VoiceId VoiceMixer::addVoice(const PcmFormat& format,
                                         float volume) {
    if (!pcmSupported(format)) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const VoiceId id = nextId_++;
    Voice voice;
    voice.format = format;
    voice.volume = volume < 0.0f ? 0.0f : (volume > 1.0f ? 1.0f : volume);
    voices_.emplace(id, std::move(voice));
    return id;
}

bool VoiceMixer::removeVoice(VoiceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return voices_.erase(id) != 0;
}

bool VoiceMixer::hasVoice(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return voices_.find(id) != voices_.end();
}

bool VoiceMixer::submitSamples(VoiceId id, const float* samples,
                               size_t sampleCount, size_t frames,
                               uint32_t loopCount) {
    if (samples == nullptr || frames == 0) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end() || it->second.guest) return false;
    Voice& voice = it->second;
    if (sampleCount < frames * voice.format.channels) return false;
    voice.samples.insert(voice.samples.end(), samples,
                         samples + frames * voice.format.channels);
    voice.sampleFrames += frames;
    ++voice.queuedBuffers;
    if (loopCount != 0) {
        voice.loop = true;
        voice.loopsRemaining = loopCount;
    }
    return true;
}

bool VoiceMixer::attachGuestBuffer(VoiceId id, uint64_t address,
                                   size_t bytes) {
    if (address == 0 || bytes == 0) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    Voice& voice = it->second;
    voice.guest = true;
    voice.guestAddress = address;
    voice.guestBytes = bytes;
    voice.samples.clear();
    voice.sampleFrames = 0;
    voice.position = 0.0;
    voice.samplesPlayed = 0;
    voice.windowValid = false;
    return true;
}

bool VoiceMixer::setFormat(VoiceId id, const PcmFormat& format) {
    if (!pcmSupported(format)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    it->second.format = format;
    it->second.windowValid = false;
    return true;
}

bool VoiceMixer::start(VoiceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    Voice& voice = it->second;
    if (sourceFrames(voice) == 0) return false;
    if (voice.position >= static_cast<double>(sourceFrames(voice)))
        voice.position = 0.0;
    voice.playing = true;
    return true;
}

bool VoiceMixer::setLoop(VoiceId id, uint32_t loopCount) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    it->second.loop = loopCount != 0;
    it->second.loopsRemaining = loopCount;
    return true;
}

bool VoiceMixer::seek(VoiceId id, uint64_t frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    const size_t total = sourceFrames(it->second);
    it->second.position = static_cast<double>(total == 0 ? 0 : frame % total);
    it->second.windowValid = false;
    return true;
}

bool VoiceMixer::stop(VoiceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    it->second.playing = false;
    return true;
}

bool VoiceMixer::flush(VoiceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end() || it->second.guest) return false;
    Voice& voice = it->second;
    voice.samples.clear();
    voice.sampleFrames = 0;
    voice.queuedBuffers = 0;
    voice.position = 0.0;
    voice.loopsRemaining = 0;
    voice.loop = false;
    return true;
}

bool VoiceMixer::setVolume(VoiceId id, float volume) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    it->second.volume =
            volume < 0.0f ? 0.0f : (volume > 1.0f ? 1.0f : volume);
    return true;
}

float VoiceMixer::volume(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it == voices_.end() ? 0.0f : it->second.volume;
}

bool VoiceMixer::setFrequencyRatio(VoiceId id, float ratio) {
    if (!(ratio > 0.0f) || ratio > 64.0f) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return false;
    it->second.ratio = ratio;
    return true;
}

bool VoiceMixer::setMasterVolume(float volume) {
    std::lock_guard<std::mutex> lock(mutex_);
    masterVolume_ =
            volume < 0.0f ? 0.0f : (volume > 1.0f ? 1.0f : volume);
    return true;
}

float VoiceMixer::masterVolume() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return masterVolume_;
}

bool VoiceMixer::playing(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it != voices_.end() && it->second.playing;
}

bool VoiceMixer::looping(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it != voices_.end() && it->second.loop;
}

uint64_t VoiceMixer::samplesPlayed(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it == voices_.end() ? 0 : it->second.samplesPlayed;
}

uint32_t VoiceMixer::buffersQueued(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it == voices_.end() ? 0 : it->second.queuedBuffers;
}

uint32_t VoiceMixer::channels(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it == voices_.end() ? 0 : it->second.format.channels;
}

uint32_t VoiceMixer::sampleRate(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    return it == voices_.end() ? 0 : it->second.format.sampleRate;
}

uint64_t VoiceMixer::guestBytesPosition(VoiceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return 0;
    const Voice& voice = it->second;
    const size_t total = sourceFrames(voice);
    if (total == 0) return 0;
    const size_t frame = static_cast<size_t>(voice.position) % total;
    return static_cast<uint64_t>(frame) * pcmFrameBytes(voice.format);
}

void VoiceMixer::setGuestReader(GuestReader reader, void* context) {
    std::lock_guard<std::mutex> lock(mutex_);
    reader_ = reader;
    readerContext_ = context;
}

size_t VoiceMixer::sourceFrames(const Voice& voice) {
    const uint32_t frameBytes = pcmFrameBytes(voice.format);
    if (voice.guest)
        return frameBytes == 0 ? 0 : voice.guestBytes / frameBytes;
    return voice.sampleFrames;
}

bool VoiceMixer::fetchFrame(const Voice& voice, size_t index,
                            float* frame) const {
    if (voice.guest) {
        if (reader_ == nullptr) return false;
        const uint32_t frameBytes = pcmFrameBytes(voice.format);
        if (frameBytes == 0) return false;
        const size_t total = sourceFrames(voice);
        if (index >= total) return false;
        if (!voice.windowValid || index < voice.windowFrame ||
            index >= voice.windowFrame + voice.windowFrames) {
            const size_t remaining = total - index;
            const size_t want = remaining < 1024 ? remaining : 1024;
            const size_t bytes = want * frameBytes;
            voice.window.resize(bytes);
            if (!reader_(readerContext_,
                         voice.guestAddress + index * frameBytes,
                         voice.window.data(), bytes)) {
                voice.windowValid = false;
                return false;
            }
            voice.windowFrame = index;
            voice.windowFrames = want;
            voice.windowValid = true;
        }
        const size_t offset = (index - voice.windowFrame) * frameBytes;
        return decodePcmFrame(voice.format, voice.window.data() + offset,
                              frame);
    }
    if (index >= voice.sampleFrames) return false;
    const uint32_t channels = voice.format.channels;
    std::memcpy(frame, voice.samples.data() + index * channels,
                channels * sizeof(float));
    return true;
}

bool VoiceMixer::advanceLoop(Voice& voice, size_t totalFrames) {
    if (!voice.loop) {
        voice.playing = false;
        return false;
    }
    if (voice.loopsRemaining != 0 && voice.loopsRemaining != kInfiniteLoops) {
        if (--voice.loopsRemaining == 0) {
            voice.playing = false;
            voice.loop = false;
            return false;
        }
    }
    const size_t start = voice.loopStartFrame < totalFrames
                                 ? voice.loopStartFrame
                                 : 0;
    const size_t end = (voice.loopEndFrame > start &&
                        voice.loopEndFrame <= totalFrames)
                               ? voice.loopEndFrame
                               : totalFrames;
    const double span = static_cast<double>(end - start);
    if (span <= 0.0) {
        voice.playing = false;
        return false;
    }
    const double excess = voice.position - static_cast<double>(end);
    double wrapped = start + std::fmod(excess, span);
    if (wrapped < static_cast<double>(start)) wrapped = static_cast<double>(start);
    voice.position = wrapped;
    return true;
}

size_t VoiceMixer::mix(float* out, size_t frames, uint32_t outChannels,
                       uint32_t outSampleRate) {
    if (out == nullptr || frames == 0 || outChannels == 0 ||
        outSampleRate == 0)
        return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const float master = masterVolume_;
    size_t contributors = 0;
    float frame[8] = {0};
    for (auto& entry : voices_) {
        Voice& voice = entry.second;
        if (!voice.playing) continue;
        const size_t total = sourceFrames(voice);
        if (total == 0 || !pcmSupported(voice.format)) {
            voice.playing = false;
            continue;
        }
        if (voice.ratio <= 0.0f) voice.ratio = 1.0f;
        const double step = (static_cast<double>(voice.format.sampleRate) /
                             static_cast<double>(outSampleRate)) *
                            static_cast<double>(voice.ratio);
        if (!(step > 0.0) || step > 64.0) continue;
        const float gain = voice.volume * master;
        bool contributed = false;
        for (size_t f = 0; f < frames; ++f) {
            if (voice.position >= static_cast<double>(total)) {
                if (!advanceLoop(voice, total)) break;
                if (voice.position >= static_cast<double>(total)) break;
            }
            const size_t index = static_cast<size_t>(voice.position);
            if (!fetchFrame(voice, index, frame)) {
                voice.playing = false;
                break;
            }
            addMapped(out + f * outChannels, outChannels, frame,
                      voice.format.channels, gain);
            voice.position += step;
            ++voice.samplesPlayed;
            contributed = true;
        }
        if (!voice.loop && voice.position >= static_cast<double>(total))
            voice.playing = false;
        if (contributed) ++contributors;
    }
    return contributors;
}

size_t VoiceMixer::activeVoices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    for (const auto& entry : voices_)
        if (entry.second.playing) ++count;
    return count;
}

void VoiceMixer::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    voices_.clear();
    masterVolume_ = 1.0f;
}

}  // namespace rottr
