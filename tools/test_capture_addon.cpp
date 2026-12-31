// A second ReShade add-on (TestCapture.addon64), used only by the end-to-end test
// (tests/e2e.py). It runs next to the RetroArch Shaders add-on inside a game (in tests,
// the stand-in game testhost/) and, at given frame numbers, saves screenshots, switches
// ReShade presets and copies files. Tests need no keyboard input, so they never need the
// game window to have focus. Works with every graphics API ReShade supports.
//
// What to do comes from the RRA_TEST_SCRIPT environment variable: a ';' separated list
// of steps, each "<frame>:<action>=<argument>":
//   <frame>:shot=<path.png>     save the frame (after all effects) as PNG; frames that can
//                               hold HDR (10-bit, 16-bit float) also unchanged, see write_raw
//   <frame>:preset=<path.ini>   switch ReShade preset
//   <frame>:copy=<src>|<dst>    copy a file (simulates a user dropping one in)
// Frame numbers count the frames ReShade has finished: "shot" at frame N captures the
// frame drawn after N frames were presented; "preset" and "copy" at frame N run just
// after the N-th frame is presented. Each step is reported in ReShade.log.

#include <reshade.hpp>

#include "png_io.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// The add-on's name and description, read by ReShade for its list of add-ons.
extern "C" __declspec(dllexport) const char *NAME = "reshade-retroarch test capture";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Scripted screenshots for tests.";

namespace
{
// One scripted step: at frame `frame`, do `action` ("shot", "preset" or "copy") with
// argument `arg`.
struct Step
{
    unsigned frame;
    std::string action, arg;
};
std::vector<Step> g_steps; // the whole script, in the order given
unsigned g_frame = 0;      // frames presented so far

// Converts a UTF-8 string (a path from the script) to UTF-16, the form Windows file
// functions take.
std::wstring widen(const std::string &s)
{
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), int(w.size()));
    w.pop_back();
    return w;
}

// Parses the script text (format at the top of the file) and appends its steps to
// g_steps. Items without a ':' followed later by a '=' are ignored. The argument is
// everything after the first '=', so paths may contain ':' (drive letters).
void parse(const std::string &script)
{
    size_t start = 0;
    while (start < script.size())
    {
        size_t end = script.find(';', start);
        if (end == std::string::npos)
            end = script.size();
        const std::string item = script.substr(start, end - start);
        const size_t colon = item.find(':'), eq = item.find('=');
        if (colon != std::string::npos && eq != std::string::npos && eq > colon)
            g_steps.push_back({unsigned(std::stoul(item.substr(0, colon))), item.substr(colon + 1, eq - colon - 1),
                               item.substr(eq + 1)});
        start = end + 1;
    }
}

// A frame read back from the GPU, in its own format.
struct RawFrame
{
    std::vector<uint8_t> bytes; // rows packed one after the other, top row first
    uint32_t width = 0, height = 0;
    reshade::api::format format = reshade::api::format::unknown;
};

// Saves `f` to `path`: width, height and format (ReShade's number, the same as DXGI's) as
// 32-bit integers, then the pixels as they are. tests/e2e.py reads it with read_raw().
bool write_raw(const std::wstring &path, const RawFrame &f)
{
    FILE *file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0)
        return false;
    const uint32_t header[3] = {f.width, f.height, uint32_t(f.format)};
    const bool ok = fwrite(header, sizeof(header), 1, file) == 1 &&
                    fwrite(f.bytes.data(), 1, f.bytes.size(), file) == f.bytes.size();
    return fclose(file) == 0 && ok;
}

// The value of a 16-bit float, limited to 0..1, as 0..255.
uint8_t half_to_byte(uint16_t h)
{
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    const float v = exponent == 0 ? std::ldexp(float(mantissa), -24) : std::ldexp(float(mantissa + 1024), exponent - 25);
    return (h & 0x8000) != 0 ? 0 : v >= 1 ? 255 : uint8_t(v * 255.0f + 0.5f);
}

