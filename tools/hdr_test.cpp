// Tests of the HDR decisions and curves (src/hdr.h). Needs no GPU, no ReShade and no
// Windows, so it also builds with any C++17 compiler:
//     g++ -std=c++17 -Isrc tools/hdr_test.cpp src/hdr.cpp -o hdr_test && ./hdr_test
// With "--collection <folder>" it also inspects every preset of a slang-shaders checkout.
// Exit code 0 when every check passes.

#include "hdr.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <limits>
#include <string>

using namespace hdr;
namespace fs = std::filesystem;

namespace
{
int g_failed = 0, g_passed = 0;

void check(bool ok, const std::string &what)
{
    printf("%s  %s\n", ok ? "pass" : "FAIL", what.c_str());
    (ok ? g_passed : g_failed)++;
}

void close_to(float got, float want, float tolerance, const std::string &what)
{
    check(std::fabs(got - want) <= tolerance, what + ": " + std::to_string(got) + ", expected " + std::to_string(want));
}

// The value of parameter `name` in p.driven, or -1.
float driven(const Plan &p, const std::string &name)
{
    for (const auto &[n, v] : p.driven)
        if (n == name)
            return v;
    return -1;
}

// Each curve and its inverse cancel over the whole range, and never leave 0..1.
void curves()
{
    const std::pair<Fit, const char *> fits[] = {{Fit::linear, "linear"},
                                                 {Fit::curve, "curve"},
                                                 {Fit::curve_2020, "curve_2020"},
                                                 {Fit::megatron_v1, "megatron_v1"}};
    for (const auto &[f, name] : fits)
        for (const float peak : {244.0f, 400.0f, 1000.0f, 4000.0f})
        {
            const float R = peak / 203.0f;
            float worst = 0, low = 1, high = 0;
            for (int i = 0; i <= 1000; ++i)
            {
                const float x = R * float(i) / 1000.0f, y = fit(f, x, R);
                worst = std::max(worst, std::fabs(unfit(f, y, R) - x) / R);
                low = std::min(low, y);
                high = std::max(high, y);
            }
            const std::string label = std::string(name) + " at peak " + std::to_string(int(peak));
            close_to(worst, 0, 1e-3f, label + ": round trip error");
            // Megatron v1 goes above the peak for a signal of 1.0, so the peak needs less.
            check(low >= 0 && high <= 1.0f + 1e-5f && high > (f == Fit::megatron_v1 ? 0.6f : 0.99f),
                  label + ": stays in 0..1 and uses it");
        }
    close_to(fit(Fit::linear, 1, 5), 0.2f, 1e-6f, "linear: paper white");
    close_to(fit(Fit::curve, 1, 5), 0.5556f, 1e-4f, "curve: paper white");
    close_to(fit(Fit::megatron_v1, 1, 5), 0.5f, 1e-3f, "megatron_v1: paper white");
    close_to(fit(Fit::none, 0.3f, 5), 0.3f, 0, "none: unchanged");
}

void pq()
{
    close_to(pq_encode(0), 0, 1e-5f, "PQ of 0 nits");
    close_to(pq_encode(100), 0.5081f, 1e-4f, "PQ of 100 nits");
    close_to(pq_encode(1000), 0.7518f, 1e-4f, "PQ of 1000 nits");
    close_to(pq_encode(10000), 1.0f, 1e-6f, "PQ of 10000 nits");
    for (const float n : {1.0f, 203.0f, 1000.0f, 4000.0f})
        close_to(pq_decode(pq_encode(n)) / n, 1, 2e-3f, "PQ round trip at " + std::to_string(int(n)));
}

// The table in the design: which curve and passes each kind of shader gets.
void plans()
{
    struct Row
    {
        const char *name;
        ShaderType type;
        Family family;
        Fit fit;
        float gamma; // expected capture gamma
    };
    const Row rows[] = {{"Megatron v2", ShaderType::hdr10, Family::megatron_v2, Fit::curve_2020, 2.22f},
                        {"Megatron v1", ShaderType::hdr10, Family::megatron_v1, Fit::megatron_v1, 2.22f},
                        {"Adamant", ShaderType::hdr10, Family::adamant, Fit::curve, 2.22f},
                        {"other HDR shader", ShaderType::hdr10, Family::none, Fit::linear, 2.4f},
                        {"SDR shader", ShaderType::sdr, Family::none, Fit::linear, 2.4f}};
    for (const Encoding to : {Encoding::hdr10, Encoding::scrgb})
        for (const Row &r : rows)
        {
            const std::string n = std::string(r.name) + (to == Encoding::hdr10 ? " on HDR10" : " on scRGB");
            const float gamma_in = r.family == Family::none ? 0.0f : 2.22f;
            const bool hdr_shader = r.type == ShaderType::hdr10;
            const Plan p = make_hdr_plan(to, {}, r.type, r.family, gamma_in);
            check(p.input == (to == Encoding::hdr10 ? Input::pq : Input::scrgb), n + ": input");
            check(p.fit == r.fit, n + ": curve");
            close_to(p.encode_gamma, r.gamma, 0, n + ": capture gamma");
            check(p.color_space == (hdr_shader ? 1u : 0u), n + ": colour space told to the shader");
            close_to(p.brightness_nits, 203, 0, n + ": brightness told to the shader");
            check(p.output_pass == (!hdr_shader || to == Encoding::scrgb), n + ": output pass");
            check(p.from_pq == hdr_shader && p.to == to, n + ": output conversion");
            close_to(p.peak, 1000, 0, n + ": peak");
            close_to(p.white, 203, 0, n + ": white");

            Settings s;
            s.picture = Picture::sdr;
            const Plan sdr = make_hdr_plan(to, s, r.type, r.family, gamma_in);
            check(sdr.input == Input::sdr && sdr.fit == Fit::none, n + ", SDR picture: passed through");
            s.picture = Picture::sdr_linear;
            const Plan lin = make_hdr_plan(to, s, r.type, r.family, gamma_in);
            check(lin.input == Input::sdr_linear && lin.fit == Fit::none, n + ", linear SDR picture: only gamma");
            close_to(lin.encode_gamma, r.gamma, 0, n + ", linear SDR picture: gamma");
        }

    Settings s;
    s.output_white = 406;
    Plan p = make_hdr_plan(Encoding::hdr10, s, ShaderType::hdr10, Family::megatron_v2, 2.22f);
    close_to(p.brightness_nits, 406, 0, "v2: output white is the shader's paper white");
    close_to(p.white, 203, 0, "v2: capture keeps the game's paper white");
    for (const Family f : {Family::megatron_v1, Family::megatron_v2, Family::adamant})
    {
        p = make_hdr_plan(Encoding::hdr10, s, ShaderType::hdr10, f, 2.22f);
        check(p.driven.size() == 2 && driven(p, "hcrt_max_nits") == 1000 && driven(p, "hcrt_paper_white_nits") == 406,
              "HDR shaders: peak and paper white are driven");
    }
    p = make_hdr_plan(Encoding::hdr10, s, ShaderType::sdr, Family::megatron_v1, 2.22f);
    check(p.driven.empty() && p.fit == Fit::linear, "v1 with its HDR off: an SDR shader, nothing driven");

    // SDR shaders: brightness of the way out.
    p = make_hdr_plan(Encoding::scrgb, {}, ShaderType::sdr, Family::none, 0);
    check(p.unfit == Fit::linear, "SDR shader: Linear by default");
    close_to(p.scale, 1000, 1e-3f, "SDR shader: signal 1.0 is the peak");
    close_to(p.decode_gamma, 2.4f, 0, "SDR shader: same gamma out");
    p = make_hdr_plan(Encoding::hdr10, s, ShaderType::sdr, Family::none, 0);
    close_to(p.scale, 2000, 1e-3f, "SDR shader: output white scales Linear");
    s.sdr_curve = true;
    p = make_hdr_plan(Encoding::hdr10, s, ShaderType::sdr, Family::none, 0);
    check(p.fit == Fit::curve && p.unfit == Fit::curve, "SDR shader: Curve when chosen");
    close_to(p.unfit_white, 406, 0, "Curve: output white on the way out");
    close_to(p.unfit_peak, 1000, 0, "Curve: peak on the way out");
    s.picture = Picture::sdr;
    p = make_hdr_plan(Encoding::hdr10, s, ShaderType::sdr, Family::none, 0);
    check(p.unfit == Fit::linear, "SDR picture: always Linear");
    close_to(p.scale, 406, 1e-3f, "SDR picture: signal 1.0 is output white");
    s = {};
    s.gamma = 2.2f;
    p = make_hdr_plan(Encoding::hdr10, s, ShaderType::sdr, Family::none, 0);
    close_to(p.encode_gamma + p.decode_gamma, 4.4f, 1e-6f, "gamma 2.2 is used both ways");
}

// Settings that make no sense must still give a usable picture.
void odd_settings()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const float odd[][3] = {{203, 203, 0}, {100, 203, 0},  {0, 203, 0},    {-5, 203, 0},     {1000, 0, 0},
                            {1000, -1, 0}, {nan, nan, nan}, {inf, inf, inf}, {1000, 203, 5000}, {1000, 203, -1}};
    for (const auto &o : odd)
        for (const ShaderType t : {ShaderType::sdr, ShaderType::hdr10})
            for (const bool curve : {false, true})
            {
                Settings s;
                s.peak = o[0];
                s.white = o[1];
                s.output_white = o[2];
                s.sdr_curve = curve;
                s.gamma = o[0] != o[0] ? nan : 2.4f;
                const Plan p = make_hdr_plan(Encoding::hdr10, s, t, Family::none, 0);
                bool ok = p.white > 0 && p.peak >= 1.05f * p.white * 0.9999f && p.unfit_white > 0 && p.scale > 0 &&
                          p.unfit_peak == p.peak && p.brightness_nits > 0 &&
                          p.peak >= 1.05f * p.brightness_nits * 0.9999f && // Megatron v1 breaks at peak <= white
                          p.encode_gamma >= 1;
                for (const float v : {p.peak, p.white, p.encode_gamma, p.brightness_nits, p.unfit_peak, p.unfit_white,
                                      p.scale, p.decode_gamma})
                    ok = ok && std::isfinite(v);
                float last = -1; // brighter in must be brighter out
                for (int i = 0; i <= 10; ++i)
                {
                    const float R = p.peak / p.white, y = fit(p.fit, R * float(i) / 10, R);
                    ok = ok && y > last && y <= 1.0001f;
                    last = y;
                }
                check(ok, "odd settings: peak " + std::to_string(o[0]) + ", white " + std::to_string(o[1]) +
                              ", output white " + std::to_string(o[2]));
            }
}

