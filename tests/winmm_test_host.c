#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdio.h>

// Keep the host's path buffer independent of the proxy being tested.
enum { HOST_PATH_CAP = 32768 };

// The harness runs in the directory containing both the host and the proxy.
// A fallback to Wine's own WINMM must not pass the no-probe case.
static BOOL local_proxy(void)
{
    WCHAR actual[HOST_PATH_CAP], expected[HOST_PATH_CAP];
    HMODULE winmm = GetModuleHandleW(L"winmm.dll");
    DWORD n = winmm ? GetModuleFileNameW(winmm, actual, ARRAYSIZE(actual)) : 0;
    DWORD m = GetFullPathNameW(L"winmm.dll", ARRAYSIZE(expected), expected, NULL);
    return n && n < ARRAYSIZE(actual) && m && m < ARRAYSIZE(expected) &&
           CompareStringOrdinal(actual, -1, expected, -1, TRUE) == CSTR_EQUAL;
}

int main(void)
{
    if (!local_proxy()) {
        fputs("Expected the local winmm.dll\n", stderr);
        return 1;
    }

    // Sleep long enough to observe a timer tick. Allow for a heavily loaded
    // Wine host and use a loose 16-bit sanity bound to catch bogus device counts.
    enum { SAMPLE_MS = 20, MAX_ELAPSED_MS = 30 * 1000, MAX_DEVICES = UINT16_MAX };
    // Pass a non-default argument through the lazy stub on the very first call.
    const UINT periods[] = {7, 1, 2, 7};
    for (size_t i = 0; i < ARRAYSIZE(periods); ++i) {
        UINT period = periods[i];
        MMRESULT begin = timeBeginPeriod(period);
        DWORD start = timeGetTime();
        UINT outputs = waveOutGetNumDevs();
        UINT inputs = waveInGetNumDevs();
        Sleep(SAMPLE_MS);
        DWORD elapsed = timeGetTime() - start; // Allow for tick counter wraparound.
        MMRESULT end = timeEndPeriod(period);
        printf("period=%u begin=%u end=%u elapsed=%lu out=%u in=%u\n",
               period, begin, end, elapsed, outputs, inputs);
        // Headless systems can legitimately have no audio devices.
        if (begin != TIMERR_NOERROR || end != TIMERR_NOERROR || !elapsed ||
            elapsed > MAX_ELAPSED_MS || outputs > MAX_DEVICES || inputs > MAX_DEVICES)
            return 2;
    }
    puts("WINMM forwarding PASS");
    return 0;
}
