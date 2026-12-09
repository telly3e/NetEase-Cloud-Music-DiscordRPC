#include "qqmusic_rpc.hpp"

#include "discord_ipc.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace qqmusic_rpc
{
namespace
{
constexpr const char* kTencentAppId = "903485504899665990";

constexpr uintptr_t kStdStringSize         = 0x18;
constexpr int       kClearDebounceLoops    = 6;
constexpr double    kSeekThresholdSeconds  = 3.0;
constexpr ULONGLONG kResyncIntervalMs      = 5000;
constexpr DWORD     kPollIntervalMs        = 250;
constexpr size_t    kMaxSafeStdStringBytes = 4096;

// Same pattern as Vanessa/Players/Tencent.cs:
// A2 ? ? ? ? A3 ? ? ? ? C7 05 ? ? ? ? ? ? ? ? A2 ? ? ? ? A3 ? ? ? ? C7 05 ? ? ? ? ? ? ? ? A2 ? ? ? ? A3
struct PatternByte
{
    uint8_t value;
    bool    wildcard;
};

constexpr PatternByte kCurrentSongInfoPattern[] = {
    {0xA2, false}, {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0xA3, false}, {0x00, true},
    {0x00, true},  {0x00, true},  {0x00, true},  {0xC7, false}, {0x05, false}, {0x00, true},  {0x00, true},
    {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0xA2, false},
    {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0xA3, false}, {0x00, true},  {0x00, true},
    {0x00, true},  {0x00, true},  {0xC7, false}, {0x05, false}, {0x00, true},  {0x00, true},  {0x00, true},
    {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0x00, true},  {0xA2, false}, {0x00, true},
    {0x00, true},  {0x00, true},  {0x00, true},  {0xA3, false},
};

std::atomic<bool> g_running{false};
HANDLE            g_stop_event = nullptr;
HANDLE            g_thread     = nullptr;

// Safe memory read inside the current process using ReadProcessMemory so a concurrent
// reallocation in QQMusic.dll never raises an unhandled access violation.
bool SafeRead(uintptr_t address, void* out, size_t size)
{
    if (address == 0 || size == 0)
    {
        return false;
    }

    SIZE_T bytes_read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, size, &bytes_read) &&
           bytes_read == size;
}

template <typename T>
bool SafeReadValue(uintptr_t address, T& out)
{
    return SafeRead(address, &out, sizeof(T));
}

bool ReadMsvcStdString32(uintptr_t address, std::string& out)
{
    out.clear();

    uint32_t length = 0;
    if (!SafeReadValue(address + 0x10, length))
    {
        return false;
    }

    if (length == 0)
    {
        return true;
    }

    if (length > kMaxSafeStdStringBytes)
    {
        return false;
    }

    uintptr_t data_addr = address;
    if (length > 15)
    {
        uint32_t heap_ptr = 0;
        if (!SafeReadValue(address, heap_ptr) || heap_ptr == 0)
        {
            return false;
        }
        data_addr = static_cast<uintptr_t>(heap_ptr);
    }

    std::string buf(length, '\0');
    if (!SafeRead(data_addr, buf.data(), length))
    {
        return false;
    }

    out = std::move(buf);
    return true;
}

uintptr_t FindCurrentSongInfoAddress(HMODULE qqmusic_module)
{
    const auto base = reinterpret_cast<uintptr_t>(qqmusic_module);

    IMAGE_DOS_HEADER dos{};
    if (!SafeReadValue(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
    {
        return 0;
    }

    IMAGE_NT_HEADERS32 nt{};
    if (!SafeReadValue(base + static_cast<uintptr_t>(dos.e_lfanew), nt) || nt.Signature != IMAGE_NT_SIGNATURE)
    {
        return 0;
    }

    const size_t image_size  = nt.OptionalHeader.SizeOfImage;
    const size_t pattern_len = sizeof(kCurrentSongInfoPattern) / sizeof(kCurrentSongInfoPattern[0]);
    if (image_size < pattern_len)
    {
        return 0;
    }

    std::vector<uint8_t> chunk;
    uintptr_t            cursor = base;
    const uintptr_t      end    = base + image_size;

    while (cursor < end)
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) == 0)
        {
            break;
        }

        const uintptr_t region_start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t region_end   = region_start + mbi.RegionSize;
        const uintptr_t scan_start   = (cursor > region_start) ? cursor : region_start;
        const uintptr_t scan_end     = (end < region_end) ? end : region_end;

        const bool readable =
            mbi.State == MEM_COMMIT && (mbi.Protect & PAGE_GUARD) == 0 && (mbi.Protect & PAGE_NOACCESS) == 0 &&
            (mbi.Protect &
             (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY | PAGE_READONLY | PAGE_READWRITE |
              PAGE_WRITECOPY)) != 0;

        if (readable && scan_end > scan_start && (scan_end - scan_start) >= pattern_len)
        {
            const size_t region_bytes = scan_end - scan_start;
            chunk.resize(region_bytes);
            if (SafeRead(scan_start, chunk.data(), region_bytes))
            {
                const size_t limit = region_bytes - pattern_len;
                for (size_t i = 0; i <= limit; ++i)
                {
                    bool matched = true;
                    for (size_t j = 0; j < pattern_len; ++j)
                    {
                        if (!kCurrentSongInfoPattern[j].wildcard && chunk[i + j] != kCurrentSongInfoPattern[j].value)
                        {
                            matched = false;
                            break;
                        }
                    }

                    if (matched)
                    {
                        uint32_t song_info_addr = 0;
                        std::memcpy(&song_info_addr, &chunk[i + 1], sizeof(song_info_addr));
                        return static_cast<uintptr_t>(song_info_addr);
                    }
                }
            }
        }

        if (region_end <= cursor)
        {
            break;
        }
        cursor = region_end;
    }

    return 0;
}

