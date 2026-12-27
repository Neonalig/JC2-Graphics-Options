#include "../src/ShaderCache.h"

namespace fs = std::filesystem;
using namespace graphics::shadercache;

int main()
{
    const auto scratch = fs::temp_directory_path() / ("JC2Shaders-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(scratch))
        return 1;
    Initialize(scratch);
    const char* source = "float4 main() : SV_Target { return VALUE; }";
    auto render = [&](const char* value) {
        D3D_SHADER_MACRO macros[]{{"VALUE", value}, {}};
        Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
        if (FAILED(Compile(source, std::strlen(source), "test", macros, "main", "ps_4_0", &code, &errors)))
            return std::string();
        return std::string(static_cast<const char*>(code->GetBufferPointer()), code->GetBufferSize());
    };

    const auto first = render("1");
    if (first.empty() || first != render("1") || counts.compiled != 1 || counts.loaded != 1)
        return 2;
    const auto file = fs::directory_iterator(folder)->path();
    std::fstream damaged(file, std::ios::in | std::ios::out | std::ios::binary);
    damaged.seekp(-1, std::ios::end);
    damaged.put(static_cast<char>(first.back() ^ 1));
    damaged.close();
    if (render("1") != first || counts.compiled != 2 || render("1") != first || counts.loaded != 2)
        return 3;
    std::ofstream(file, std::ios::binary) << "truncated";
    if (render("1") != first || counts.compiled != 3 || render("0") == first || counts.compiled != 4)
        return 4;
    source = "float4 main() : SV_Target { return VALUE + 2; }";
    if (render("1") == first || counts.compiled != 5 || counts.unsaved)
        return 5;

    // A blocked cache must not disable shader compilation.
    folder = file;
    if (render("1").empty() || counts.unsaved != 1)
        return 6;
    fs::remove_all(scratch);
    return 0;
}
