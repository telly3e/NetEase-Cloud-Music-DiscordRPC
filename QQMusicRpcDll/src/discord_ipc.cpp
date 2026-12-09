#include "discord_ipc.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
constexpr size_t kMaxRpcTextBytes     = 128;
constexpr size_t kMaxRpcImageKeyBytes = 256;

constexpr uint32_t kOpHandshake = 0;
constexpr uint32_t kOpFrame     = 1;
constexpr uint32_t kOpClose     = 2;
constexpr uint32_t kOpPing      = 3;
constexpr uint32_t kOpPong      = 4;

std::string TrimAsciiWhitespace(const std::string& input)
{
    size_t start = 0;
    while (start < input.size() &&
           (input[start] == ' ' || input[start] == '\t' || input[start] == '\r' || input[start] == '\n'))
    {
        ++start;
    }

    size_t end = input.size();
    while (end > start &&
           (input[end - 1] == ' ' || input[end - 1] == '\t' || input[end - 1] == '\r' || input[end - 1] == '\n'))
    {
        --end;
    }

    return input.substr(start, end - start);
}

size_t Utf8CodePointCount(const std::string& s)
{
    size_t count = 0;
    for (unsigned char c : s)
    {
        if ((c & 0xC0) != 0x80)
        {
            ++count;
        }
    }
    return count;
}

std::string TruncateUtf8Bytes(const std::string& value, size_t max_bytes)
{
    if (value.size() <= max_bytes)
    {
        return value;
    }

    if (max_bytes <= 3)
    {
        return value.substr(0, max_bytes);
    }

    const size_t budget = max_bytes - 3;
    size_t       pos    = 0;
    while (pos < value.size())
    {
        const unsigned char c   = static_cast<unsigned char>(value[pos]);
        size_t              len = 1;
        if ((c & 0x80) == 0x00)
            len = 1;
        else if ((c & 0xE0) == 0xC0)
            len = 2;
        else if ((c & 0xF0) == 0xE0)
            len = 3;
        else if ((c & 0xF8) == 0xF0)
            len = 4;

        if (pos + len > budget || pos + len > value.size())
        {
            break;
        }
        pos += len;
    }

    return value.substr(0, pos) + "...";
}

std::string FormatRpcText(const std::string& raw)
{
    std::string trimmed = TrimAsciiWhitespace(raw);
    if (trimmed.empty())
    {
        return {};
    }

    // Discord RPC requires non-empty text fields to be at least 2 characters long.
    if (Utf8CodePointCount(trimmed) == 1)
    {
        trimmed += "\xE2\x80\x8B"; // U+200B ZERO WIDTH SPACE
        return trimmed;
    }

    return TruncateUtf8Bytes(trimmed, kMaxRpcTextBytes);
}

std::string JsonEscape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                out += buf;
            }
            else
            {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

bool WriteAll(HANDLE pipe, const void* data, DWORD size)
{
    const auto* ptr       = static_cast<const uint8_t*>(data);
    DWORD       remaining = size;
    while (remaining > 0)
    {
        DWORD written = 0;
        if (!WriteFile(pipe, ptr, remaining, &written, nullptr) || written == 0)
        {
            return false;
        }
        ptr += written;
        remaining -= written;
    }
    return true;
}

bool ReadAll(HANDLE pipe, void* data, DWORD size)
{
    auto* ptr       = static_cast<uint8_t*>(data);
    DWORD remaining = size;
    while (remaining > 0)
    {
        DWORD read = 0;
        if (!ReadFile(pipe, ptr, remaining, &read, nullptr) || read == 0)
        {
            return false;
        }
        ptr += read;
        remaining -= read;
    }
    return true;
}
} // namespace

DiscordIpcClient::DiscordIpcClient(std::string client_id) : client_id_(std::move(client_id)) {}

DiscordIpcClient::~DiscordIpcClient()
{
    Disconnect();
}

void DiscordIpcClient::Disconnect()
{
    if (pipe_ != nullptr)
    {
        CloseHandle(static_cast<HANDLE>(pipe_));
        pipe_ = nullptr;
    }
}

bool DiscordIpcClient::EnsureConnected()
{
    if (pipe_ != nullptr)
    {
        DrainIncoming();
        if (pipe_ != nullptr)
        {
            return true;
        }
    }

    for (int i = 0; i < 10; ++i)
    {
        wchar_t pipe_name[64];
        std::swprintf(pipe_name, 64, L"\\\\.\\pipe\\discord-ipc-%d", i);

        HANDLE h = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            continue;
        }

        pipe_ = h;
        const std::string handshake =
            std::string("{\"v\":1,\"client_id\":\"") + JsonEscape(client_id_) + "\"}";

        if (!SendFrame(kOpHandshake, handshake))
        {
            Disconnect();
            continue;
        }

        uint32_t    resp_op = 0;
        std::string resp_json;
        if (!ReadFrame(resp_op, resp_json) || resp_op == kOpClose)
        {
            Disconnect();
            continue;
        }

        return true;
    }

    return false;
}