struct QQSongSnapshot
{
    uint32_t    id       = 0;
    std::string title;
    std::string artists;
    std::string album;
    std::string cover;
    double      duration = 0.0;
    double      schedule = 0.0;
    bool        paused   = true;
};

bool ReadSongSnapshot(uintptr_t info_addr, QQSongSnapshot& out)
{
    uint32_t song_id = 0;
    if (!SafeReadValue(info_addr + (kStdStringSize * 4), song_id) || song_id == 0)
    {
        return false;
    }

    int32_t duration_ms = 0;
    int32_t schedule_ms = 0;
    int32_t play_status = 0;

    if (!SafeReadValue(info_addr + (kStdStringSize * 4) + 8, duration_ms) ||
        !SafeReadValue(info_addr + (kStdStringSize * 4) + 12, schedule_ms) ||
        !SafeReadValue(info_addr + (kStdStringSize * 4) + 16, play_status))
    {
        return false;
    }

    std::string title;
    std::string artists;
    std::string album;
    std::string cover;

    if (!ReadMsvcStdString32(info_addr, title) ||
        !ReadMsvcStdString32(info_addr + kStdStringSize, artists) ||
        !ReadMsvcStdString32(info_addr + (kStdStringSize * 2), album) ||
        !ReadMsvcStdString32(info_addr + (kStdStringSize * 3), cover))
    {
        return false;
    }

    out.id       = song_id;
    out.title    = std::move(title);
    out.artists  = std::move(artists);
    out.album    = std::move(album);
    out.cover    = std::move(cover);
    out.duration = static_cast<double>(duration_ms) * 0.001;
    out.schedule = static_cast<double>(schedule_ms) * 0.001;
    out.paused   = (play_status == 0);
    return true;
}

int64_t CurrentUnixTimeMs()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

bool WaitStopOrSleep(DWORD ms)
{
    if (g_stop_event == nullptr)
    {
        Sleep(ms);
        return !g_running.load();
    }
    return WaitForSingleObject(g_stop_event, ms) != WAIT_TIMEOUT;
}

