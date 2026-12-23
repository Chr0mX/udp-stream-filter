// udp_stream_effects.cpp -- optional GPU sharpen / colour correction for the
// outgoing stream. It reads the captured crop and writes a second render
// target, so nothing OBS displays is touched.
#include "udp_stream_filter.h"

// Embedded rather than shipped in data/, so there is no file to install or lose.
static const char *EFFECTS_SHADER = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float2 texel;
uniform float sharpen;
uniform float brightness;
uniform float contrast;
uniform float saturation;
uniform float inv_gamma;

sampler_state def_sampler {
	Filter = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData vert_out;
	vert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv = v_in.uv;
	return vert_out;
}

float4 PSEffects(VertData v_in) : TARGET
{
	float4 src = image.Sample(def_sampler, v_in.uv);
	float3 around = image.Sample(def_sampler, v_in.uv + float2(texel.x, 0.0)).rgb +
			image.Sample(def_sampler, v_in.uv - float2(texel.x, 0.0)).rgb +
			image.Sample(def_sampler, v_in.uv + float2(0.0, texel.y)).rgb +
			image.Sample(def_sampler, v_in.uv - float2(0.0, texel.y)).rgb;
	float3 rgb = src.rgb + (src.rgb - around * 0.25) * sharpen;

	rgb = (rgb - float3(0.5, 0.5, 0.5)) * contrast + float3(0.5 + brightness, 0.5 + brightness, 0.5 + brightness);
	float luma = dot(rgb, float3(0.2126, 0.7152, 0.0722));
	rgb = lerp(float3(luma, luma, luma), rgb, saturation);
	rgb = pow(saturate(rgb), float3(inv_gamma, inv_gamma, inv_gamma));
	return float4(rgb, src.a);
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader = PSEffects(v_in);
	}
}
)";

static bool load_effect(udp_stream_filter *f)
{
	if (f->fx_effect)
		return true;
	if (f->fx_failed)
		return false;

	// No file name: a named effect is cached by libobs for the whole session
	// and gs_effect_destroy() would not free it.
	char *error = nullptr;
	f->fx_effect = gs_effect_create(EFFECTS_SHADER, nullptr, &error);
	if (!f->fx_effect) {
		f->fx_failed = true;
		blog(LOG_ERROR, "[xudp] stream effects shader failed to compile, streaming without them: %s",
		     error ? error : "unknown error");
	}
	bfree(error);
	return f->fx_effect != nullptr;
}

static void set_float(gs_effect_t *effect, const char *name, float value)
{
	gs_effect_set_float(gs_effect_get_param_by_name(effect, name), value);
}

gs_texture_t *apply_stream_effects(udp_stream_filter *f, const StreamEffects &fx, gs_texture_t *input, uint32_t width,
				   uint32_t height, int downscale_to)
{
	if (!load_effect(f))
		return nullptr;
	if (!f->fx_render)
		f->fx_render = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_texrender_reset(f->fx_render);

	// Stored values in, stored values out: no sRGB conversion, no blending.
	const bool was_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_enable_blending(false);

	gs_texture_t *output = nullptr;
	if (gs_texrender_begin(f->fx_render, width, height)) {
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);

		// Sharpen samples one *output* pixel apart, so the effect is not
		// averaged away when the frame is downscaled afterwards.
		struct vec2 texel;
		vec2_set(&texel, 1.0f / (float)width, 1.0f / (float)height);
		if (downscale_to > 0 && (uint32_t)downscale_to < width)
			texel.x = 1.0f / (float)downscale_to;
		if (downscale_to > 0 && (uint32_t)downscale_to < height)
			texel.y = 1.0f / (float)downscale_to;

		gs_effect_set_texture(gs_effect_get_param_by_name(f->fx_effect, "image"), input);
		gs_effect_set_vec2(gs_effect_get_param_by_name(f->fx_effect, "texel"), &texel);
		set_float(f->fx_effect, "sharpen", fx.sharpen);
		set_float(f->fx_effect, "brightness", fx.brightness);
		set_float(f->fx_effect, "contrast", fx.contrast);
		set_float(f->fx_effect, "saturation", fx.saturation);
		set_float(f->fx_effect, "inv_gamma", 1.0f / fx.gamma);

		while (gs_effect_loop(f->fx_effect, "Draw"))
			gs_draw_sprite(input, 0, width, height);

		gs_texrender_end(f->fx_render);
		output = gs_texrender_get_texture(f->fx_render);
	}

	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(was_srgb);
	return output;
}
