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
	return "Morphological character silhouette reconstruction";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform texture2d mask_tex;\n"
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
	"    return 1.0 - smoothstep(tolerance * 0.55, tolerance, d);\n"
	"}\n"
	"\n"
	"float4 PSDetect(VertData v) : TARGET\n"
	"{\n"
	"    float4 c = image.Sample(textureSampler, v.uv);\n"
	"    return float4(c.rgb, raw_mask(v.uv));\n"
	"}\n"
	"\n"
	"float4 PSDilate(VertData v) : TARGET\n"
	"{\n"
	"    float m = image.Sample(textureSampler, v.uv).a;\n"
	"\n"
	"    for (int i = 0; i < 16; i++) {\n"
	"        float angle = (float)i * 0.39269908;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        float2 offset = dir * texel * gap_radius;\n"
	"\n"
	"        m = max(m, image.Sample(textureSampler, v.uv + offset).a);\n"
	"    }\n"
	"\n"
	"    return float4(m, m, m, m);\n"
	"}\n"
	"\n"
	"float4 PSErode(VertData v) : TARGET\n"
	"{\n"
	"    float m = image.Sample(textureSampler, v.uv).a;\n"
	"\n"
	"    for (int i = 0; i < 16; i++) {\n"
	"        float angle = (float)i * 0.39269908;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        float2 offset = dir * texel * gap_radius;\n"
	"\n"
	"        m = min(m, image.Sample(textureSampler, v.uv + offset).a);\n"
	"    }\n"
	"\n"
	"    return float4(m, m, m, m);\n"
	"}\n"
	"\n"
	"float shape_at(float2 uv)\n"
	"{\n"
	"    float original = image.Sample(textureSampler, uv).a;\n"
	"    float reconstructed = mask_tex.Sample(textureSampler, uv).a;\n"
	"\n"
	"    return lerp(original, reconstructed, reconstruction);\n"
	"}\n"
	"\n"
	"float smooth_shape(float2 uv)\n"
	"{\n"
	"    float center = shape_at(uv);\n"
	"    float average = center;\n"
	"\n"
	"    for (int i = 0; i < 8; i++) {\n"
	"        float angle = (float)i * 0.78539816;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        average += shape_at(uv + dir * texel * smooth_radius);\n"
	"    }\n"
	"\n"
	"    average /= 9.0;\n"
	"\n"
	"    return lerp(center, average, smooth_amount);\n"
	"}\n"
	"\n"
	"float4 PSFinal(VertData v) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v.uv);\n"
	"    float center = smooth_shape(v.uv);\n"
	"    float expanded = center;\n"
	"\n"
	"    for (int i = 0; i < 16; i++) {\n"
	"        float angle = (float)i * 0.39269908;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        float2 offset = dir * texel * thickness;\n"
	"\n"
	"        expanded = max(expanded, shape_at(v.uv + offset));\n"
	"    }\n"
	"\n"
	"    float ring = saturate(expanded - center);\n"
	"\n"
	"    float lo = max(0.0, threshold - softness);\n"
	"    float hi = min(1.0, threshold + softness);\n"
	"    hi = max(hi, lo + 0.0001);\n"
	"\n"
	"    float alpha = smoothstep(lo, hi, ring);\n"
	"    alpha = saturate(alpha * strength);\n"
	"\n"
	"    if (debug > 0.5)\n"
	"        return float4(center, center, center, 1.0);\n"
	"\n"
	"    return float4(\n"
	"        lerp(original.rgb, out_color.rgb, alpha),\n"
	"        original.a\n"
	"    );\n"
	"}\n"
	"\n"
	"technique Detect\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSDetect(v_in);\n"
	"    }\n"
	"}\n"
	"\n"
	"technique Dilate\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSDilate(v_in);\n"
	"    }\n"
	"}\n"
	"\n"
	"technique Erode\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSErode(v_in);\n"
	"    }\n"
	"}\n"
	"\n"
	"technique Final\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSFinal(v_in);\n"
	"    }\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_texrender_t *tr_source;
	gs_texrender_t *tr_detect;
	gs_texrender_t *tr_dilate;
	gs_texrender_t *tr_close;

	gs_eparam_t *p_image;
	gs_eparam_t *p_mask;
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
	(void)unused;
	return "Valorant Outline Smooth V10";
}

