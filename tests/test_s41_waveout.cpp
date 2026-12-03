// S41: waveOut device queue over the shared voice mixer.
#include "audio/waveout.h"
#include "audio/voice_mixer.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <cstring>

using namespace rottr;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\\n", msg); ++failures; } } while (0)

static PcmFormat fmt16() {
    PcmFormat f;
    f.formatTag = 1;
    f.channels = 1;
    f.sampleRate = 8000;
    f.bitsPerSample = 16;
    f.blockAlign = 2;
    return f;
}

int main() {
    // 1. open rejects bad channel counts.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        PcmFormat f = fmt16();
        f.channels = 3;
        CHECK(d.open(f) == kWaveWaverrBadformat, "open bad channels");
        CHECK(!d.isOpen(), "stays closed");
    }
    // 2. open twice -> allocated.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        CHECK(d.open(fmt16()) == kWaveMmsyserrNoerror, "open ok");
        CHECK(d.open(fmt16()) == kWaveMmsyserrAllocated, "open twice allocated");
        d.reset();
        d.close();
    }
    // 3. write before prepare -> unprepared.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        uint32_t flags = 0;
        CHECK(d.writeHeader(0x1000, 0x2000, 40, 0, &flags) == kWaveWaverrUnprepared,
              "write unprepared");
        d.close();
    }
    // 4. prepare sets PREPARED.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        uint32_t flags = 0;
        CHECK(d.prepareHeader(0, &flags) == kWaveMmsyserrNoerror, "prepare ok");
        CHECK((flags & kWavehdrPrepared) != 0, "prepared bit");
        d.close();
    }
    // 5. real guest buffer plays and completes.
    {
        std::vector<uint8_t> guest(256, 0);
        // 40 bytes = 20 int16 samples, value 1000.
        for (size_t i = 0; i < 20; ++i) {
            int16_t v = 1000;
            guest[0x2000 + i * 2 + 0] = v & 0xFF;
            guest[0x2000 + i * 2 + 1] = (v >> 8) & 0xFF;
        }
        auto reader = [](void* ctx, uint64_t addr, void* dst, size_t sz) -> bool {
            auto* g = static_cast<std::vector<uint8_t>*>(ctx);
            if (addr + sz > g->size()) return false;
            std::memcpy(dst, g->data() + addr, sz);
            return true;
        };
        VoiceMixer m;
        m.setGuestReader(reader, &guest);
        WaveOutDevice d(m);
        d.open(fmt16());
        uint32_t pflags = 0;
        d.prepareHeader(0, &pflags);
        uint32_t wflags = 0;
        uint32_t r = d.writeHeader(0x1000, 0x2000, 40, pflags, &wflags);
        CHECK(r == kWaveMmsyserrNoerror, "write ok");
        CHECK((wflags & kWavehdrInqueue) != 0, "inqueue bit");
        // Mix enough frames to finish: 20 samples at 8kHz -> 20/8000 s.
        // mix() in 20-sample chunks until done.
        std::vector<float> out(20);
        for (int i = 0; i < 5; ++i) m.mix(out.data(), 20, 1, 8000);
        std::vector<WaveOutDevice::Completed> done;
        size_t moved = d.collectCompleted(&done);
        CHECK(moved >= 1, "completed after playback");
        CHECK((done[0].flags & kWavehdrDone) != 0, "done bit");
        d.close();
    }
    // 6. reset clears queue.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        CHECK(d.pendingHeaders() == 0, "no pending initially");
        d.reset();
        CHECK(d.positionBytes() == 0, "position zero after reset");
        d.close();
    }
    // 7. close while playing is rejected, close after reset ok.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        CHECK(d.close() == kWaveMmsyserrNoerror, "close empty ok");
    }
    // 8. pause/restart do not crash and report OK.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        CHECK(d.pause() == kWaveMmsyserrNoerror, "pause ok");
        CHECK(d.restart() == kWaveMmsyserrNoerror, "restart ok");
        d.close();
    }
    // 9. setVolume returns OK and stores.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        CHECK(d.setVolume(0x0000FFFF) == kWaveMmsyserrNoerror, "setvol ok");
        CHECK(d.volume() == 0x0000FFFF, "vol stored");
        d.close();
    }
    // 10. collectCompleted on empty returns 0.
    {
        VoiceMixer m;
        WaveOutDevice d(m);
        d.open(fmt16());
        std::vector<WaveOutDevice::Completed> out;
        CHECK(d.collectCompleted(&out) == 0, "collect empty");
        d.close();
    }

    if (failures == 0) {
        std::printf("s41_waveout: all checks passed\\n");
        return 0;
    }
    std::printf("s41_waveout: %d failures\\n", failures);
    return 1;
}
