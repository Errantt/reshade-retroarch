// Implementation of hdr.h.

#include "hdr.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <regex>
#include <set>

namespace fs = std::filesystem;

namespace hdr
{
namespace
{
constexpr const char *kBlanks = " \t\r";

// `s` without blanks at both ends.
std::string trimmed(const std::string &s)
{
    const size_t first = s.find_first_not_of(kBlanks);
    return first == std::string::npos ? std::string() : s.substr(first, s.find_last_not_of(kBlanks) - first + 1);
}

// The lines of the text file `path`, trimmed. Empty if it cannot be read.
std::vector<std::string> read_lines(const fs::path &path)
{
    std::vector<std::string> lines;
    if (!fs::is_regular_file(path))
        return lines;
    std::ifstream in(path, std::ios::binary);
    for (std::string line; std::getline(in, line);)
    {
        if (lines.empty() && line.compare(0, 3, "\xEF\xBB\xBF") == 0) // byte order mark
            line.erase(0, 3);
        lines.push_back(trimmed(line));
    }
    return lines;
}

// The value at the start of `s`: the text between quotes, or the text up to a comment.
std::string value_of(const std::string &s)
{
    const std::string t = trimmed(s);
    if (!t.empty() && t[0] == '"')
        return t.substr(1, t.find('"', 1) - 1); // to the end without a closing quote
    return trimmed(t.substr(0, std::min(t.find(" #"), t.find(" //"))));
}

// If `line` is the directive `name` followed by a blank, returns true and sets `rest` to
// the text after it.
bool directive(const std::string &line, const std::string &name, std::string &rest)
{
    if (line.compare(0, name.size(), name) != 0 || line.size() <= name.size() ||
        std::string(kBlanks).find(line[name.size()]) == std::string::npos)
        return false;
    rest = trimmed(line.substr(name.size()));
    return true;
}

// The file `name` written in the file `from`: relative names start at its folder.
fs::path resolve(const fs::path &from, std::string name)
{
    std::replace(name.begin(), name.end(), '\\', '/');
    return (from.parent_path() / fs::u8path(name)).lexically_normal();
}

// A preset's "key = value" lines, each with the file it stands in.
struct Entry
{
    std::string value;
    fs::path file;
};
using Entries = std::map<std::string, Entry>;

// Adds the entries of preset `path`, then those of the presets it references. Entries
// already there are kept, so a preset overrides what it references. `seen` holds the
// files already read, which ends loops.
void read_preset(const fs::path &path, Entries &entries, std::set<fs::path> &seen)
{
    if (seen.size() >= 256 || !seen.insert(path).second)
        return;
    std::vector<fs::path> references;
    bool in_comment = false;
    for (const std::string &line : read_lines(path))
    {
        std::string rest;
        if (in_comment || line.compare(0, 2, "/*") == 0)
            in_comment = line.find("*/", in_comment ? 0 : 2) == std::string::npos;
        else if (directive(line, "#reference", rest))
            references.push_back(resolve(path, value_of(rest)));
        else if (const size_t eq = line.find('=');
                 eq != std::string::npos && line[0] != '#' && line.compare(0, 2, "//") != 0)
            entries.emplace(trimmed(line.substr(0, eq)), Entry{value_of(line.substr(eq + 1)), path});
    }
    for (const fs::path &r : references)
        read_preset(r, entries, seen);
}

// What a shader's source says about its output.
struct Source
{
    std::string format;         // the first "#pragma format"; empty if there is none
    bool uses_hdr_mode = false; // it reads RetroArch's HDRMode input
};

// Adds what shader file `path` and the files it includes say to `source`.
void read_shader(const fs::path &path, Source &source, std::set<fs::path> &seen)
{
    if (seen.size() >= 256 || !seen.insert(path).second)
        return;
    static const std::regex hdr_mode("\\bHDRMode\\b");
    for (const std::string &line : read_lines(path))
    {
        std::string rest, format;
        if (directive(line, "#pragma", rest) && directive(rest, "format", format))
        {
            if (source.format.empty())
                source.format = format.substr(0, format.find_first_of(kBlanks));
        }
        else if (directive(line, "#include", rest))
            read_shader(resolve(path, value_of(rest)), source, seen);
        else if (line.find("HDRMode") != std::string::npos && std::regex_search(line, hdr_mode))
            source.uses_hdr_mode = true;
    }
}

// The peak is kept at least this many times paper white: the curves need some room.
constexpr float kMinRange = 1.05f;

// `v` limited to low..high, or `fallback` when it is not a usable positive number.
float usable(float v, float low, float high, float fallback)
{
    return std::isfinite(v) && v > 0 ? std::clamp(v, low, high) : fallback;
}

// Constants of Sony Megatron v1's highlight curve for a range `R`: above half brightness it
// is a hyperbola with its pole at `pole`, moved up by `shift` to meet the lower part.
struct MegatronV1
{
    float pole, shift;
    explicit MegatronV1(float R)
    {
        pole = (R + 1e-4f) / (R + 1e-4f - 1.0f);
        shift = 1.0f - 0.5f * pole / (pole - 0.5f);
    }
};
}

float fit(Fit f, float x, float R)
{
    switch (f)
    {
    case Fit::none:
        return x;
    case Fit::linear:
        return x / R;
    case Fit::curve:
    case Fit::curve_2020:
        return x / (1.0f + (1.0f - 1.0f / R) * x);
    case Fit::megatron_v1:
    {
        if (x <= 1.0f)
            return x / (1.0f + x);
        const MegatronV1 c(R);
        const float t = x - c.shift;
        return t * c.pole / (c.pole + t);
    }
    }
    return x;
}

float unfit(Fit f, float y, float R)
{
    switch (f)
    {
    case Fit::none:
        return y;
    case Fit::linear:
        return y * R;
    case Fit::curve:
    case Fit::curve_2020:
        return y / (1.0f - (1.0f - 1.0f / R) * y);
    case Fit::megatron_v1:
    {
        if (y <= 0.5f)
            return y / (1.0f + 1e-4f - y);
        const MegatronV1 c(R);
        return c.shift + y * c.pole / (c.pole - y);
    }
    }
    return y;
}

float pq_encode(float nits)
{
    const float p = std::pow(std::clamp(nits / 10000.0f, 0.0f, 1.0f), 0.1593017578125f);
    return std::pow((0.8359375f + 18.8515625f * p) / (1.0f + 18.6875f * p), 78.84375f);
}

float pq_decode(float signal)
{
    const float p = std::pow(std::clamp(signal, 0.0f, 1.0f), 1.0f / 78.84375f);
    return 10000.0f * std::pow(std::max(p - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f);
}

Plan make_hdr_plan(Encoding to, const Settings &settings, ShaderType type, Family family, float shader_gamma_in)
{
    Plan p;
    p.white = usable(settings.white, 1, 10000, 203);
    p.peak = std::max(usable(settings.peak, 1, 10000, 1000), kMinRange * p.white);
    // Paper white after the shader stays below the peak: Megatron v1's curve breaks there.
    const float output_white = std::min(usable(settings.output_white, 1, 10000, p.white), p.peak / kMinRange);
    const float gamma = usable(settings.gamma, 1, 5, 2.4f);
    const bool hdr_shader = type == ShaderType::hdr10;
    const bool hdr_picture = settings.picture == Picture::hdr;

    p.input = settings.picture == Picture::sdr          ? Input::sdr
              : settings.picture == Picture::sdr_linear ? Input::sdr_linear
              : to == Encoding::scrgb                   ? Input::scrgb
                                                        : Input::pq;
    p.encode_gamma = gamma;
    p.fit = settings.sdr_curve && !hdr_shader ? Fit::curve : Fit::linear;
    if (hdr_shader && family != Family::none)
    {
        p.encode_gamma = usable(shader_gamma_in, 1, 5, gamma);
        p.fit = family == Family::megatron_v1   ? Fit::megatron_v1
                : family == Family::megatron_v2 ? Fit::curve_2020
                                                : Fit::curve;
        p.driven.emplace_back("hcrt_max_nits", p.peak);
        // Megatron v2 takes it from brightness_nits, except its "config" version. Shaders
        // without this parameter ignore it.
        p.driven.emplace_back("hcrt_paper_white_nits", output_white);
    }
    if (!hdr_picture)
        p.fit = Fit::none; // SDR values already are 0..1

    p.color_space = hdr_shader ? 1 : 0;
    p.brightness_nits = output_white;

    p.to = to;
    p.from_pq = hdr_shader;
    p.output_pass = !hdr_shader || to != Encoding::hdr10;
    p.unfit = settings.sdr_curve && hdr_picture ? Fit::curve : Fit::linear;
    p.unfit_peak = p.peak;
    p.unfit_white = output_white;
    p.scale = hdr_picture ? p.peak / p.white * output_white : output_white;
    p.decode_gamma = gamma;
    return p;
}

ShaderInfo inspect_preset(const fs::path &slangp)
{
    ShaderInfo info;
    try
    {
        Entries entries;
        std::set<fs::path> seen;
        read_preset(slangp.lexically_normal(), entries, seen);
        const long passes = std::strtol(entries["shaders"].value.c_str(), nullptr, 10);
        const auto last = entries.find("shader" + std::to_string(passes - 1));
        if (passes < 1 || last == entries.end())
            return info;
        const fs::path shader = resolve(last->second.file, last->second.value);
        info.last_pass = shader.u8string();
        seen.clear();
        Source source;
        read_shader(shader, source, seen);
        if (source.format == "A2B10G10R10_UNORM_PACK32" ||
            (source.format == "R16G16B16A16_SFLOAT" && source.uses_hdr_mode))
            info.type = ShaderType::hdr10;
    }
    catch (const std::exception &)
    {
        // Unreadable: treated as an SDR shader.
    }
    return info;
}

Family family_of(const std::vector<std::string> &parameter_names)
{
    const auto has = [&](const char *name) {
        return std::find(parameter_names.begin(), parameter_names.end(), name) != parameter_names.end();
    };
    if (!has("hcrt_max_nits"))
        return Family::none;
    if (has("hcrt_content_gamut"))
        return Family::adamant;
    return has("hcrt_hdr") ? Family::megatron_v1 : Family::megatron_v2;
}

ShaderType shader_type(const ShaderInfo &info, bool hcrt_hdr_off, int shader_output)
{
    if (shader_output == 1 || shader_output == 2)
        return shader_output == 2 ? ShaderType::hdr10 : ShaderType::sdr;
    return hcrt_hdr_off ? ShaderType::sdr : info.type;
}
}
