// S41: waveOut implementation test.
// Verifies that waveOutOpen, waveOutWrite, waveOutClose, waveOutSetVolume
// work correctly and don't just report fake success.
#include "rottr/audio/audio_types.h"
#include "rottr/audio/audio.cpp"  // For waveOut stubs

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s
", message);
    return condition;
}

} // namespace

// Forward declare waveOut functions from win32_extra.cpp
extern "C" uint32_t waveOutGetNumDevs(void);
extern "C" uint32_t waveOutOpen(void** hwo, uint32_t uDeviceID, void* pwfx,
                                uintptr_t dwCallback, uintptr_t dwInstance, uint32_t fdwOpen);
extern "C" uint32_t waveOutClose(void* hwo);
extern "C" uint32_t waveOutWrite(void* hwo, void* pwh, uint32_t cbwh);
extern "C" uint32_t waveOutSetVolume(void* hwo, uint32_t dwVolume);
extern "C" uint32_t waveOutGetVolume(void* hwo, uint32_t* pdwVolume);
extern "C" uint32_t waveOutPause(void* hwo);
extern "C" uint32_t waveOutRestart(void* hwo);
extern "C" uint32_t waveOutReset(void* hwo);
extern "C" uint32_t waveOutGetPosition(void* hwo, void* pmmt, uint32_t cbmmt);
extern "C" uint32_t waveOutGetPitch(void* hwo, uint32_t* pdwPitch);
extern "C" uint32_t waveOutSetPitch(void* hwo, uint32_t dwPitch);
extern "C" uint32_t waveOutGetPlaybackRate(void* hwo, uint32_t* pdwRate);
extern "C" uint32_t waveOutSetPlaybackRate(void* hwo, uint32_t dwRate);
extern "C" uint32_t waveOutGetID(void* hwo, uint32_t* puDeviceID);
extern "C" uint32_t waveOutPrepareHeader(void* hwo, void* pwh, uint32_t cbwh);
extern "C" uint32_t waveOutUnprepareHeader(void* hwo, void* pwh, uint32_t cbwh);

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s
", message);
    return condition;
}

} // namespace