static float clampf(float x, float lo, float hi)
{
	return fminf(hi, fmaxf(lo, x));
}

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;
	if (!f || !s)
		return;

	vec4_from_rgba(&f->target_color,
		       (uint32_t)obs_data_get_int(s, "color") | 0xFF000000u);
	vec4_from_rgba(&f->out_color,
		       (uint32_t)obs_data_get_int(s, "out_color") | 0xFF000000u);

	f->tolerance = clampf((float)obs_data_get_double(s, "tolerance"), 0.001f, 1.0f);
	f->gap_radius = clampf((float)obs_data_get_double(s, "gap_radius"), 0.0f, 32.0f);
	f->thickness = clampf((float)obs_data_get_double(s, "thickness"), 0.5f, 12.0f);
	f->reconstruction = clampf((float)obs_data_get_double(s, "reconstruction"), 0.0f, 1.0f);
	f->smooth_amount = clampf((float)obs_data_get_double(s, "smooth_amount"), 0.0f, 1.0f);
	f->smooth_radius = clampf((float)obs_data_get_double(s, "smooth_radius"), 0.0f, 5.0f);
	f->threshold = clampf((float)obs_data_get_double(s, "threshold"), 0.0f, 1.0f);
	f->softness = clampf((float)obs_data_get_double(s, "softness"), 0.0f, 0.5f);
	f->strength = clampf((float)obs_data_get_double(s, "strength"), 0.0f, 1.0f);
	f->debug = obs_data_get_bool(s, "debug");
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();

	char *error = NULL;
	f->effect = gs_effect_create(EFFECT_SRC, "valorant_outline_smooth_v10", &error);

	if (!f->effect) {
		blog(LOG_ERROR, "[outline-v10] Shader error: %s",
		     error ? error : "unknown");
	} else {
#define GET_PARAM(n) gs_effect_get_param_by_name(f->effect, n)
		f->p_image = GET_PARAM("image");
		f->p_mask = GET_PARAM("mask_tex");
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

	f->tr_source = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_detect = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_dilate = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_close  = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

	obs_leave_graphics();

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
	if (f->tr_source)
		gs_texrender_destroy(f->tr_source);
	if (f->tr_detect)
		gs_texrender_destroy(f->tr_detect);
	if (f->tr_dilate)
		gs_texrender_destroy(f->tr_dilate);
	if (f->tr_close)
		gs_texrender_destroy(f->tr_close);

	obs_leave_graphics();

	bfree(f);
}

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

static obs_properties_t *of_properties(void *data)
{
	(void)data;

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(p, "color", "Couleur cible du personnage");
	obs_properties_add_float_slider(p, "tolerance", "01 - Detection tolerance", 0.001, 1.0, 0.001);
	obs_properties_add_float_slider(p, "gap_radius", "02 - Silhouette reconstruction radius (px)", 0.0, 32.0, 0.25);
	obs_properties_add_float_slider(p, "reconstruction", "03 - Reconstruction strength", 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, "thickness", "04 - Uniform outline thickness (px)", 0.5, 12.0, 0.1);
	obs_properties_add_float_slider(p, "smooth_amount", "05 - Spatial smooth", 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, "smooth_radius", "06 - Smooth radius (px)", 0.0, 5.0, 0.1);
	obs_properties_add_float_slider(p, "threshold", "07 - Outline threshold", 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, "softness", "08 - Edge softness", 0.0, 0.5, 0.001);
	obs_properties_add_float_slider(p, "strength", "09 - Outline strength", 0.0, 1.0, 0.001);
	obs_properties_add_color(p, "out_color", "Final outline color");
	obs_properties_add_bool(p, "debug", "Show reconstructed silhouette mask");

	return p;
}