void write(const fs::path &p, const std::string &bytes)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << bytes;
}

// Presets written to a temporary folder, each with the type it must be recognised as.
void presets()
{
    const fs::path root = fs::temp_directory_path() / "rra-hdr-test";
    fs::remove_all(root);
    const std::string sdr = "#version 450\nvoid main() {}\n";
    write(root / "s/sdr.slang", sdr);
    write(root / "s/pq.slang", "#version 450\n#pragma format A2B10G10R10_UNORM_PACK32\n");
    write(root / "s/float.slang", "#version 450\r\n  #pragma  format\tR16G16B16A16_SFLOAT\r\nuint HDRMode;\r\n");
    write(root / "s/float sdr.slang", "#version 450\n#pragma format R16G16B16A16_SFLOAT\nuint HDRModeless;\n");
    write(root / "s/8bit.slang", "#version 450\n#pragma format R8G8B8A8_UNORM\n");
    write(root / "s/commented.slang", "#version 450\n// #pragma format R16G16B16A16_SFLOAT\n");
    write(root / "s/inc/format.h", "#pragma format A2B10G10R10_UNORM_PACK32\n");
    write(root / "s/includes.slang", "#version 450\n#include \"inc/format.h\"\n");
    write(root / "s/include loop.slang", "#include \"include loop.slang\"\n");

    const std::string two = "shaders = 2\nshader0 = \"s/sdr.slang\"\nshader1 = \"s/pq.slang\"\n";
    write(root / "sub/base.slangp", "shaders = \"2\"\nshader0 = \"../s/sdr.slang\"\nshader1 = \"../s/pq.slang\"\n");
    write(root / "sub/middle.slangp", "#reference \"base.slangp\"\nhcrt_max_nits = \"600\"\n");
    struct Case
    {
        const char *name;
        std::string text;
        ShaderType type;
        const char *last; // file name of the last pass, "" when it cannot be found
    };
    const ShaderType S = ShaderType::sdr, H = ShaderType::hdr10;
    const Case cases[] = {
        {"HDR10 last pass", two, H, "pq.slang"},
        {"float last pass", "shaders = 1\nshader0 = s/float.slang\n", H, "float.slang"},
        {"float last pass that never asks for the HDR mode", "shaders = 1\nshader0 = \"s/float sdr.slang\"\n", S,
         "float sdr.slang"},
        {"8-bit last pass", "shaders = 1\nshader0 = s/8bit.slang\n", S, "8bit.slang"},
        {"no format declared", "shaders = 1\nshader0 = s/sdr.slang\n", S, "sdr.slang"},
        {"float_framebuffer alone", "shaders = 1\nshader0 = s/sdr.slang\nfloat_framebuffer0 = true\n", S, "sdr.slang"},
        {"only an earlier pass is HDR", "shaders = 2\nshader0 = s/pq.slang\nshader1 = s/sdr.slang\n", S, "sdr.slang"},
        {"format commented out", "shaders = 1\nshader0 = s/commented.slang\n", S, "commented.slang"},
        {"format in an included file", "shaders = 1\nshader0 = s/includes.slang\n", H, "includes.slang"},
        {"reference to a reference", "#reference \"sub/middle.slangp\"\n", H, "pq.slang"},
        {"reference with the last pass replaced", "#reference \"sub/middle.slangp\"\nshader1 = \"s/sdr.slang\"\n", S,
         "sdr.slang"},
        {"reference with Windows separators", "#reference \"sub\\base.slangp\"\n", H, "pq.slang"},
        {"CRLF, byte order mark and comments",
         "\xEF\xBB\xBF# comment\r\n// shaders = 9\r\n/* shaders = 8\r\nshaders = 7 */\r\nshaders = \"2\" // two\r\n"
         "shader0 = s/sdr.slang # first\r\nshader1 = \"s/pq.slang\"\r\n",
         H, "pq.slang"},
        {"reference loop", "#reference \"case.slangp\"\n", S, ""},
        {"missing reference", "#reference \"gone.slangp\"\n", S, ""},
        {"reference to a folder", "#reference \"sub\"\n", S, ""},
        {"missing shader file", "shaders = 1\nshader0 = s/gone.slang\n", S, "gone.slang"},
        {"include loop", "shaders = 1\nshader0 = \"s/include loop.slang\"\n", S, "include loop.slang"},
        {"no passes", "shaders = \"0\"\n", S, ""},
        {"nonsense pass count", "shaders = \"many\"\nshader0 = s/pq.slang\n", S, ""},
        {"huge pass count", "shaders = 99999999999999999999\nshader0 = s/pq.slang\n", S, ""},
        {"empty file", "", S, ""},
        {"binary file", std::string("\0\xFF\xFE\0\"", 5), S, ""},
    };
    for (const Case &c : cases)
    {
        write(root / "case.slangp", c.text);
        const auto start = std::chrono::steady_clock::now();
        const ShaderInfo info = inspect_preset(root / "case.slangp");
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        check(info.type == c.type && fs::u8path(info.last_pass).filename() == c.last && took.count() < 1,
              std::string("preset: ") + c.name + " (last pass \"" + info.last_pass + "\")");
    }
    check(inspect_preset(root / "not there.slangp").type == S, "preset: missing file");

    // Nine files that each reference all nine: every file must be read once only.
    std::string all;
    for (int i = 0; i < 9; ++i)
        all += "#reference \"many" + std::to_string(i) + ".slangp\"\n";
    for (int i = 0; i < 9; ++i)
        write(root / ("many" + std::to_string(i) + ".slangp"), all);
    const auto start = std::chrono::steady_clock::now();
    inspect_preset(root / "many0.slangp");
    const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
    check(took.count() < 1, "preset: many references to each other");
    fs::remove_all(root);
}