// Copies the back buffer (the texture the frame is drawn into, reached through the
// render target view `rtv`) to the CPU as 8-bit RGBA: fills `out` with rows packed one
// after the other, top row first, and sets `w` and `h`. Returns false if that is not
// possible (for example a multisampled back buffer). Handles 8-bit RGBA/BGRA/RGBX/BGRX
// (sRGB or not, values taken as stored) and 10-bit RGB/BGR, keeping the top 8 bits of
// each 10-bit channel, and 16-bit float, where only 0..1 can be shown. `raw` gets the
// frame unchanged.
//
// Works on every graphics API: it only uses ReShade's API, the same way ReShade's own
// screenshot code does (copy into a CPU-readable "readback" texture, wait for the GPU,
// read). It does not use ReShade's capture_screenshot, which returns 10-bit frames
// still packed and fails for sRGB ones.
bool read_frame(reshade::api::effect_runtime *runtime, reshade::api::resource_view rtv, std::vector<uint8_t> &out,
                uint32_t &w, uint32_t &h, RawFrame &raw)
{
    using namespace reshade::api;
    device *const dev = runtime->get_device();
    const resource res = dev->get_resource_from_view(rtv);
    const resource_desc desc = dev->get_resource_desc(res);
    if (desc.type != resource_type::texture_2d || desc.texture.samples != 1)
        return false;
    // The same format without sRGB: the bytes are what matter.
    const format fmt = format_to_default_typed(desc.texture.format, 0);

    resource readback = {};
    if (!dev->create_resource(resource_desc(desc.texture.width, desc.texture.height, 1, 1, fmt, 1, memory_heap::readback,
                                            resource_usage::copy_dest),
                              nullptr, resource_usage::copy_dest, &readback))
        return false;

    // During reshade_finish_effects the back buffer is being used as a render target.
    command_queue *const queue = runtime->get_command_queue();
    command_list *const cmd = queue->get_immediate_command_list();
    cmd->barrier(res, resource_usage::render_target, resource_usage::copy_source);
    cmd->copy_texture_region(res, 0, nullptr, readback, 0, nullptr);
    cmd->barrier(res, resource_usage::copy_source, resource_usage::render_target);
    queue->flush_immediate_command_list();
    queue->wait_idle();

    subresource_data data = {};
    const bool ok = dev->map_texture_region(readback, 0, nullptr, map_access::read_only, &data);
    if (ok)
    {
        w = desc.texture.width;
        h = desc.texture.height;
        out.resize(size_t(w) * h * 4);
        const uint32_t pixel = fmt == format::r16g16b16a16_float ? 8 : 4;
        raw = {std::vector<uint8_t>(size_t(w) * h * pixel), w, h, fmt};
        for (uint32_t y = 0; y < h; ++y)
        {
            const uint8_t *src = static_cast<const uint8_t *>(data.data) + size_t(y) * data.row_pitch;
            uint8_t *dst = out.data() + size_t(y) * w * 4;
            memcpy(raw.bytes.data() + size_t(y) * w * pixel, src, size_t(w) * pixel);
            for (uint32_t x = 0; x < w; ++x, src += pixel, dst += 4)
            {
                uint32_t v;
                memcpy(&v, src, 4);
                switch (fmt)
                {
                case format::r10g10b10a2_unorm: // red in bits 0-9, green 10-19, blue 20-29
                    dst[0] = uint8_t((v & 0x3FF) >> 2);
                    dst[1] = uint8_t(((v >> 10) & 0x3FF) >> 2);
                    dst[2] = uint8_t(((v >> 20) & 0x3FF) >> 2);
                    break;
                case format::b10g10r10a2_unorm: // blue in bits 0-9, green 10-19, red 20-29
                    dst[0] = uint8_t(((v >> 20) & 0x3FF) >> 2);
                    dst[1] = uint8_t(((v >> 10) & 0x3FF) >> 2);
                    dst[2] = uint8_t((v & 0x3FF) >> 2);
                    break;
                case format::b8g8r8a8_unorm:
                case format::b8g8r8x8_unorm:
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    break;
                case format::r16g16b16a16_float:
                    for (int c = 0; c < 3; ++c)
                    {
                        uint16_t half;
                        memcpy(&half, src + c * 2, 2);
                        dst[c] = half_to_byte(half);
                    }
                    break;
                default: // r8g8b8a8_unorm, r8g8b8x8_unorm
                    dst[0] = src[0];
                    dst[1] = src[1];
                    dst[2] = src[2];
                    break;
                }
                dst[3] = 255;
            }
        }
        dev->unmap_texture_region(readback, 0);
    }
    dev->destroy_resource(readback);
    return ok;
}

