#version 460

// The TV shaders (present.glsl of the Vulkan renderer), one per variant: a PRESENT_* define goes before this source (see
// switch/app/CMakeLists.txt).

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 oColor;

layout(binding = 0) uniform sampler2D samp0;

// DisplayConstantBuffer
layout(std140, binding = 0) uniform cb0
{
	vec4 u_source_rect;
	vec4 u_target_rect;
	vec2 u_source_size;
	vec2 u_target_size;
	vec2 u_target_resolution;
	vec2 u_rcp_target_resolution;
	vec2 u_source_resolution;
	vec2 u_rcp_source_resolution;
};

#if defined(PRESENT_DIAGONAL) || defined(PRESENT_TRIANGULAR)
// Halves the two channels of a pixel that are not its own.
vec4 crt(uint channel)
{
	vec3 mask = mix(vec3(0.5), vec3(1.0), equal(uvec3(channel), uvec3(0u, 1u, 2u)));
	return texture(samp0, vTexCoord) * vec4(mask, 0.5);
}
#endif

#if defined(PRESENT_SCANLINES)

void main()
{
	uint line = uint(gl_FragCoord.y) & 1u;
	oColor = texture(samp0, vTexCoord) * ((line == 0u) ? vec4(1.0, 1.0, 1.0, 0.5) : vec4(0.5));
}

#elif defined(PRESENT_DIAGONAL)

void main()
{
	uvec2 p = uvec2(gl_FragCoord.xy);
	oColor = crt((p.x + (p.y % 3u)) % 3u);
}

#elif defined(PRESENT_TRIANGULAR)

void main()
{
	uvec2 p = uvec2(gl_FragCoord.xy);
	oColor = crt(((p.x + ((p.y >> 1) & 1u) * 3u) >> 1) % 3u);
}

#elif defined(PRESENT_WAVE)

void main()
{
	const float PI = 3.14159265359;
	float y = vTexCoord.y * u_source_resolution.y;
	oColor = (0.9 - 0.4 * cos(2.0 * PI * y)) * texture(samp0, vec2(vTexCoord.x, (floor(y) + 0.5) / u_source_resolution.y));
}

#elif defined(PRESENT_LOTTES)

const float SCAN_BRIGHTNESS = -8.0;
const float FILTER_CRT_AMOUNT = -3.0;
const float MASK_DARK = 0.5;
const float MASK_LIGHT = 1.5;
const float BLOOM_PIXEL = -1.5;
const float BLOOM_SCANLINE = -2.0;
const float BLOOM_AMOUNT = 0.15;

vec3 to_linear(vec3 c)
{
	return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, lessThanEqual(c, vec3(0.04045)));
}

vec3 to_srgb(vec3 c)
{
	return mix(1.055 * pow(c, vec3(0.41666)) - 0.055, c * 12.92, lessThan(c, vec3(0.0031308)));
}

vec3 fetch(vec2 pos, vec2 off)
{
	pos = (floor(pos * u_target_size + off) + vec2(0.5)) / u_target_size;
	vec3 color = to_linear(textureLod(samp0, pos, 0.0).rgb);
	return (max(abs(pos.x - 0.5), abs(pos.y - 0.5)) > 0.5) ? vec3(0.0) : color;
}

vec2 dist(vec2 pos)
{
	pos *= vec2(640.0, 480.0);
	return -((pos - floor(pos)) - vec2(0.5));
}

float gaus(float pos, float scale)
{
	return exp2(scale * pos * pos);
}

// The scanline and its bloom at pos. The rows next to it feed both, so each texel of them is read once.
vec3 crt(vec2 pos)
{
	vec2 dst = dist(pos);
	vec3 filtered = vec3(0.0);
	vec3 bloom = vec3(0.0);
	for (int row = -2; row <= 2; row++)
	{
		vec3 narrow = vec3(0.0), wide = vec3(0.0);
		float narrow_weight = 0.0, wide_weight = 0.0;
		int narrow_width = (row == 0 || abs(row) == 2) ? 2 : 1;
		int width = (abs(row) == 2) ? 2 : 3;
		for (int column = -width; column <= width; column++)
		{
			vec3 color = fetch(pos, vec2(float(column), float(row)));
			if (abs(column) <= narrow_width)
			{
				float weight = gaus(dst.x + float(column), FILTER_CRT_AMOUNT);
				narrow += color * weight;
				narrow_weight += weight;
			}
			float weight = gaus(dst.x + float(column), BLOOM_PIXEL);
			wide += color * weight;
			wide_weight += weight;
		}
		narrow /= narrow_weight;

		if (abs(row) < 2)
			filtered += narrow * gaus(dst.y + float(row), SCAN_BRIGHTNESS);
		bloom += ((abs(row) < 2) ? wide / wide_weight : narrow) * gaus(dst.y + float(row), BLOOM_SCANLINE);
	}
	return filtered + bloom * BLOOM_AMOUNT;
}

// VGA style shadow mask
vec3 shadow_mask(vec2 pos)
{
	pos = floor(pos * vec2(1.0, 0.5));
	float x = fract((pos.x + pos.y * 3.0) / 6.0);
	return (x < 0.333) ? vec3(MASK_LIGHT, MASK_DARK, MASK_DARK) :
		   (x < 0.666) ? vec3(MASK_DARK, MASK_LIGHT, MASK_DARK) : vec3(MASK_DARK, MASK_DARK, MASK_LIGHT);
}

void main()
{
	vec2 fragcoord = gl_FragCoord.xy - u_target_rect.xy;
	vec2 pos = fragcoord / u_target_size;
	oColor = vec4(to_srgb(crt(pos) * shadow_mask(fragcoord)), 1.0);
}

#elif defined(PRESENT_4XRGSS)

void main()
{
	vec2 dxy = vec2(abs(dFdx(vTexCoord.x)), abs(dFdy(vTexCoord.y)));
	const float s = 1.0 / 8.0;
	const float l = 3.0 / 8.0;

	vec3 color = texture(samp0, vTexCoord + vec2(s, l) * dxy).rgb;
	color += texture(samp0, vTexCoord + vec2(l, -s) * dxy).rgb;
	color += texture(samp0, vTexCoord + vec2(-s, -l) * dxy).rgb;
	color += texture(samp0, vTexCoord + vec2(-l, s) * dxy).rgb;
	oColor = vec4(color * 0.25, 1.0);
}

#elif defined(PRESENT_NXAGSS)

void main()
{
	vec2 ratio = (u_source_size / u_target_size) * 0.5;
	vec2 steps = floor(ratio);
	vec3 color = textureLod(samp0, vTexCoord, 0.0).rgb;
	float count = 1.0;

	for (float y = 0.0; y < steps.y; y++)
	{
		for (float x = 0.0; x < steps.x; x++)
		{
			vec2 offset = vec2(x, y) - ratio * 0.5;
			color += textureLod(samp0, vTexCoord + offset * u_rcp_source_resolution * 2.0, 0.0).rgb;
			count++;
		}
	}
	oColor = vec4(color / count, 1.0);
}

#endif
