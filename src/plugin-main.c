
#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <stdint.h>
#include <math.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("you")

const char *obs_module_name(void)
{
	return "Valorant Outline Smooth";
}

const char *obs_module_description(void)
{
	return "Reconstructed color-mask outline filter";
}

/* ---------------------------------------------------------
 * SHADER
 * --------------------------------------------------------- */

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float gap_radius;\n"
	"uniform float thickness;\n"
	"uniform float reconstruction;\n"
	"uniform float smooth_amount;\n"
	"uniform float smooth_radius;\n"
	"uniform float threshold;\n"
	"uniform float softness;\n"
	"uniform float strength;\n"
	"uniform float debug;\n"
	"\n"
	"sampler_state textureSampler {\n"
	"    Filter = Linear;\n"
	"    AddressU = Clamp;\n"
	"    AddressV = Clamp;\n"
	"};\n"
	"\n"
	"struct VertData {\n"
	"    float4 pos : POSITION;\n"
	"    float2 uv : TEXCOORD0;\n"
	"};\n"
	"\n"
	"VertData VSDefault(VertData v)\n"
	"{\n"
	"    VertData o;\n"
	"    o.pos = mul(float4(v.pos.xyz, 1.0), ViewProj);\n"
	"    o.uv = v.uv;\n"
	"    return o;\n"
	"}\n"
	"\n"
	"float raw_mask(float2 uv)\n"
	"{\n"
	"    float3 c = image.Sample(textureSampler, uv).rgb;\n"
	"    float d = distance(c, target_color.rgb);\n"
	"    float lo = tolerance * 0.55;\n"
	"    float hi = max(tolerance, lo + 0.0001);\n"
	"    return 1.0 - smoothstep(lo, hi, d);\n"
	"}\n"
	"\n"
	"float reconstructed_mask(float2 uv)\n"
	"{\n"
	"    float center = raw_mask(uv);\n"
	"    float r = gap_radius * reconstruction;\n"
	"    float2 x = float2(texel.x * r, 0.0);\n"
	"    float2 y = float2(0.0, texel.y * r);\n"
	"    float2 d1 = float2(texel.x, texel.y) * r * 0.70710678;\n"
	"    float2 d2 = float2(texel.x, -texel.y) * r * 0.70710678;\n"
	"\n"
	"    float expanded = center;\n"
	"    expanded = max(expanded, raw_mask(uv + x));\n"
	"    expanded = max(expanded, raw_mask(uv - x));\n"
	"    expanded = max(expanded, raw_mask(uv + y));\n"
	"    expanded = max(expanded, raw_mask(uv - y));\n"
	"    expanded = max(expanded, raw_mask(uv + d1));\n"
	"    expanded = max(expanded, raw_mask(uv - d1));\n"
	"    expanded = max(expanded, raw_mask(uv + d2));\n"
	"    expanded = max(expanded, raw_mask(uv - d2));\n"
	"\n"
	"    return lerp(center, expanded, reconstruction);\n"
	"}\n"
	"\n"
	"float smoothed_mask(float2 uv)\n"
	"{\n"
	"    float center = reconstructed_mask(uv);\n"
	"    float r = smooth_radius;\n"
	"    float2 x = float2(texel.x * r, 0.0);\n"
	"    float2 y = float2(0.0, texel.y * r);\n"
	"\n"
	"    float average = center;\n"
	"    average += reconstructed_mask(uv + x);\n"
	"    average += reconstructed_mask(uv - x);\n"
	"    average += reconstructed_mask(uv + y);\n"
	"    average += reconstructed_mask(uv - y);\n"
	"    average *= 0.2;\n"
	"\n"
	"    return lerp(center, average, smooth_amount);\n"
	"}\n"
	"\n"
	"float4 PSDraw(VertData v) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v.uv);\n"
	"    float center = smoothed_mask(v.uv);\n"
	"\n"
	"    float outer_radius = thickness + gap_radius * reconstruction;\n"
	"    float2 x = float2(texel.x * outer_radius, 0.0);\n"
	"    float2 y = float2(0.0, texel.y * outer_radius);\n"
	"    float2 d1 = float2(texel.x, texel.y) * outer_radius * 0.70710678;\n"
	"    float2 d2 = float2(texel.x, -texel.y) * outer_radius * 0.70710678;\n"
	"\n"
	"    float expanded = center;\n"
	"    expanded = max(expanded, raw_mask(v.uv + x));\n"
	"    expanded = max(expanded, raw_mask(v.uv - x));\n"
	"    expanded = max(expanded, raw_mask(v.uv + y));\n"
	"    expanded = max(expanded, raw_mask(v.uv - y));\n"
	"    expanded = max(expanded, raw_mask(v.uv + d1));\n"
	"    expanded = max(expanded, raw_mask(v.uv - d1));\n"
	"    expanded = max(expanded, raw_mask(v.uv + d2));\n"
	"    expanded = max(expanded, raw_mask(v.uv - d2));\n"
	"\n"
	"    float ring = saturate(expanded - center);\n"
	"    float lo = max(0.0, threshold - softness);\n"
	"    float hi = min(1.0, threshold + softness);\n"
	"    hi = max(hi, lo + 0.0001);\n"
	"    float alpha = saturate(smoothstep(lo, hi, ring) * strength);\n"
	"\n"
	"    if (debug > 0.5)\n"
	"        return float4(center, center, center, 1.0);\n"
	"\n"
	"    return float4(lerp(original.rgb, out_color.rgb, alpha), original.a);\n"
	"}\n"
	"\n"
	"technique Draw\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSDraw(v_in);\n"
	"    }\n"
	"}\n";