// ReShade calls this every frame right after it has rendered its effects (the RetroArch
// Shaders add-on works just before them), with `rtv` the back buffer's render target
// view. Runs this frame's "shot" steps: saves the back buffer to the step's PNG path,
// and an HDR-capable one also to <path>.raw.
void on_finish_effects(reshade::api::effect_runtime *runtime, reshade::api::command_list *,
                       reshade::api::resource_view rtv, reshade::api::resource_view)
{
    for (const Step &s : g_steps)
    {
        if (s.frame != g_frame || s.action != "shot")
            continue;
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> pixels;
        RawFrame raw;
        bool ok = read_frame(runtime, rtv, pixels, w, h, raw) && save_png(widen(s.arg).c_str(), pixels.data(), w, h, w * 4);
        if (ok && (raw.format == reshade::api::format::r16g16b16a16_float ||
                   raw.format == reshade::api::format::r10g10b10a2_unorm))
            ok = write_raw(widen(s.arg + ".raw"), raw);
        reshade::log::message(ok ? reshade::log::level::info : reshade::log::level::error,
                              ("test capture: frame " + std::to_string(g_frame) + " -> " + s.arg).c_str());
    }
}

// ReShade calls this at the end of every frame, after drawing its overlay. Counts the
// frame, then runs the "preset" steps (switch to the ReShade preset .ini at the step's
// path) and "copy" steps (copy file <src> to <dst>, replacing it) for the new count.
void on_present(reshade::api::effect_runtime *runtime)
{
    ++g_frame;
    for (const Step &s : g_steps)
    {
        if (s.frame != g_frame)
            continue;
        if (s.action == "preset")
        {
            runtime->set_current_preset_path(s.arg.c_str());
            reshade::log::message(reshade::log::level::info,
                                  ("test capture: frame " + std::to_string(g_frame) + " preset " + s.arg).c_str());
        }
        else if (s.action == "copy")
        {
            const size_t bar = s.arg.find('|');
            const bool ok = bar != std::string::npos &&
                            CopyFileW(widen(s.arg.substr(0, bar)).c_str(), widen(s.arg.substr(bar + 1)).c_str(), FALSE);
            reshade::log::message(ok ? reshade::log::level::info : reshade::log::level::error,
                                  ("test capture: frame " + std::to_string(g_frame) + " copy " + s.arg).c_str());
        }
    }
}
}

// Entry point ReShade calls when it loads this add-on DLL. Registers the add-on with
// ReShade, reads and parses RRA_TEST_SCRIPT (if set), and subscribes the two callbacks
// above to ReShade's events. Returns false if the registration fails (ReShade then
// does not load the add-on).
extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon_module, HMODULE)
{
    if (!reshade::register_addon(addon_module))
        return false;
    size_t len = 0;
    getenv_s(&len, nullptr, 0, "RRA_TEST_SCRIPT"); // size, including the terminator
    if (len > 0)
    {
        std::string buf(len, '\0');
        if (getenv_s(&len, buf.data(), buf.size(), "RRA_TEST_SCRIPT") == 0)
            parse(buf.c_str());
        reshade::log::message(reshade::log::level::info,
                              ("test capture: " + std::to_string(g_steps.size()) + " scripted steps").c_str());
    }
    reshade::register_event<reshade::addon_event::reshade_finish_effects>(on_finish_effects);
    reshade::register_event<reshade::addon_event::reshade_present>(on_present);
    return true;
}

// Called by ReShade when it unloads this add-on DLL: unregisters the add-on.
extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon_module, HMODULE)
{
    reshade::unregister_addon(addon_module);
}