bool DiscordIpcClient::SendFrame(uint32_t opcode, const std::string& json)
{
    if (pipe_ == nullptr)
    {
        return false;
    }

    struct Header
    {
        uint32_t opcode;
        uint32_t length;
    };

    const Header header{opcode, static_cast<uint32_t>(json.size())};
    HANDLE       h = static_cast<HANDLE>(pipe_);

    if (!WriteAll(h, &header, sizeof(header)))
    {
        Disconnect();
        return false;
    }

    if (!json.empty() && !WriteAll(h, json.data(), static_cast<DWORD>(json.size())))
    {
        Disconnect();
        return false;
    }

    return true;
}

bool DiscordIpcClient::ReadFrame(uint32_t& opcode, std::string& json)
{
    if (pipe_ == nullptr)
    {
        return false;
    }

    struct Header
    {
        uint32_t opcode;
        uint32_t length;
    };

    Header header{};
    HANDLE h = static_cast<HANDLE>(pipe_);

    if (!ReadAll(h, &header, sizeof(header)))
    {
        Disconnect();
        return false;
    }

    // Sanity limit (1 MiB) to avoid bogus allocations on corrupt pipes.
    if (header.length > 1024 * 1024)
    {
        Disconnect();
        return false;
    }

    json.resize(header.length);
    if (header.length > 0 && !ReadAll(h, json.data(), header.length))
    {
        Disconnect();
        return false;
    }

    opcode = header.opcode;
    return true;
}

void DiscordIpcClient::DrainIncoming()
{
    if (pipe_ == nullptr)
    {
        return;
    }

    HANDLE h = static_cast<HANDLE>(pipe_);
    for (;;)
    {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr))
        {
            Disconnect();
            return;
        }

        if (avail < 8)
        {
            return;
        }

        uint32_t    op = 0;
        std::string payload;
        if (!ReadFrame(op, payload))
        {
            return;
        }

        if (op == kOpClose)
        {
            Disconnect();
            return;
        }
        if (op == kOpPing)
        {
            SendFrame(kOpPong, payload);
        }
    }
}

bool DiscordIpcClient::SetActivity(const RpcActivity& activity)
{
    if (!EnsureConnected())
    {
        return false;
    }

    const std::string details    = FormatRpcText(activity.title);
    const std::string state      = FormatRpcText(activity.artists);
    const std::string large_text = FormatRpcText(activity.album);
    const std::string large_key =
        activity.cover.size() <= kMaxRpcImageKeyBytes ? TrimAsciiWhitespace(activity.cover) : std::string();

    std::string act = "{";
    act += "\"type\":2,\"status_display_type\":2";

    if (!details.empty())
    {
        act += ",\"details\":\"" + JsonEscape(details) + "\"";
    }
    if (!activity.url.empty())
    {
        act += ",\"details_url\":\"" + JsonEscape(activity.url) + "\"";
    }
    if (!state.empty())
    {
        act += ",\"state\":\"" + JsonEscape(state) + "\"";
    }

    if (activity.start_unix_ms > 0 && activity.end_unix_ms >= activity.start_unix_ms)
    {
        char ts[96];
        std::snprintf(ts,
                      sizeof(ts),
                      ",\"timestamps\":{\"start\":%lld,\"end\":%lld}",
                      static_cast<long long>(activity.start_unix_ms),
                      static_cast<long long>(activity.end_unix_ms));
        act += ts;
    }

    act += ",\"assets\":{";
    bool first_asset = true;
    auto add_asset   = [&](const char* key, const std::string& val) {
        if (val.empty())
            return;
        if (!first_asset)
            act += ",";
        first_asset = false;
        act += "\"";
        act += key;
        act += "\":\"";
        act += JsonEscape(val);
        act += "\"";
    };

    add_asset("large_image", large_key);
    add_asset("large_text", large_text);
    add_asset("large_url", activity.url);
    add_asset("small_image", "timg");
    add_asset("small_text", "Tencent QQ Music");
    act += "}";

    if (!activity.url.empty())
    {
        act += ",\"buttons\":[{\"label\":\"\xF0\x9F\x8E\xA7 Listen\",\"url\":\"" + JsonEscape(activity.url) + "\"}]";
    }

    act += "}";

    char header[128];
    std::snprintf(header,
                  sizeof(header),
                  "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,\"activity\":",
                  static_cast<unsigned long>(GetCurrentProcessId()));

    char tail[64];
    std::snprintf(tail, sizeof(tail), "},\"nonce\":\"%llu\"}", static_cast<unsigned long long>(++nonce_));

    const std::string payload = std::string(header) + act + tail;
    if (!SendFrame(kOpFrame, payload))
    {
        return false;
    }

    DrainIncoming();
    return pipe_ != nullptr;
}

bool DiscordIpcClient::ClearActivity()
{
    if (!IsConnected())
    {
        return true;
    }

    char payload[160];
    std::snprintf(payload,
                  sizeof(payload),
                  "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu},\"nonce\":\"%llu\"}",
                  static_cast<unsigned long>(GetCurrentProcessId()),
                  static_cast<unsigned long long>(++nonce_));

    if (!SendFrame(kOpFrame, payload))
    {
        return false;
    }

    DrainIncoming();
    return pipe_ != nullptr;
}
