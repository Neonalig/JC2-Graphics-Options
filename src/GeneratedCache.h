#pragma once

#include <Windows.h>
#include "../third_party/zlib/zlib.h"
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace graphics::cache
{
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

inline fs::path Folder(const fs::path& game)
{
    return game / L"AssetComposition/generated-cache/GraphicsOptions";
}

struct Header
{
    std::uint32_t format, keySize, size, checksum;
};
constexpr std::uint32_t kFormat = 0x01434f47; // GOC, version 1
constexpr size_t kLimit = 32 * 1024 * 1024;

inline bool Redirected(const fs::path& file)
{
    const auto attributes = GetFileAttributesW(file.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

inline bool Load(const fs::path& file, const Bytes& key, Bytes& out)
{
    std::error_code error;
    const auto size = fs::file_size(file, error);
    if (error || size > kLimit || Redirected(file) || Redirected(file.parent_path()))
        return false;
    std::ifstream stream(file, std::ios::binary);
    Header h{};
    if (!stream.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.format != kFormat ||
        h.keySize != key.size() || size != sizeof(h) + std::uint64_t(h.keySize) + h.size)
        return false;
    Bytes expected(h.keySize);
    if (!stream.read(reinterpret_cast<char*>(expected.data()), h.keySize) || expected != key)
        return false;
    Bytes data(h.size);
    if (!stream.read(reinterpret_cast<char*>(data.data()), h.size) || crc32(0, data.data(), h.size) != h.checksum)
        return false;
    out.swap(data);
    return true;
}

// Publish complete files only. Several loading jobs or game processes may compile the same variant.
inline bool Store(const fs::path& file, const Bytes& key, const Bytes& data)
{
    if (data.size() > kLimit || key.size() > kLimit || sizeof(Header) + key.size() + data.size() > kLimit)
        return false;
    const auto folder = file.parent_path();
    std::error_code error;
    fs::create_directories(folder, error);
    if (error || Redirected(folder) || Redirected(file))
        return false;
    auto temp = file;
    temp += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId());
    HANDLE handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const auto write = [&](const void* bytes, DWORD length) {
        DWORD count{};
        return !length || (WriteFile(handle, bytes, length, &count, nullptr) && count == length);
    };
    const Header h{kFormat, static_cast<DWORD>(key.size()), static_cast<DWORD>(data.size()),
        crc32(0, data.data(), static_cast<uInt>(data.size()))};
    const bool written = write(&h, sizeof(h)) && write(key.data(), h.keySize) && write(data.data(), h.size);
    if (CloseHandle(handle) && written && MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(temp.c_str());
    return false;
}
}
