#pragma once
// HDR decisions: which conversions a frame needs when the game's output is HDR, and the
// brightness curves they use. Plain C++ without graphics or Windows calls, so it can be
// tested anywhere (tools/hdr_test.cpp).
//
// On an HDR output the add-on draws in three steps: the capture shader (capture_hdr.slang)
// turns the HDR frame into the small SDR-style picture RetroArch shaders expect, the
// user's shader runs on it, and the output shader (output_hdr.slang) turns the result into
// what the screen expects. make_hdr_plan() chooses the settings of all three.

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace hdr
{
// How the pixels of the game's output are stored. `none` is SDR, or an HDR kind the
// add-on does not support.
enum class Encoding
{
    none,
    hdr10, // Rec.2020 colours, SMPTE ST 2084 ("PQ") brightness, 10 bits per channel
    scrgb, // Rec.709 colours, linear light with 1.0 = 80 nits, 16-bit float
};

// What the game's picture holds. It can differ from the output's encoding: ReShade
// AutoHDR switches the output to HDR but converts the picture only after this add-on ran.
enum class Picture
{
    hdr,        // stored as the output's encoding says
    sdr,        // SDR values (0..1, with SDR gamma)
    sdr_linear, // SDR values stored as linear light (0..1)
};

// What the last pass of the user's shader writes.
enum class ShaderType
{
    sdr,
    hdr10,
};

// HDR shaders that expand brightness with a curve of their own.
enum class Family
{
    none,
    megatron_v1,
    megatron_v2,
    adamant,
};

// The capture shader's input decoding. The values are its rra_input parameter.
enum class Input
{
    pq = 0,
    scrgb = 1,
    sdr = 2,
    sdr_linear = 3,
};

// The curves that fit HDR brightness into 0..1. The values are the rra_fit parameter of
// the capture shader and the rra_unfit parameter of the output shader.
enum class Fit
{
    none = 0,
    linear = 1,      // divide by the peak
    curve = 2,       // compress highlights, measured on the brightest Rec.709 channel
    curve_2020 = 3,  // the same, measured in Rec.2020: the inverse of Megatron v2's curve
    megatron_v1 = 4, // the inverse of Megatron v1's curve, measured on luma
};

// The user's HDR settings.
struct Settings
{
    Picture picture = Picture::hdr;
    float peak = 1000;      // brightest highlight of the game, in nits
    float white = 203;      // the game's paper white, in nits
    float output_white = 0; // paper white after the shader, in nits; 0 = same as `white`
    bool sdr_curve = false; // SDR shaders: false = Fit::linear, true = Fit::curve
    float gamma = 2.4f;     // gamma of the picture SDR shaders get and return
    int shader_output = 0;  // what the shader writes: 0 = find out, 1 = SDR, 2 = HDR10
};

// Everything needed to draw one frame. Brightness is in nits.
struct Plan
{
    // Capture shader.
    Input input = Input::pq;
    Fit fit = Fit::linear;
    float peak = 1000, white = 203;
    float encode_gamma = 2.4f;
    // The user's shader.
    uint32_t color_space = 0;                          // librashader's value: 0 = SDR, 1 = HDR10
    float brightness_nits = 203;                       // paper white, for shaders that ask for it
    std::vector<std::pair<std::string, float>> driven; // shader parameters set by the add-on
    // Output shader.
    bool output_pass = true; // false: the shader's result already is what the output needs
    bool from_pq = false;    // the shader wrote HDR10, not SDR
    Encoding to = Encoding::hdr10;
    Fit unfit = Fit::linear;
    float unfit_peak = 1000, unfit_white = 203;
    float scale = 1000; // Fit::linear: brightness of the shader's 1.0
    float decode_gamma = 2.4f;
};

// Chooses the conversions for a frame of encoding `to` (not Encoding::none).
// `shader_gamma_in` is the gamma a shader of `family` decodes its input with (its
// parameter hcrt_gamma_in); ignored for Family::none. Settings that make no sense
// (peak below paper white, zero, not a number) are corrected to the nearest usable ones.
Plan make_hdr_plan(Encoding to, const Settings &settings, ShaderType type, Family family, float shader_gamma_in);

// The curves for a grey value. `x` is linear light with 1.0 = paper white, `R` is peak /
// paper white (above 1). fit() turns 0..R into 0..1, unfit() turns it back. The shaders
// contain the same formulas.
float fit(Fit f, float x, float R);
float unfit(Fit f, float y, float R);

// SMPTE ST 2084: brightness in nits (0..10000) to a signal of 0..1, and back.
float pq_encode(float nits);
float pq_decode(float signal);

// What a preset file says about its output.
struct ShaderInfo
{
    ShaderType type = ShaderType::sdr;
    std::string last_pass; // path (UTF-8) of the last pass's shader file; empty if not found
};

// Finds the last pass of the preset `slangp`, following "#reference" lines, and reads the
// output format its shader declares ("#pragma format", also in included files). As in
// RetroArch, only that can mark a shader as HDR; a preset that merely asks for a float
// texture for its last pass does not. A declared float format counts only when the shader
// also reads RetroArch's HDRMode: 53 Mega Bezel presets use float just to avoid banding.
// Anything that cannot be read is an SDR shader.
// Never throws.
ShaderInfo inspect_preset(const std::filesystem::path &slangp);

// Recognises the shader family by the parameters the shader has.
Family family_of(const std::vector<std::string> &parameter_names);

// What the shader writes, from (first match wins) the user's choice
// (Settings::shader_output), its own HDR switch being off (`hcrt_hdr_off`), and the
// format it declares.
ShaderType shader_type(const ShaderInfo &info, bool hcrt_hdr_off, int shader_output);
}
