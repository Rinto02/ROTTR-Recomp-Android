// S40: XAudio2 / DirectSound voice mixing.
//
// Both guest audio APIs submit real PCM and expect it to be audible. This test
// drives the shared mixer directly: WAVEFORMATEX parsing, float conversion,
// volume/frequency, looping, stop/flush, guest-buffer playback through a
// fake reader (the DirectSound Lock path), and summing several voices.
#include "audio/guest_audio_structs.h"
#include "audio/voice_mixer.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

bool nearly(float a, float b, float epsilon = 1.0f / 32768.0f) {
    return std::fabs(a - b) <= epsilon;
}

// WAVEFORMATEX / WAVEFORMATEXTENSIBLE builders.
struct Wfx {
    std::vector<uint8_t> bytes;

    Wfx(uint16_t tag, uint16_t channels, uint32_t rate, uint16_t blockAlign,
        uint16_t bits) {
        bytes.resize(18, 0);
        std::memcpy(&bytes[0], &tag, 2);
        std::memcpy(&bytes[2], &channels, 2);
        std::memcpy(&bytes[4], &rate, 4);
        const uint32_t avg = rate * blockAlign;
        std::memcpy(&bytes[8], &avg, 4);
        std::memcpy(&bytes[12], &blockAlign, 2);
        std::memcpy(&bytes[14], &bits, 2);
    }

    Wfx& extensible(uint16_t subTag) {
        bytes.resize(40, 0);
        const uint16_t cbSize = 22;
        std::memcpy(&bytes[16], &cbSize, 2);
        const uint16_t validBits = static_cast<uint16_t>(
            bytes[14] | (bytes[15] << 8));
        std::memcpy(&bytes[18], &validBits, 2);
        std::memcpy(&bytes[24], &subTag, 2);
        return *this;
    }
};

std::vector<uint8_t> pcm16(std::initializer_list<int16_t> samples) {
    std::vector<uint8_t> bytes;
    bytes.reserve(samples.size() * 2);
    for (int16_t sample : samples) {
        bytes.push_back(static_cast<uint8_t>(sample & 0xFF));
        bytes.push_back(static_cast<uint8_t>((sample >> 8) & 0xFF));
    }
    return bytes;
}

// A guest buffer stand-in: the mixer reads it through the GuestReader hook,
// exactly like the DirectSound Lock memory.
struct GuestBuffer {
    std::vector<uint8_t> bytes;
    uint64_t base = 0x700000;
};

bool readGuest(void* context, uint64_t address, void* dst, size_t bytes) {
    GuestBuffer* buffer = static_cast<GuestBuffer*>(context);
    if (address < buffer->base) return false;
    const size_t offset = static_cast<size_t>(address - buffer->base);
    if (offset > buffer->bytes.size() ||
        bytes > buffer->bytes.size() - offset)
        return false;
    std::memcpy(dst, buffer->bytes.data() + offset, bytes);
    return true;
}

}  // namespace

