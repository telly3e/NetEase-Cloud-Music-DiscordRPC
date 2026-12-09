#pragma once

#include <cstdint>
#include <string>

struct RpcActivity
{
    std::string title;
    std::string artists;
    std::string album;
    std::string cover;
    std::string url;
    int64_t     start_unix_ms = 0;
    int64_t     end_unix_ms   = 0;
};

class DiscordIpcClient
{
public:
    explicit DiscordIpcClient(std::string client_id);
    ~DiscordIpcClient();

    DiscordIpcClient(const DiscordIpcClient&)            = delete;
    DiscordIpcClient& operator=(const DiscordIpcClient&) = delete;

    bool IsConnected() const { return pipe_ != nullptr; }
    bool EnsureConnected();
    void Disconnect();

    bool SetActivity(const RpcActivity& activity);
    bool ClearActivity();

private:
    bool SendFrame(uint32_t opcode, const std::string& json);
    bool ReadFrame(uint32_t& opcode, std::string& json);
    void DrainIncoming();

    std::string client_id_;
    void*       pipe_  = nullptr; // HANDLE
    uint64_t    nonce_ = 0;
};
