// Implementation of capture.h: writes the built-in capture shader and preset to disk.

#include "capture.h"
#include "capture_slang.h"
#include "utf8.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>

namespace fs = std::filesystem;

namespace
{
// Writes `text` to `path` unless the file already holds exactly that text. Writes to a
// temporary name first and renames, so another process reading the file never reads
// half of it. Returns false if the file cannot be written.
bool write_if_different(const fs::path &path, const std::string &text)
{
    {
        std::ifstream in(path, std::ios::binary);
        if (in && std::string(std::istreambuf_iterator<char>(in), {}) == text)
            return true;
    }
    const fs::path tmp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out)
            return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec)
    {
        fs::remove(tmp, ec);
        // Another process may have written the same file in the meantime.
        std::ifstream in(path, std::ios::binary);
        return in && std::string(std::istreambuf_iterator<char>(in), {}) == text;
    }
    return true;
}

// Writes shader `slang` as `slang_name` and its preset `slangp` as `slangp_name` into a
// folder under the user's temporary directory, and returns the preset's path (UTF-8).
// Returns an empty string and sets `error` if that fails.
std::string write_preset(const wchar_t *slang_name, const std::string &slang, const wchar_t *slangp_name,
                         const std::string &slangp, std::string &error)
{
    wchar_t tmp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tmp) == 0)
    {
        error = "no temporary folder for the capture shader";
        return {};
    }
    // The folder name includes a hash of the content: an older version's files are never
    // reused.
    const size_t hash = std::hash<std::string>()(slang + slangp);
    const fs::path dir = fs::path(tmp) / (L"reshade-retroarch-capture-" + std::to_wstring(hash));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!write_if_different(dir / slang_name, slang) || !write_if_different(dir / slangp_name, slangp))
    {
        error = "could not write the capture shader to " + utf8_from_path(dir);
        return {};
    }
    return utf8_from_path(dir / slangp_name);
}
}

std::string capture_preset_path(bool shader_model_3, std::string &error)
{
    static std::mutex mutex;
    static std::string cached[2];
    std::lock_guard<std::mutex> lock(mutex);
    if (cached[shader_model_3].empty())
    {
        // The Shader Model 3 preset is the same preset pointing at the other shader file.
        std::string slangp = kCaptureSlangp;
        if (shader_model_3)
            slangp.replace(slangp.find("\"capture.slang\""), 15, "\"capture_sm3.slang\"");
        cached[shader_model_3] = write_preset(shader_model_3 ? L"capture_sm3.slang" : L"capture.slang",
                                              shader_model_3 ? kCaptureSm3Slang : kCaptureSlang, L"capture.slangp",
                                              slangp, error);
    }
    return cached[shader_model_3];
}

std::string capture_hdr_preset_path(std::string &error)
{
    static std::mutex mutex;
    static std::string cached;
    std::lock_guard<std::mutex> lock(mutex);
    if (cached.empty())
        cached = write_preset(L"capture_hdr.slang", kCaptureHdrSlang, L"capture_hdr.slangp", kCaptureHdrSlangp, error);
    return cached;
}

std::string output_hdr_preset_path(std::string &error)
{
    static std::mutex mutex;
    static std::string cached;
    std::lock_guard<std::mutex> lock(mutex);
    if (cached.empty())
        cached = write_preset(L"output_hdr.slang", kOutputHdrSlang, L"output_hdr.slangp", kOutputHdrSlangp, error);
    return cached;
}
