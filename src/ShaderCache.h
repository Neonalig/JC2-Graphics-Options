#pragma once

#include "GeneratedCache.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>

namespace graphics::shadercache
{
inline std::filesystem::path folder;
struct Counts
{
    unsigned loaded{}, compiled{}, unsaved{};
};
inline thread_local Counts counts;

// Set before queueing the startup jobs. Headless tests leave disk caching off unless testing the cache.
inline void Initialize(const std::filesystem::path& game)
{
    folder = cache::Folder(game);
}

inline void Report(const char* group, void (*log)(const char*))
{
    char line[144];
    std::snprintf(line, sizeof(line), "%s bytecode: loaded %u from cache, compiled %u, failed to save %u.",
        group, counts.loaded, counts.compiled, counts.unsaved);
    log(line);
}

inline HRESULT Compile(const char* source, size_t length, const char* name, const D3D_SHADER_MACRO* macros,
    const char* entry, const char* profile, ID3DBlob** output, ID3DBlob** errors)
{
    constexpr UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    std::filesystem::path path;
    cache::Bytes key;
    if (!folder.empty())
    {
        // The hash selects a file. Compare every input, including the source, before accepting its bytecode.
        auto append = [&](const char* text) { key.insert(key.end(), text, text + std::strlen(text) + 1); };
        append(D3DCOMPILER_DLL_A);
        append(std::to_string(flags).c_str());
        append(name);
        append(entry);
        append(profile);
        for (auto* m = macros; m && m->Name; ++m)
        {
            append(m->Name);
            append(m->Definition ? m->Definition : "");
        }
        key.push_back(0);
        key.insert(key.end(), source, source + length);
        const auto hash = crc32(0, key.data(), static_cast<uInt>(key.size()));
        path = folder / (L"shader-" + std::to_wstring(hash) + L".bin");
        cache::Bytes data;
        if (cache::Load(path, key, data) && data.size() >= 32 && !std::memcmp(data.data(), "DXBC", 4) &&
            SUCCEEDED(D3DCreateBlob(data.size(), output)))
        {
            std::memcpy((*output)->GetBufferPointer(), data.data(), data.size());
            ++counts.loaded;
            return S_OK;
        }
    }
    const auto hr = D3DCompile(source, length, name, macros, nullptr, entry, profile, flags, 0, output, errors);
    if (SUCCEEDED(hr))
    {
        ++counts.compiled;
        if (!path.empty())
        {
            const auto* first = static_cast<const std::uint8_t*>((*output)->GetBufferPointer());
            if (!cache::Store(path, key, cache::Bytes(first, first + (*output)->GetBufferSize())))
                ++counts.unsaved;
        }
    }
    return hr;
}
}