/* ---------------------------------------------------------
 * FILTER DATA
 * --------------------------------------------------------- */

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tolerance;
	gs_eparam_t *p_gap_radius;
	gs_eparam_t *p_thickness;
	gs_eparam_t *p_reconstruction;
	gs_eparam_t *p_smooth_amount;
	gs_eparam_t *p_smooth_radius;
	gs_eparam_t *p_threshold;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float gap_radius;
	float thickness;
	float reconstruction;
	float smooth_amount;
	float smooth_radius;
	float threshold;
	float softness;
	float strength;

	bool debug;
};

static const char *of_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Valorant Outline Smooth V12";
}

static float clampf(float x, float lo, float hi)
{
	return fminf(hi, fmaxf(lo, x));
}

/* ---------------------------------------------------------
 * SETTINGS UPDATE
 * --------------------------------------------------------- */

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;

	if (!f || !s)
		return;

	vec4_from_rgba(
		&f->target_color,
		(uint32_t)obs_data_get_int(s, "color") | 0xFF000000u
	);

	vec4_from_rgba(
		&f->out_color,
		(uint32_t)obs_data_get_int(s, "out_color") | 0xFF000000u
	);

	f->tolerance = clampf(
		(float)obs_data_get_double(s, "tolerance"),
		0.001f, 1.0f
	);

	f->gap_radius = clampf(
		(float)obs_data_get_double(s, "gap_radius"),
		0.0f, 32.0f
	);

	f->thickness = clampf(
		(float)obs_data_get_double(s, "thickness"),
		0.5f, 12.0f
	);

	f->reconstruction = clampf(
		(float)obs_data_get_double(s, "reconstruction"),
		0.0f, 1.0f
	);

	f->smooth_amount = clampf(
		(float)obs_data_get_double(s, "smooth_amount"),
		0.0f, 1.0f
	);

	f->smooth_radius = clampf(
		(float)obs_data_get_double(s, "smooth_radius"),
		0.0f, 5.0f
	);

	f->threshold = clampf(
		(float)obs_data_get_double(s, "threshold"),
		0.0f, 1.0f
	);

	f->softness = clampf(
		(float)obs_data_get_double(s, "softness"),
		0.0f, 0.5f
	);

	f->strength = clampf(
		(float)obs_data_get_double(s, "strength"),
		0.0f, 1.0f
	);

	f->debug = obs_data_get_bool(s, "debug");

	blog(
		LOG_INFO,
		"[outline-v12] Updated: tolerance=%.3f gap=%.2f thickness=%.2f reconstruction=%.2f smooth=%.2f strength=%.2f debug=%d",
		f->tolerance,
		f->gap_radius,
		f->thickness,
		f->reconstruction,
		f->smooth_amount,
		f->strength,
		f->debug ? 1 : 0
	);
}

/* ---------------------------------------------------------
 * CREATE / DESTROY
 * --------------------------------------------------------- */

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();

	char *error = NULL;

	f->effect = gs_effect_create(
		EFFECT_SRC,
		"valorant_outline_smooth_v12",
		&error
	);

	if (!f->effect) {
		blog(
			LOG_ERROR,
			"[outline-v12] Shader creation failed: %s",
			error ? error : "unknown error"
		);
	} else {
#define GET_PARAM(n) gs_effect_get_param_by_name(f->effect, n)
		f->p_texel = GET_PARAM("texel");
		f->p_target = GET_PARAM("target_color");
		f->p_out = GET_PARAM("out_color");
		f->p_tolerance = GET_PARAM("tolerance");
		f->p_gap_radius = GET_PARAM("gap_radius");
		f->p_thickness = GET_PARAM("thickness");
		f->p_reconstruction = GET_PARAM("reconstruction");
		f->p_smooth_amount = GET_PARAM("smooth_amount");
		f->p_smooth_radius = GET_PARAM("smooth_radius");
		f->p_threshold = GET_PARAM("threshold");
		f->p_softness = GET_PARAM("softness");
		f->p_strength = GET_PARAM("strength");
		f->p_debug = GET_PARAM("debug");
#undef GET_PARAM
	}

	bfree(error);

	obs_leave_graphics();

	if (!f->effect ||
	    !f->p_texel ||
	    !f->p_target ||
	    !f->p_out ||
	    !f->p_tolerance ||
	    !f->p_gap_radius ||
	    !f->p_thickness ||
	    !f->p_reconstruction ||
	    !f->p_smooth_amount ||
	    !f->p_smooth_radius ||
	    !f->p_threshold ||
	    !f->p_softness ||
	    !f->p_strength ||
	    !f->p_debug) {
		blog(LOG_ERROR, "[outline-v12] Missing shader parameter");
		if (f->effect) {
			obs_enter_graphics();
			gs_effect_destroy(f->effect);
			obs_leave_graphics();
		}
		bfree(f);
		return NULL;
	}

	of_update(f, settings);
	return f;
}