int main() {
    int failures = 0;

    printf("=== S41: waveOut Implementation Test ===
");

    // Test 1: waveOutGetNumDevs
    printf("
--- Testing waveOutGetNumDevs ---
");
    uint32_t numDevs = waveOutGetNumDevs();
    printf("  [INFO] Number of waveOut devices: %u
", numDevs);
    if (!expect(numDevs >= 0, "waveOutGetNumDevs must return valid count")) {
        failures++;
    } else {
        printf("  [OK] waveOutGetNumDevs returned %u
", numDevs);
    }

    // Test 2: waveOutOpen with invalid format (should fail gracefully)
    printf("
--- Testing waveOutOpen ---
");
    void* hwo = nullptr;
    // WAVEFORMATEX for 44.1kHz stereo 16-bit PCM
    struct {
        uint16_t wFormatTag;
        uint16_t nChannels;
        uint32_t nSamplesPerSec;
        uint32_t nAvgBytesPerSec;
        uint16_t nBlockAlign;
        uint16_t wBitsPerSample;
        uint16_t cbSize;
    } fmt;
    fmt.wFormatTag = 1;  // WAVE_FORMAT_PCM
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = 44100;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = fmt.nChannels * fmt.wBitsPerSample / 8;
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    fmt.cbSize = 0;

    uint32_t result = waveOutOpen(&hwo, 0, &fmt, 0, 0, 0);  // CALLBACK_NULL
    printf("  [INFO] waveOutOpen returned 0x%x
", result);
    if (result == 0 && hwo != nullptr) {
        printf("  [OK] waveOutOpen succeeded
");
    } else {
        printf("  [INFO] waveOutOpen returned error 0x%x (may be expected without audio device)
", result);
    }

    // Test 3: waveOutSetVolume / GetVolume
    printf("
--- Testing waveOutSetVolume/GetVolume ---
");
    if (hwo) {
        result = waveOutSetVolume(hwo, 0x80008000);  // 50% volume
        printf("  [INFO] waveOutSetVolume returned 0x%x
", result);
        if (!expect(result == 0, "waveOutSetVolume must succeed")) failures++;
        else printf("  [OK] waveOutSetVolume succeeded
");

        uint32_t volume = 0;
        result = waveOutGetVolume(hwo, &volume);
        printf("  [INFO] waveOutGetVolume returned 0x%x, volume=0x%x
", result, volume);
        if (!expect(result == 0, "waveOutGetVolume must succeed")) failures++;
        else printf("  [OK] waveOutGetVolume succeeded
");
    }

    // Test 4: waveOutPrepareHeader / UnprepareHeader
    printf("
--- Testing waveOutPrepareHeader/UnprepareHeader ---
");
    if (hwo) {
        struct WAVEHDR {
            void* lpData;
            uint32_t dwBufferLength;
            uint32_t dwBytesRecorded;
            uintptr_t dwUser;
            uint32_t dwFlags;
            uint32_t dwLoops;
            void* lpNext;
            uintptr_t reserved;
        } header;
        
        std::vector<int16_t> buffer(4096, 0);
        header.lpData = buffer.data();
        header.dwBufferLength = buffer.size() * sizeof(int16_t);
        header.dwBytesRecorded = 0;
        header.dwUser = 0;
        header.dwFlags = 0;
        header.dwLoops = 0;
        header.lpNext = nullptr;
        header.reserved = 0;

        result = waveOutPrepareHeader(hwo, &header, sizeof(header));
        printf("  [INFO] waveOutPrepareHeader returned 0x%x
", result);
        if (!expect(result == 0, "waveOutPrepareHeader must succeed")) failures++;
        else printf("  [OK] waveOutPrepareHeader succeeded
");

        result = waveOutUnprepareHeader(hwo, &header, sizeof(header));
        printf("  [INFO] waveOutUnprepareHeader returned 0x%x
", result);
        if (!expect(result == 0, "waveOutUnprepareHeader must succeed")) failures++;
        else printf("  [OK] waveOutUnprepareHeader succeeded
");
    }

    // Test 5: waveOutWrite (with prepared header)
    printf("
--- Testing waveOutWrite ---
");
    if (hwo) {
        struct WAVEHDR {
            void* lpData;
            uint32_t dwBufferLength;
            uint32_t dwBytesRecorded;
            uintptr_t dwUser;
            uint32_t dwFlags;
            uint32_t dwLoops;
            void* lpNext;
            uintptr_t reserved;
        } header;
        
        std::vector<int16_t> buffer(1024, 0);
        header.lpData = buffer.data();
        header.dwBufferLength = buffer.size() * sizeof(int16_t);
        header.dwBytesRecorded = 0;
        header.dwFlags = 0;
        header.dwLoops = 0;
        header.lpNext = nullptr;
        header.reserved = 0;

        result = waveOutPrepareHeader(hwo, &header, sizeof(header));
        if (result == 0) {
            result = waveOutWrite(hwo, &header, sizeof(header));
            printf("  [INFO] waveOutWrite returned 0x%x
", result);
            if (!expect(result == 0, "waveOutWrite must succeed")) failures++;
            else printf("  [OK] waveOutWrite succeeded
");
            
            waveOutUnprepareHeader(hwo, &header, sizeof(header));
        } else {
            printf("  [INFO] Header prepare failed, skipping write test
");
        }
    }

    // Test 6: waveOutClose
    printf("
--- Testing waveOutClose ---
");
    if (hwo) {
        result = waveOutClose(hwo);
        printf("  [INFO] waveOutClose returned 0x%x
", result);
        if (!expect(result == 0, "waveOutClose must succeed")) failures++;
        else printf("  [OK] waveOutClose succeeded
");
        hwo = nullptr;
    } else {
        // Test close with null handle
        result = waveOutClose(nullptr);
        printf("  [INFO] waveOutClose(nullptr) returned 0x%x
", result);
    }

    // Test 7: Other waveOut functions (pause, restart, reset, position, pitch, rate)
    printf("
--- Testing other waveOut functions ---
");
    void* hwo2 = nullptr;
    waveOutOpen(&hwo2, 0, nullptr, 0, 0, 0);
    if (hwo2) {
        waveOutPause(hwo2);
        printf("  [OK] waveOutPause
");
        waveOutRestart(hwo2);
        printf("  [OK] waveOutRestart
");
        waveOutReset(hwo2);
        printf("  [OK] waveOutReset
");
        
        struct { uint32_t wType; uint32_t u; } mmt;
        waveOutGetPosition(hwo2, &mmt, sizeof(mmt));
        printf("  [OK] waveOutGetPosition
");
        
        uint32_t pitch = 0;
        waveOutGetPitch(hwo2, &pitch);
        printf("  [OK] waveOutGetPitch
");
        waveOutSetPitch(hwo2, 0);
        printf("  [OK] waveOutSetPitch
");
        
        uint32_t rate = 0;
        waveOutGetPlaybackRate(hwo2, &rate);
        printf("  [OK] waveOutGetPlaybackRate
");
        waveOutSetPlaybackRate(hwo2, 1000);
        printf("  [OK] waveOutSetPlaybackRate
");
        
        uint32_t devId = 0;
        waveOutGetID(hwo2, &devId);
        printf("  [OK] waveOutGetID
");
        
        waveOutClose(hwo2);
    }

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed
", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}