static bool parameters_valid(struct outline_filter *f)
{
	return f->p_image && f->p_mask && f->p_texel &&
	       f->p_target && f->p_out && f->p_tolerance &&
	       f->p_gap_radius && f->p_thickness && f->p_reconstruction &&
	       f->p_smooth_amount && f->p_smooth_radius && f->p_threshold &&
	       f->p_softness && f->p_strength && f->p_debug;
}

static bool run_effect_pass(
	struct outline_filter *f,
	gs_texrender_t *dst,
	gs_texture_t *src,
	uint32_t w,
	uint32_t h,
	const char *technique)
{
	gs_texrender_reset(dst);
	if (!gs_texrender_begin(dst, w, h))
		return false;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);

	gs_effect_set_texture(f->p_image, src);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_float(f->p_tolerance, f->tolerance);
	gs_effect_set_float(f->p_gap_radius, f->gap_radius);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	while (gs_effect_loop(f->effect, technique))
		gs_draw_sprite(src, 0, w, h);

	gs_blend_state_pop();
	gs_texrender_end(dst);
	return true;
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;
	struct outline_filter *f = data;
	if (!f)
		return;

	if (!f->effect || !parameters_valid(f) ||
	    !f->tr_source || !f->tr_detect || !f->tr_dilate || !f->tr_close) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	obs_source_t *target = obs_filter_get_target(f->source);
	obs_source_t *parent = obs_filter_get_parent(f->source);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	uint32_t w = obs_source_get_base_width(target);
	uint32_t h = obs_source_get_base_height(target);
	if (!w || !h) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* 1. Capture de la source filtrée dans une texture propre */
	gs_texrender_reset(f->tr_source);
	if (!gs_texrender_begin(f->tr_source, w, h)) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	gs_blend_state_push();
	gs_blend_function_separate(
		GS_BLEND_SRC_ALPHA, GS_BLEND_INV_SRC_ALPHA,
		GS_BLEND_ONE, GS_BLEND_INV_SRC_ALPHA
	);
	obs_source_video_render(target);
	gs_blend_state_pop();
	gs_texrender_end(f->tr_source);

	gs_texture_t *tex_src = gs_texrender_get_texture(f->tr_source);
	if (!tex_src) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* 2. Passes morphologiques */
	if (!run_effect_pass(f, f->tr_detect, tex_src, w, h, "Detect")) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_texture_t *tex_detect = gs_texrender_get_texture(f->tr_detect);
	if (!tex_detect) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	if (!run_effect_pass(f, f->tr_dilate, tex_detect, w, h, "Dilate")) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_texture_t *tex_dilate = gs_texrender_get_texture(f->tr_dilate);
	if (!tex_dilate) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	if (!run_effect_pass(f, f->tr_close, tex_dilate, w, h, "Erode")) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_texture_t *tex_close = gs_texrender_get_texture(f->tr_close);
	if (!tex_close) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* 3. Rendu final avec le pipeline standard de filtre OBS */
	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);

	gs_effect_set_texture(f->p_image, tex_detect);
	gs_effect_set_texture(f->p_mask, tex_close);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_float(f->p_thickness, f->thickness);
	gs_effect_set_float(f->p_reconstruction, f->reconstruction);
	gs_effect_set_float(f->p_smooth_amount, f->smooth_amount);
	gs_effect_set_float(f->p_smooth_radius, f->smooth_radius);
	gs_effect_set_float(f->p_threshold, f->threshold);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Final");
}

static uint32_t of_width(void *data)
{
	struct outline_filter *f = data;
	obs_source_t *target = f ? obs_filter_get_target(f->source) : NULL;
	return target ? obs_source_get_base_width(target) : 0;
}

static uint32_t of_height(void *data)
{
	struct outline_filter *f = data;
	obs_source_t *target = f ? obs_filter_get_target(f->source) : NULL;
	return target ? obs_source_get_base_height(target) : 0;
}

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
	.get_width = of_width,
	.get_height = of_height,
};

bool obs_module_load(void)
{
	obs_register_source(&outline_filter_info);
	blog(LOG_INFO, "[outline-v10] loaded");
	return true;
}
