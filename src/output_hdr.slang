#version 450
#pragma format R16G16B16A16_SFLOAT

// Output pass for HDR output: turns the result of the user's RetroArch shader into what
// the game's HDR swap chain holds, HDR10 (Rec.2020, PQ) or scRGB (Rec.709, linear,
// 1.0 = 80 nits).
//
// The shader's result is either an SDR picture made from what capture_hdr.slang delivered,
// whose gamma and curve are undone here, or HDR10 made by an HDR shader, which only needs
// converting to scRGB. The curves are the ones in src/hdr.h.
// The add-on draws straight into the frame's format, whatever "#pragma format" says.

#pragma parameter rra_from_pq "The shader wrote: SDR | HDR10" 0.0 0.0 1.0 1.0
#pragma parameter rra_to_scrgb "Output is: HDR10 | scRGB" 0.0 0.0 1.0 1.0
#pragma parameter rra_unfit "Curve to undo: linear (1) | curve (2)" 1.0 1.0 2.0 1.0
#pragma parameter rra_unfit_peak "Peak brightness (nits)" 1000.0 1.0 10500.0 1.0
#pragma parameter rra_unfit_white "Paper white of the output (nits)" 203.0 1.0 10000.0 1.0
#pragma parameter rra_scale "Linear: brightness of the shader's 1.0 (nits)" 1000.0 0.0 100000000.0 1.0
#pragma parameter rra_out_gamma "Gamma of the shader's result" 2.4 1.0 5.0 0.01

layout(push_constant) uniform Push
{
    float rra_from_pq;
    float rra_to_scrgb;
    float rra_unfit;
    float rra_unfit_peak;
    float rra_unfit_white;
    float rra_scale;
    float rra_out_gamma;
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

// Brightness in nits to SMPTE ST 2084 ("PQ") signal.
vec3 pq_encode(vec3 nits)
{
    const vec3 p = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), vec3(78.84375));
}

void main()
{
    const vec3 shaded = texture(Source, vTexCoord).rgb;
    const bool to_scrgb = params.rra_to_scrgb > 0.5;
    if (params.rra_from_pq > 0.5)
    {
        // Rec.2020 colours outside Rec.709 become negative numbers, which scRGB allows.
        FragColor = vec4(to_scrgb ? (pq_decode(shaded) * k2020To709) / 80.0 : shaded, 1.0);
        return;
    }
    // Linear light; then brightness in nits.
    vec3 c = pow(clamp(shaded, 0.0, 1.0), vec3(params.rra_out_gamma));
    if (params.rra_unfit > 1.5)
    {
        const float k = 1.0 - params.rra_unfit_white / params.rra_unfit_peak;
        c *= params.rra_unfit_white / (1.0 - k * max(c.r, max(c.g, c.b)));
    }
    else
        c *= params.rra_scale;
    c = min(c, vec3(params.rra_unfit_peak));
    FragColor = vec4(to_scrgb ? c / 80.0 : pq_encode(c * k709To2020), 1.0);
}