DWORD WINAPI WorkerThread(LPVOID)
{
    // Wait up to 10 seconds for QQMusic.dll to finish loading.
    // If another helper executable in the folder loaded msimg32.dll, exit quietly.
    HMODULE qqmusic_module = nullptr;
    for (int i = 0; i < 40 && g_running.load(); ++i)
    {
        qqmusic_module = GetModuleHandleW(L"QQMusic.dll");
        if (qqmusic_module != nullptr)
        {
            break;
        }
        if (WaitStopOrSleep(250))
        {
            return 0;
        }
    }

    if (qqmusic_module == nullptr || !g_running.load())
    {
        return 0;
    }

    // Give QQMusic.dll a short moment to initialize globals before scanning.
    if (WaitStopOrSleep(500))
    {
        return 0;
    }

    const uintptr_t song_info_addr = FindCurrentSongInfoAddress(qqmusic_module);
    if (song_info_addr == 0)
    {
        return 0;
    }

    DiscordIpcClient rpc(kTencentAppId);

    uint32_t  sent_id        = 0;
    double    sent_schedule  = 0.0;
    double    sent_duration  = 0.0;
    ULONGLONG last_send_tick = GetTickCount64() - kResyncIntervalMs;
    int       null_streak    = 0;

    while (g_running.load())
    {
        QQSongSnapshot info{};
        if (!ReadSongSnapshot(song_info_addr, info))
        {
            if (null_streak < kClearDebounceLoops)
            {
                ++null_streak;
            }

            if (null_streak >= kClearDebounceLoops && sent_id != 0)
            {
                rpc.ClearActivity();
                sent_id = 0;
            }

            if (WaitStopOrSleep(kPollIntervalMs))
            {
                break;
            }
            continue;
        }

        null_streak = 0;
        const ULONGLONG now = GetTickCount64();

        if (info.paused)
        {
            if (sent_id != 0)
            {
                rpc.ClearActivity();
                sent_id        = 0;
                last_send_tick = now;
            }
        }
        else
        {
            const bool   song_changed     = (sent_id != info.id);
            const bool   duration_changed = !song_changed && std::fabs(info.duration - sent_duration) > 1.0;
            const double predicted        = sent_schedule + (static_cast<double>(now - last_send_tick) / 1000.0);
            const bool   seeked           = !song_changed && std::fabs(info.schedule - predicted) > kSeekThresholdSeconds;
            const bool   resync_due       = (now - last_send_tick) >= kResyncIntervalMs;

            if (song_changed || duration_changed || seeked || resync_due || !rpc.IsConnected())
            {
                const int64_t now_ms   = CurrentUnixTimeMs();
                const int64_t start_ms = now_ms - static_cast<int64_t>(info.schedule * 1000.0);
                const int64_t end_ms   = start_ms + static_cast<int64_t>(info.duration * 1000.0);

                RpcActivity act{};
                act.title         = info.title;
                act.artists       = info.artists;
                act.album         = info.album;
                act.cover         = info.cover;
                act.url           = "https://y.qq.com/n/ryqq/songDetail/" + std::to_string(info.id);
                act.start_unix_ms = start_ms;
                act.end_unix_ms   = end_ms;

                if (rpc.SetActivity(act))
                {
                    sent_id        = info.id;
                    sent_schedule  = info.schedule;
                    sent_duration  = info.duration;
                    last_send_tick = now;
                }
                else
                {
                    sent_id        = 0;
                    last_send_tick = now;
                }
            }
        }

        if (WaitStopOrSleep(kPollIntervalMs))
        {
            break;
        }
    }

    rpc.ClearActivity();
    rpc.Disconnect();
    return 0;
}
} // namespace

void Start()
{
    bool expected = false;
    if (!g_running.compare_exchange_strong(expected, true))
    {
        return;
    }

    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread     = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
}

void Stop()
{
    if (!g_running.exchange(false))
    {
        return;
    }

    if (g_stop_event != nullptr)
    {
        SetEvent(g_stop_event);
    }

    if (g_thread != nullptr)
    {
        // During DLL_PROCESS_DETACH, avoid deadlocking on loader lock; wait briefly.
        WaitForSingleObject(g_thread, 500);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }

    if (g_stop_event != nullptr)
    {
        CloseHandle(g_stop_event);
        g_stop_event = nullptr;
    }
}
} // namespace qqmusic_rpc