void families()
{
    check(family_of({"hcrt_max_nits", "hcrt_content_gamut", "hcrt_hdr"}) == Family::adamant, "family: Adamant");
    check(family_of({"hcrt_hdr", "hcrt_max_nits"}) == Family::megatron_v1, "family: Megatron v1");
    check(family_of({"hcrt_gamma_in", "hcrt_max_nits"}) == Family::megatron_v2, "family: Megatron v2");
    check(family_of({"hcrt_hdr", "hcrt_content_gamut"}) == Family::none, "family: no peak parameter");
    check(family_of({}) == Family::none, "family: no parameters");

    ShaderInfo sdr, pq;
    pq.type = ShaderType::hdr10;
    check(shader_type(pq, false, 0) == ShaderType::hdr10, "type: declared HDR10");
    check(shader_type(sdr, false, 0) == ShaderType::sdr, "type: nothing declared");
    check(shader_type(pq, true, 0) == ShaderType::sdr, "type: the shader's HDR switch is off");
    check(shader_type(pq, false, 1) == ShaderType::sdr, "type: user chose SDR");
    check(shader_type(sdr, true, 2) == ShaderType::hdr10, "type: user chose HDR10");
}

// Optional: checks known presets in a slang-shaders checkout and counts the rest.
void collection(const fs::path &folder)
{
    const std::pair<const char *, ShaderType> known[] = {
        {"crt/crt-1tap.slangp", ShaderType::sdr},
        {"hdr/crt-sony-megatron-v2-default.slangp", ShaderType::hdr10},
        {"hdr/crt-sony-megatron-default-hdr.slangp", ShaderType::hdr10},
        {"hdr/crt-adamant-default.slangp", ShaderType::hdr10},
        {"bezel/Mega_Bezel/Presets/Base_CRT_Presets/MBZ__2__ADV-GLASS__GDV-NTSC.slangp", ShaderType::sdr}};
    for (const auto &[name, type] : known)
        check(inspect_preset(folder / name).type == type, std::string("collection: ") + name);
    std::map<std::string, int> count;
    for (const auto &entry : fs::recursive_directory_iterator(folder))
        if (entry.path().extension() == ".slangp")
        {
            const ShaderInfo info = inspect_preset(entry.path());
            count[info.last_pass.empty()              ? "last pass not found"
                  : info.type == ShaderType::hdr10 ? "HDR10"
                                                      : "SDR"]++;
        }
    for (const auto &[what, n] : count)
        printf("collection: %5d %s\n", n, what.c_str());
}
}

int main(int argc, char **argv)
{
    curves();
    pq();
    plans();
    odd_settings();
    presets();
    families();
    if (argc == 3 && std::string(argv[1]) == "--collection")
        collection(argv[2]);
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