static void of_destroy(void *data)
{
	struct outline_filter *f = data;

	if (!f)
		return;

	obs_enter_graphics();

	if (f->effect)
		gs_effect_destroy(f->effect);

	obs_leave_graphics();

	bfree(f);
}

/* ---------------------------------------------------------
 * DEFAULTS
 * --------------------------------------------------------- */

static void of_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "color", 0xFFC83CFF);
	obs_data_set_default_int(s, "out_color", 0xFFC83CFF);

	obs_data_set_default_double(s, "tolerance", 0.18);
	obs_data_set_default_double(s, "gap_radius", 12.0);
	obs_data_set_default_double(s, "thickness", 3.0);
	obs_data_set_default_double(s, "reconstruction", 1.0);
	obs_data_set_default_double(s, "smooth_amount", 0.35);
	obs_data_set_default_double(s, "smooth_radius", 1.5);
	obs_data_set_default_double(s, "threshold", 0.12);
	obs_data_set_default_double(s, "softness", 0.06);
	obs_data_set_default_double(s, "strength", 1.0);

	obs_data_set_default_bool(s, "debug", false);
}

/* ---------------------------------------------------------
 * PROPERTIES
 * --------------------------------------------------------- */

static obs_properties_t *of_properties(void *data)
{
	UNUSED_PARAMETER(data);

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(
		p, "color",
		"Couleur cible du personnage"
	);

	obs_properties_add_float_slider(
		p, "tolerance",
		"01 - Detection tolerance",
		0.001, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "gap_radius",
		"02 - Reconstruction radius (px)",
		0.0, 32.0, 0.25
	);

	obs_properties_add_float_slider(
		p, "reconstruction",
		"03 - Reconstruction strength",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "thickness",
		"04 - Outline thickness (px)",
		0.5, 12.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "smooth_amount",
		"05 - Spatial smoothing",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "smooth_radius",
		"06 - Smoothing radius (px)",
		0.0, 5.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "threshold",
		"07 - Outline threshold",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "softness",
		"08 - Edge softness",
		0.0, 0.5, 0.001
	);

	obs_properties_add_float_slider(
		p, "strength",
		"09 - Outline strength",
		0.0, 1.0, 0.001
	);

	obs_properties_add_color(
		p, "out_color",
		"Final outline color"
	);

	obs_properties_add_bool(
		p, "debug",
		"Show reconstructed silhouette mask"
	);

	return p;
}

/* ---------------------------------------------------------
 * RENDER
 * --------------------------------------------------------- */

static void of_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);

	struct outline_filter *f = data;

	if (!f || !f->effect) {
		if (f)
			obs_source_skip_video_filter(f->source);
		return;
	}

	obs_source_t *target = obs_filter_get_target(f->source);

	if (!target) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	uint32_t width = obs_source_get_base_width(target);
	uint32_t height = obs_source_get_base_height(target);

	if (!width || !height) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/*
	 * OBS standard filter pipeline:
	 * begin -> set uniforms -> end.
	 *
	 * The built-in "image" texture is supplied by OBS.
	 */

	if (!obs_source_process_filter_begin(
		f->source,
		GS_RGBA,
		OBS_ALLOW_DIRECT_RENDERING
	)) {
		return;
	}

	struct vec2 texel;
	vec2_set(
		&texel,
		1.0f / (float)width,
		1.0f / (float)height
	);

	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);

	gs_effect_set_float(f->p_tolerance, f->tolerance);
	gs_effect_set_float(f->p_gap_radius, f->gap_radius);
	gs_effect_set_float(f->p_thickness, f->thickness);
	gs_effect_set_float(f->p_reconstruction, f->reconstruction);
	gs_effect_set_float(f->p_smooth_amount, f->smooth_amount);
	gs_effect_set_float(f->p_smooth_radius, f->smooth_radius);
	gs_effect_set_float(f->p_threshold, f->threshold);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	obs_source_process_filter_end(
		f->source,
		f->effect,
		width,
		height
	);
}

/* ---------------------------------------------------------
 * SOURCE INFO
 * --------------------------------------------------------- */

static struct obs_source_info outline_filter_info = {
	.id = "valorant_outline_smooth",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,

	.get_name = of_get_name,
	.create = of_create,
	.destroy = of_destroy,
	.update = of_update,
	.get_defaults = of_defaults,
	.get_properties = of_properties,

	.video_render = of_render,
};

bool obs_module_load(void)
{
	obs_register_source(&outline_filter_info);
	blog(LOG_INFO, "[outline-v12] loaded");
	return true;
}
