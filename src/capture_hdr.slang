#version 450
#pragma format R16G16B16A16_SFLOAT

// Capture pass for HDR output: like capture.slang (see there for the first six
// parameters), it rebuilds the game's native-resolution picture from the frame, and also
// turns HDR into the kind of picture RetroArch shaders expect: Rec.709 colours, values
// from 0 to 1, SDR gamma. Colours outside Rec.709 are clipped.
//
// Steps: decode to linear light where 1.0 is paper white; convert to Rec.709; limit to
// 0..peak; fit that range into 0..1 with the chosen curve; apply gamma. output_hdr.slang
// undoes the curve and the gamma after the user's shader; Megatron and Adamant undo them
// themselves. The curves are the ones in src/hdr.h.
// Exception: with Megatron v1's curve, measured on luma, bright saturated colours exceed 1.
// Megatron v1 cannot show those at full brightness and clips them itself.

#pragma parameter rra_rect_x "Game picture: left edge in the frame (pixels)" 0.0 0.0 16384.0 1.0
#pragma parameter rra_rect_y "Game picture: top edge in the frame (pixels)" 0.0 0.0 16384.0 1.0
#pragma parameter rra_rect_w "Game picture: width in the frame (pixels)" 1.0 1.0 16384.0 1.0
#pragma parameter rra_rect_h "Game picture: height in the frame (pixels)" 1.0 1.0 16384.0 1.0
#pragma parameter rra_native_w "Game picture: native width" 1.0 1.0 16384.0 1.0
#pragma parameter rra_native_h "Game picture: native height" 1.0 1.0 16384.0 1.0
#pragma parameter rra_input "Frame holds: HDR10 | scRGB | SDR | linear SDR" 0.0 0.0 3.0 1.0
#pragma parameter rra_fit "Curve: none | linear | curve | curve in Rec.2020 | Megatron v1" 1.0 0.0 4.0 1.0
#pragma parameter rra_peak "Game peak brightness (nits)" 1000.0 1.0 10500.0 1.0
#pragma parameter rra_white "Game paper white (nits)" 203.0 1.0 10000.0 1.0
#pragma parameter rra_gamma "Gamma of the output" 2.4 1.0 5.0 0.01

layout(push_constant) uniform Push
{
    vec4 OutputSize;
    float rra_rect_x;
    float rra_rect_y;
    float rra_rect_w;
    float rra_rect_h;
    float rra_native_w;
    float rra_native_h;
    float rra_input;
    float rra_fit;
    float rra_peak;
    float rra_white;
    float rra_gamma;
} params;

layout(std140, set = 0, binding = 0) uniform UBO
{
    mat4 MVP;
} global;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;

void main()
{
    gl_Position = global.MVP * Position;
    vTexCoord = TexCoord;
}

#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;

// Colour matrices (ITU-R BT.2087, linear light), written by rows: use as `colour * matrix`.
const mat3 k709To2020 = mat3(0.627403896, 0.329283038, 0.043313066,
                             0.069097289, 0.919540395, 0.011362316,
                             0.016391439, 0.088013308, 0.895595253);
const mat3 k2020To709 = mat3(1.660491002, -0.587641138, -0.072849864,
                             -0.124550475, 1.132899897, -0.008349422,
                             -0.018150763, -0.100578898, 1.118729661);

// SMPTE ST 2084 ("PQ"): signal to brightness in nits.
vec3 pq_decode(vec3 signal)
{
    const vec3 p = pow(clamp(signal, 0.0, 1.0), vec3(1.0 / 78.84375));
    return 10000.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), vec3(1.0 / 0.1593017578125));
}

// The factor that fits a colour (linear, 1.0 = paper white) into 0..1. All three channels
// are multiplied by the same number, so the colour's hue stays the same.
float fit_factor(vec3 c)
{
    const float R = params.rra_peak / params.rra_white;
    const int fit = int(params.rra_fit + 0.5);
    if (fit == 1)
        return 1.0 / R;
    if (fit == 2 || fit == 3)
    {
        const vec3 m = fit == 3 ? c * k709To2020 : c;
        return 1.0 / (1.0 + (1.0 - 1.0 / R) * max(m.r, max(m.g, m.b)));
    }
    if (fit == 4)
    {
        // The inverse of Megatron v1's curve, which works on luma.
        const float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
        if (luma <= 1.0)
            return 1.0 / (1.0 + luma);
        const float pole = (R + 0.0001) / (R + 0.0001 - 1.0);
        const float t = luma - (1.0 - 0.5 * pole / (pole - 0.5));
        return t * pole / (pole + t) / luma;
    }
    return 1.0;
}

// `v`, or 0 when it is negative or not a number.
float positive(float v)
{
    return v > 0.0 ? v : 0.0;
}

void main()
{
    // The frame pixel at the centre of this native pixel's cell, as in capture.slang.
    const uvec2 cell = uvec2(vTexCoord * params.OutputSize.xy);
    const uvec2 origin = uvec2(params.rra_rect_x, params.rra_rect_y);
    const uvec2 size = uvec2(params.rra_rect_w, params.rra_rect_h);
    const uvec2 native = uvec2(params.rra_native_w, params.rra_native_h);
    const uvec2 p = origin + ((2u * cell + 1u) * size) / (2u * native);
    vec3 c = texelFetch(Source, ivec2(p), 0).rgb;

    const int kind = int(params.rra_input + 0.5);
    if (kind == 0)
        c = (pq_decode(c) * k2020To709) / params.rra_white;
    else if (kind == 1)
        c = c * (80.0 / params.rra_white);
    c = vec3(positive(c.r), positive(c.g), positive(c.b));
    c = min(c, vec3(kind < 2 ? params.rra_peak / params.rra_white : 1.0));
    if (kind != 2)
        c = pow(c * fit_factor(c), vec3(1.0 / params.rra_gamma));
    FragColor = vec4(c, 1.0);
}
