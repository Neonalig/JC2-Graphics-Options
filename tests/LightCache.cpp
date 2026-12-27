#include "../src/Lights.cpp"

namespace fs = std::filesystem;
using namespace graphics::lights;

int main(int argc, char** argv)
{
    const auto scratch = fs::temp_directory_path() / ("JC2Lights-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(scratch))
        return 1;
    const auto file = scratch / "cache" / "DistantLights.bin";
    const auto archives = scratch / "archives_win32";
    fs::create_directory(archives);
    const auto table = archives / "pc0.tab", archive = archives / "pc0.arc";
    std::ofstream(table) << "table";
    std::ofstream(archive) << "archive";
    std::error_code code;
    const auto key = [&] { return LightKey(TablesIn(scratch, code)); };
    const auto first = key();
    Set sample, loaded;
    sample.lights.push_back({{1, 2, 3}, 4, {5, 6, 7}, 0.5f});
    sample.files = 7;
    if (first.empty() || !WriteLights(file, first, sample) || !LoadLights(scratch, file, loaded) ||
        loaded.files != 7 || loaded.lights.size() != 1 || std::memcmp(loaded.lights.data(), sample.lights.data(), sizeof(Light)))
        return 2;
    std::ofstream(archive, std::ios::app) << "more";
    if (key() == first || ReadLights(file, key(), loaded))
        return 3;
    const auto before = key();
    fs::last_write_time(table, fs::last_write_time(table) - std::chrono::seconds(3));
    if (key() == before)
        return 4;
    const auto changed = key();
    std::ofstream(archives / "pc1.tab") << "second table";
    if (!key().empty())
        return 5;
    std::ofstream(archives / "pc1.arc") << "second archive";
    if (key().empty() || key() == changed)
        return 6;
    std::ofstream(file, std::ios::binary | std::ios::app) << "damage";
    if (ReadLights(file, first, loaded))
        return 7;

    // An optional installed game supplies read-only input for a full bake and a byte-for-byte warm load.
    if (argc == 2)
    {
        Set cold, warm;
        const auto start = std::chrono::steady_clock::now();
        if (LoadLights(argv[1], file, cold) || cold.lights.empty())
            return 8;
        const auto mid = std::chrono::steady_clock::now();
        if (!LoadLights(argv[1], file, warm) || cold.lights.size() != warm.lights.size() || cold.files != warm.files ||
            std::memcmp(cold.lights.data(), warm.lights.data(), cold.lights.size() * sizeof(Light)))
            return 9;
        std::printf("%zu lights from %d files: %.3f s cold, %.3f s warm.\n", cold.lights.size(), cold.files,
            std::chrono::duration<double>(mid - start).count(),
            std::chrono::duration<double>(std::chrono::steady_clock::now() - mid).count());
    }
    fs::remove_all(scratch);
    return 0;
}