int main() {
    // ---- 1. WAVEFORMATEX parsing ----.
    {
        Wfx stereo(1, 2, 48000, 4, 16);
        rottr::PcmFormat format;
        expect(rottr::parsePcmFormat(stereo.bytes.data(), stereo.bytes.size(),
                                     &format),
               "a 16-bit stereo PCM format parses");
        expect(format.channels == 2 && format.sampleRate == 48000 &&
                       format.bitsPerSample == 16,
               "the parsed format keeps channels, rate and depth");
        expect(rottr::pcmSupported(format), "16-bit stereo PCM is mixable");

        Wfx floatStereo(3, 2, 44100, 8, 32);
        expect(rottr::parsePcmFormat(floatStereo.bytes.data(),
                                     floatStereo.bytes.size(), &format),
               "a float32 format parses");
        expect(rottr::pcmSupported(format), "float32 is mixable");

        Wfx ext(0xFFFE, 1, 22050, 2, 16);
        ext.extensible(1);
        expect(rottr::parsePcmFormat(ext.bytes.data(), ext.bytes.size(),
                                     &format),
               "an extensible PCM format parses");
        expect(format.subFormatTag == 1 && format.channels == 1,
               "the extensible sub-format and mono layout are read");

        Wfx badAlign(1, 2, 48000, 3, 16);  // 3 bytes cannot be stereo 16-bit
        expect(!rottr::parsePcmFormat(badAlign.bytes.data(),
                                      badAlign.bytes.size(), &format),
               "an inconsistent block align is rejected");

        Wfx compressed(2, 1, 22050, 256, 4);
        expect(!rottr::parsePcmFormat(compressed.bytes.data(),
                                      compressed.bytes.size(), &format),
               "an unsupported codec is rejected instead of guessed");

        expect(!rottr::parsePcmFormat(nullptr, 0, &format),
               "a null format is rejected");
        uint8_t shortBytes[4] = {1, 0, 2, 0};
        expect(!rottr::parsePcmFormat(shortBytes, sizeof(shortBytes), &format),
               "a truncated format is rejected");
    }

    // ---- 2. PCM conversion to float ----.
    {
        rottr::PcmFormat format;
        Wfx wfx(1, 2, 48000, 4, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const std::vector<uint8_t> data = pcm16({0, 16384, -32768, 32767});
        float out[4] = {0};
        size_t decoded = 0;
        expect(rottr::pcmToFloat(format, data.data(), data.size(), out, 4,
                                 &decoded),
               "16-bit PCM converts");
        expect(decoded == 2, "two whole frames were decoded");
        expect(out[0] == 0.0f && nearly(out[1], 0.5f),
               "16-bit values scale to -1..1");
        expect(nearly(out[2], -1.0f) && out[3] > 0.999f,
               "the 16-bit extremes map to -1 and just under 1");

        // 8-bit PCM is unsigned.
        rottr::PcmFormat u8;
        Wfx wfx8(1, 1, 8000, 1, 8);
        rottr::parsePcmFormat(wfx8.bytes.data(), wfx8.bytes.size(), &u8);
        const uint8_t samples8[3] = {0, 128, 255};
        float values8[3] = {0};
        expect(rottr::pcmToFloat(u8, samples8, sizeof(samples8), values8, 3,
                                 nullptr),
               "8-bit PCM converts");
        expect(nearly(values8[0], -1.0f, 0.01f) && values8[1] == 0.0f &&
                       nearly(values8[2], 0.9921875f, 0.01f),
               "unsigned 8-bit PCM is centred at 128");

        // 24-bit PCM sign extension.
        rottr::PcmFormat s24;
        Wfx wfx24(1, 1, 48000, 3, 24);
        rottr::parsePcmFormat(wfx24.bytes.data(), wfx24.bytes.size(), &s24);
        const uint8_t samples24[6] = {0x00, 0x00, 0x40,  // +0.5
                                      0x00, 0x00, 0xC0}; // -0.5
        float values24[2] = {0};
        expect(rottr::pcmToFloat(s24, samples24, sizeof(samples24), values24,
                                 2, nullptr),
               "24-bit PCM converts");
        expect(nearly(values24[0], 0.5f, 0.01f) &&
                       nearly(values24[1], -0.5f, 0.01f),
               "24-bit PCM is sign-extended");

        expect(!rottr::pcmToFloat(format, data.data(), data.size(), nullptr, 4,
                                  nullptr),
               "a null destination is refused");
    }

    // ---- 3. A voice reaches the output with volume ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 2, 48000, 4, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto id = mixer.addVoice(format, 0.5f);
        expect(id != 0, "a voice is created");
        const std::vector<uint8_t> data = pcm16({16384, 16384, 16384, 16384});
        float samples[4] = {0};
        size_t frames = 0;
        expect(rottr::pcmToFloat(format, data.data(), data.size(), samples, 4,
                                 &frames),
               "the submitted buffer decodes");
        expect(mixer.submitSamples(id, samples, 4, frames, 0),
               "the buffer is queued");
        expect(mixer.buffersQueued(id) == 1, "one buffer is queued");

        // Nothing is audible before Start.
        std::vector<float> out(2 * 2, 0.0f);
        expect(mixer.mix(out.data(), 2, 2, 48000) == 0,
               "a stopped voice contributes nothing");
        expect(out[0] == 0.0f, "a stopped voice leaves silence");

        expect(mixer.start(id), "the voice starts");
        expect(mixer.playing(id), "the voice reports playing");
        const size_t contributors = mixer.mix(out.data(), 2, 2, 48000);
        expect(contributors == 1, "the started voice mixes");
        // 0.5 source sample * 0.5 volume.
        expect(nearly(out[0], 0.25f) && nearly(out[2], 0.25f),
               "volume is applied to the mixed samples");
        expect(mixer.samplesPlayed(id) == 2, "two frames were consumed");
        expect(mixer.buffersQueued(id) == 1,
               "the queued buffer count is unchanged until it is flushed");
    }

    // ---- 4. Voices sum, and master volume scales the mix ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 48000, 2, 16);  // mono source into a stereo mix
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto first = mixer.addVoice(format, 1.0f);
        const auto second = mixer.addVoice(format, 1.0f);
        const std::vector<uint8_t> data = pcm16({16384, 16384});
        float samples[2] = {0};
        size_t frames = 0;
        rottr::pcmToFloat(format, data.data(), data.size(), samples, 2, &frames);
        mixer.submitSamples(first, samples, 2, frames, 0);
        mixer.submitSamples(second, samples, 2, frames, 0);
        mixer.start(first);
        mixer.start(second);
        std::vector<float> out(2 * 2, 0.0f);
        expect(mixer.mix(out.data(), 2, 2, 48000) == 2,
               "two voices contribute");
        expect(nearly(out[0], 1.0f) && nearly(out[2], 1.0f),
               "mono sources are summed into both stereo channels");
        mixer.setMasterVolume(0.5f);
        std::vector<float> quieter(2 * 2, 0.0f);
        mixer.setLoop(second, rottr::VoiceMixer::kInfiniteLoops);
        mixer.seek(first, 0);
        mixer.seek(second, 0);
        mixer.start(first);
        mixer.start(second);
        mixer.mix(quieter.data(), 2, 2, 48000);
        expect(nearly(quieter[0], 0.5f),
               "master volume scales the summed mix");
    }

    // ---- 5. Looping replays the buffer, a one-shot stops ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 48000, 2, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto id = mixer.addVoice(format, 1.0f);
        const std::vector<uint8_t> data = pcm16({8192, 8192});
        float samples[2] = {0};
        size_t frames = 0;
        rottr::pcmToFloat(format, data.data(), data.size(), samples, 2, &frames);
        mixer.submitSamples(id, samples, 2, frames,
                            rottr::VoiceMixer::kInfiniteLoops);
        expect(mixer.looping(id), "an infinite LoopCount marks the voice looping");
        mixer.start(id);
        std::vector<float> out(8, 0.0f);
        expect(mixer.mix(out.data(), 8, 1, 48000) == 1,
               "a looping voice keeps contributing");
        expect(nearly(out[0], 0.25f) && nearly(out[4], 0.25f),
               "the loop restarts the buffer");
        expect(mixer.playing(id), "a looping voice is still playing");
        expect(mixer.samplesPlayed(id) == 8, "every output frame advances it");

        // A one-shot voice stops at the end of its data.
        mixer.stop(id);
        const auto once = mixer.addVoice(format, 1.0f);
        mixer.submitSamples(once, samples, 2, frames, 0);
        mixer.start(once);
        std::vector<float> tail(8, 0.0f);
        mixer.mix(tail.data(), 8, 1, 48000);
        expect(!mixer.playing(once), "a one-shot voice stops after its samples");
        expect(nearly(tail[0], 0.25f) && nearly(tail[1], 0.25f) &&
                       tail[2] == 0.0f,
               "the one-shot plays exactly its samples");
        expect(mixer.samplesPlayed(once) == 2,
               "the one-shot consumed exactly two frames");
    }

    // ---- 6. Frequency ratio resamples without dropping samples ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 24000, 2, 16);  // half the output rate
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto id = mixer.addVoice(format, 1.0f);
        const std::vector<uint8_t> data = pcm16({8192, -8192});
        float samples[2] = {0};
        size_t frames = 0;
        rottr::pcmToFloat(format, data.data(), data.size(), samples, 2, &frames);
        mixer.submitSamples(id, samples, 2, frames, 0);
        mixer.start(id);
        std::vector<float> out(4, 0.0f);
        mixer.mix(out.data(), 4, 1, 48000);
        expect(nearly(out[0], 0.25f) && nearly(out[1], 0.25f),
               "a 24 kHz voice holds each sample for two 48 kHz frames");
        expect(nearly(out[2], -0.25f) && nearly(out[3], -0.25f),
               "the second sample follows");
        expect(mixer.setFrequencyRatio(id, 0.5f),
               "the frequency ratio is accepted");
        expect(!mixer.setFrequencyRatio(id, 0.0f) &&
                       !mixer.setFrequencyRatio(id, 1000.0f),
               "an unusable frequency ratio is refused");
    }

    // ---- 7. DirectSound guest buffer playback (Lock memory) ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 48000, 2, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto id = mixer.addVoice(format, 1.0f);
        GuestBuffer buffer;
        buffer.bytes = pcm16({16384, 0, 0, 0});
        mixer.setGuestReader(&readGuest, &buffer);
        expect(mixer.attachGuestBuffer(id, buffer.base, buffer.bytes.size()),
               "the guest buffer is attached");
        mixer.setLoop(id, rottr::VoiceMixer::kInfiniteLoops);
        expect(mixer.start(id), "the guest voice starts");
        std::vector<float> out(4, 0.0f);
        expect(mixer.mix(out.data(), 4, 1, 48000) == 1,
               "the guest voice mixes from guest memory");
        expect(nearly(out[0], 0.5f) && out[1] == 0.0f,
               "the guest samples are read in order");
        expect(mixer.guestBytesPosition(id) == 0,
               "the loop wrapped the byte cursor back to zero");

        // The guest rewrites the locked memory: playback must read the new
        // samples, because Lock handed it that exact memory.
        buffer.bytes = pcm16({-16384, -16384, -16384, -16384});
        mixer.seek(id, 0);
        std::vector<float> rewritten(2, 0.0f);
        mixer.mix(rewritten.data(), 2, 1, 48000);
        expect(nearly(rewritten[0], -0.5f),
               "a Lock rewrite is audible without a copy step");

        // A reader fault stops the voice instead of playing stale bytes.
        buffer.base = 0x900000;  // no longer maps to the buffer
        mixer.seek(id, 0);
        std::vector<float> silent(2, 0.0f);
        mixer.mix(silent.data(), 2, 1, 48000);
        expect(silent[0] == 0.0f, "a guest read fault contributes silence");
        expect(!mixer.playing(id), "a guest read fault stops the voice");
    }

    // ---- 8. Stop, flush and seek ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 48000, 2, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        const auto id = mixer.addVoice(format, 1.0f);
        const std::vector<uint8_t> data = pcm16({8192, 8192, 8192, 8192});
        float samples[4] = {0};
        size_t frames = 0;
        rottr::pcmToFloat(format, data.data(), data.size(), samples, 4, &frames);
        mixer.submitSamples(id, samples, 4, frames, 0);
        mixer.start(id);
        std::vector<float> out(2, 0.0f);
        mixer.mix(out.data(), 2, 1, 48000);
        expect(mixer.samplesPlayed(id) == 2, "two frames were played");
        expect(mixer.seek(id, 0), "the cursor can be repositioned");
        expect(mixer.samplesPlayed(id) == 2,
               "seeking does not rewrite the played-samples counter");
        expect(mixer.stop(id), "the voice stops");
        expect(mixer.mix(out.data(), 2, 1, 48000) == 0,
               "a stopped voice is silent");
        expect(mixer.flush(id), "the queue can be flushed");
        expect(mixer.buffersQueued(id) == 0, "flushing empties the queue");
        expect(!mixer.start(id), "a flushed voice has nothing to play");
        expect(mixer.removeVoice(id), "the voice can be destroyed");
        expect(!mixer.hasVoice(id), "a destroyed voice is gone");
    }

    // ---- 9. Degenerate calls are refused, not faked ----.
    {
        rottr::VoiceMixer mixer;
        rottr::PcmFormat format;
        Wfx wfx(1, 1, 48000, 2, 16);
        rottr::parsePcmFormat(wfx.bytes.data(), wfx.bytes.size(), &format);
        float sample = 0.0f;
        expect(mixer.mix(nullptr, 4, 2, 48000) == 0, "a null mix is refused");
        expect(mixer.mix(&sample, 0, 2, 48000) == 0,
               "a zero-frame mix is refused");
        expect(mixer.mix(&sample, 1, 0, 48000) == 0,
               "a zero-channel mix is refused");
        expect(mixer.start(9999) == false, "an unknown voice cannot start");
        expect(mixer.submitSamples(9999, &sample, 1, 1, 0) == false,
               "an unknown voice cannot be fed");
        expect(mixer.addVoice(format, 1.0f) != 0, "a valid voice is created");
    }

    // ---- 10. Guest structure offsets (Win64 ABI) ----.
    {
        uint8_t bufferImage[48] = {0};
        const uint32_t flags = 0x0040;      // XAUDIO2_END_OF_STREAM
        const uint32_t bytes = 2048;
        const uint64_t data = 0x1234567890ull;
        const uint32_t playBegin = 0, playLength = 0;
        const uint32_t loopBegin = 0, loopLength = 512, loopCount = 255;
        const uint64_t context = 0xABCDEF;    // pContext at offset 40
        std::memcpy(bufferImage + 0, &flags, 4);
        std::memcpy(bufferImage + 4, &bytes, 4);
        std::memcpy(bufferImage + 8, &data, 8);
        std::memcpy(bufferImage + 16, &playBegin, 4);
        std::memcpy(bufferImage + 20, &playLength, 4);
        std::memcpy(bufferImage + 24, &loopBegin, 4);
        std::memcpy(bufferImage + 28, &loopLength, 4);
        std::memcpy(bufferImage + 32, &loopCount, 4);
        std::memcpy(bufferImage + 40, &context, 8);
        rottr::XAudio2BufferInfo info;
        expect(rottr::parseXAudio2Buffer(bufferImage, sizeof(bufferImage),
                                         &info),
               "an XAUDIO2_BUFFER image parses");
        expect(info.flags == flags && info.audioBytes == bytes,
               "XAUDIO2_BUFFER Flags and AudioBytes keep their offsets");
        expect(info.pAudioData == data,
               "XAUDIO2_BUFFER pAudioData sits at offset 8");
        expect(info.loopLength == loopLength && info.loopCount == loopCount,
               "XAUDIO2_BUFFER loop fields sit at 28 and 32");
        expect(info.pContext == context,
               "XAUDIO2_BUFFER pContext sits at offset 40");
        expect(!rottr::parseXAudio2Buffer(bufferImage, 47, &info),
               "a truncated XAUDIO2_BUFFER is refused");

        uint8_t state[24] = {0xEE};
        rottr::writeXAudio2VoiceState(state, sizeof(state), 0x11, 3,
                                      48000ull * 60ull);
        uint32_t queued = 0;
        uint64_t played = 0;
        uint64_t stateContext = 0;
        std::memcpy(&stateContext, state + 0, 8);
        std::memcpy(&queued, state + 8, 4);
        std::memcpy(&played, state + 16, 8);
        expect(stateContext == 0x11 && queued == 3 && played == 2880000,
               "XAUDIO2_VOICE_STATE fields sit at 0, 8 and 16");
        uint8_t smallState[12] = {0};
        rottr::writeXAudio2VoiceState(smallState, sizeof(smallState), 7, 2,
                                      99);
        std::memcpy(&queued, smallState + 8, 4);
        expect(queued == 2,
               "the voice state writer clamps to the caller's buffer");

        uint8_t descImage[40] = {0};
        const uint32_t descSize = 36;
        const uint32_t descFlags = 0x000000C0;  // CTRLVOLUME | CTRLPAN
        const uint32_t descBytes = 48000;
        const uint64_t formatPtr = 0xCAFE;
        std::memcpy(descImage + 0, &descSize, 4);
        std::memcpy(descImage + 4, &descFlags, 4);
        std::memcpy(descImage + 8, &descBytes, 4);
        std::memcpy(descImage + 16, &formatPtr, 8);
        rottr::DirectSoundBufferDesc desc;
        expect(rottr::parseDirectSoundBufferDesc(descImage, sizeof(descImage),
                                                 &desc),
               "a DSBUFFERDESC image parses");
        expect(desc.flags == descFlags && desc.bufferBytes == descBytes,
               "DSBUFFERDESC dwFlags and dwBufferBytes keep their offsets");
        expect(desc.formatPtr == formatPtr,
               "DSBUFFERDESC lpwfxFormat sits at offset 16");
        const uint32_t tinySize = 8;
        std::memcpy(descImage + 0, &tinySize, 4);
        expect(!rottr::parseDirectSoundBufferDesc(descImage,
                                                  sizeof(descImage), &desc),
               "a DSBUFFERDESC that does not cover lpwfxFormat is refused");
        expect(!rottr::parseDirectSoundBufferDesc(descImage, 39, &desc),
               "a truncated DSBUFFERDESC is refused");
    }

    if (g_failures == 0) std::printf("S40 voice mixer: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
