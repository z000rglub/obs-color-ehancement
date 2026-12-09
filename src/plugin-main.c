
#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <stdint.h>
#include <math.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("OpenAI")

const char *obs_module_name(void)
{
	return "Valorant Outline Smooth";
}

const char *obs_module_description(void)
{
	return "Character contour reconstruction and smoothing";
}

static const char *effect_source =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float trust;\n"
	"uniform float gap;\n"
	"uniform float bridge;\n"
	"uniform float thickness;\n"
	"uniform float smooth_amount;\n"
	"uniform float softness;\n"
	"uniform float strength;\n"
	"uniform float debug_mode;\n"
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
	"float density_mask(float2 uv)\n"
	"{\n"
	"    float d = raw_mask(uv);\n"
	"    float2 dirs[8] = {\n"
	"        float2(1,0), float2(-1,0),\n"
	"        float2(0,1), float2(0,-1),\n"
	"        float2(0.7071,0.7071),\n"
	"        float2(-0.7071,0.7071),\n"
	"        float2(0.7071,-0.7071),\n"
	"        float2(-0.7071,-0.7071)\n"
	"    };\n"
	"    [unroll]\n"
	"    for (int k=0; k<8; k++) {\n"
	"        d += raw_mask(uv + dirs[k] * texel * 2.0);\n"
	"        d += raw_mask(uv + dirs[k] * texel * 4.0);\n"
	"    }\n"
	"    return d / 17.0;\n"
	"}\n"
	"\n"
	"float reliable_mask(float2 uv)\n"
	"{\n"
	"    float m = raw_mask(uv);\n"
	"    float density = density_mask(uv);\n"
	"    float rejection = smoothstep(0.25 - trust * 0.12,\n"
	"                                 0.48 - trust * 0.15,\n"
	"                                 density);\n"
	"    return m * (1.0 - rejection);\n"
	"}\n"
	"\n"
	"float bridge_mask(float2 uv)\n"
	"{\n"
	"    float original = reliable_mask(uv);\n"
	"    float best = 0.0;\n"
	"    float2 dirs[8] = {\n"
	"        float2(1,0), float2(-1,0),\n"
	"        float2(0,1), float2(0,-1),\n"
	"        float2(0.7071,0.7071),\n"
	"        float2(-0.7071,0.7071),\n"
	"        float2(0.7071,-0.7071),\n"
	"        float2(-0.7071,-0.7071)\n"
	"    };\n"
	"    [unroll]\n"
	"    for (int k=0; k<8; k++) {\n"
	"        float a = 0.0;\n"
	"        float b = 0.0;\n"
	"        [unroll]\n"
	"        for (int i=1; i<=4; i++) {\n"
	"            float distance_px = gap * ((float)i / 4.0);\n"
	"            float2 offset = dirs[k] * texel * distance_px;\n"
	"            a = max(a, reliable_mask(uv + offset));\n"
	"            b = max(b, reliable_mask(uv - offset));\n"
	"        }\n"
	"        best = max(best, min(a,b));\n"
	"    }\n"
	"    return max(original, best * bridge);\n"
	"}\n"
	"\n"
	"float reconstructed_mask(float2 uv)\n"
	"{\n"
	"    float center = bridge_mask(uv);\n"
	"    float2 dirs[8] = {\n"
	"        float2(1,0), float2(-1,0),\n"
	"        float2(0,1), float2(0,-1),\n"
	"        float2(0.7071,0.7071),\n"
	"        float2(-0.7071,0.7071),\n"
	"        float2(0.7071,-0.7071),\n"
	"        float2(-0.7071,-0.7071)\n"
	"    };\n"
	"    float expanded = center;\n"
	"    [unroll]\n"
	"    for (int k=0; k<8; k++) {\n"
	"        float2 offset = dirs[k] * texel * thickness;\n"
	"        expanded = max(expanded, bridge_mask(uv + offset));\n"
	"    }\n"
	"    return lerp(center, expanded, smooth_amount);\n"
	"}\n"
	"\n"
	"float4 PSDraw(VertData v) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v.uv);\n"
	"    float mask = reconstructed_mask(v.uv);\n"
	"    float alpha = smoothstep(0.35 - softness,\n"
	"                             0.65 + softness, mask);\n"
	"    if (debug_mode > 0.5)\n"
	"        return float4(alpha, alpha, alpha, original.a);\n"
	"    float3 result = lerp(original.rgb, out_color.rgb,\n"
	"                         saturate(alpha * strength));\n"
	"    return float4(result, original.a);\n"
	"}\n"
	"\n"
	"technique Draw\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v);\n"
	"        pixel_shader = PSDraw(v);\n"
	"    }\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tolerance;
	gs_eparam_t *p_trust;
	gs_eparam_t *p_gap;
	gs_eparam_t *p_bridge;
	gs_eparam_t *p_thickness;
	gs_eparam_t *p_smooth;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float trust;
	float gap;
	float bridge;
	float thickness;
	float smooth_amount;
	float softness;
	float strength;
	bool debug;
};

static const char *filter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Valorant Outline Smooth V14";
}

static float clampf(float v, float lo, float hi)
{
	return fminf(fmaxf(v, lo), hi);
}

static void filter_update(void *data, obs_data_t *settings)
{
	struct outline_filter *f = data;

	vec4_from_rgba(&f->target_color,
		(uint32_t)obs_data_get_int(settings, "color") |
		0xFF000000u);

	vec4_from_rgba(&f->out_color,
		(uint32_t)obs_data_get_int(settings, "out_color") |
		0xFF000000u);

	f->tolerance = clampf(
		(float)obs_data_get_double(settings, "tolerance"),
		0.02f, 1.0f);

	f->trust = clampf(
		(float)obs_data_get_double(settings, "trust"),
		0.0f, 1.0f);

	f->gap = clampf(
		(float)obs_data_get_double(settings, "gap"),
		0.0f, 32.0f);

	f->bridge = clampf(
		(float)obs_data_get_double(settings, "bridge"),
		0.0f, 1.0f);

	f->thickness = clampf(
		(float)obs_data_get_double(settings, "thickness"),
		0.0f, 8.0f);

	f->smooth_amount = clampf(
		(float)obs_data_get_double(settings, "smooth_amount"),
		0.0f, 1.0f);

	f->softness = clampf(
		(float)obs_data_get_double(settings, "softness"),
		0.001f, 0.5f);

	f->strength = clampf(
		(float)obs_data_get_double(settings, "strength"),
		0.0f, 1.0f);

	f->debug = obs_data_get_bool(settings, "debug");
}

static void *filter_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();

	char *error = NULL;
	f->effect = gs_effect_create(
		effect_source, "valorant_outline_v14", &error);

	if (f->effect) {
#define GET_PARAM(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_texel = GET_PARAM("texel");
		f->p_target = GET_PARAM("target_color");
		f->p_out = GET_PARAM("out_color");
		f->p_tolerance = GET_PARAM("tolerance");
		f->p_trust = GET_PARAM("trust");
		f->p_gap = GET_PARAM("gap");
		f->p_bridge = GET_PARAM("bridge");
		f->p_thickness = GET_PARAM("thickness");
		f->p_smooth = GET_PARAM("smooth_amount");
		f->p_softness = GET_PARAM("softness");
		f->p_strength = GET_PARAM("strength");
		f->p_debug = GET_PARAM("debug_mode");
#undef GET_PARAM
	} else {
		blog(LOG_ERROR, "[outline-v14] Shader creation failed: %s",
		     error ? error : "unknown error");
	}

	bfree(error);
	obs_leave_graphics();

	filter_update(f, settings);

	return f;
}

static void filter_destroy(void *data)
{
	struct outline_filter *f = data;

	obs_enter_graphics();
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f);
}

static void filter_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "color", 0xFFFF3CC8);
	obs_data_set_default_int(settings, "out_color", 0xFFFF3CC8);

	obs_data_set_default_double(settings, "tolerance", 0.30);
	obs_data_set_default_double(settings, "trust", 0.55);
	obs_data_set_default_double(settings, "gap", 8.0);
	obs_data_set_default_double(settings, "bridge", 0.80);
	obs_data_set_default_double(settings, "thickness", 1.0);
	obs_data_set_default_double(settings, "smooth_amount", 0.35);
	obs_data_set_default_double(settings, "softness", 0.08);
	obs_data_set_default_double(settings, "strength", 1.0);

	obs_data_set_default_bool(settings, "debug", false);
}

static obs_properties_t *filter_properties(void *data)
{
	UNUSED_PARAMETER(data);

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(
		p, "color", "Couleur rose détectée");

	obs_properties_add_float_slider(
		p, "tolerance", "Tolérance de détection",
		0.02, 1.0, 0.005);

	obs_properties_add_float_slider(
		p, "trust", "Confiance / rejet des zones pleines",
		0.0, 1.0, 0.01);

	obs_properties_add_float_slider(
		p, "gap", "Distance maximale de liaison (pixels)",
		0.0, 32.0, 0.25);

	obs_properties_add_float_slider(
		p, "bridge", "Force de reconstruction",
		0.0, 1.0, 0.01);

	obs_properties_add_color(
		p, "out_color", "Couleur de l'outline");

	obs_properties_add_float_slider(
		p, "thickness", "Épaisseur",
		0.0, 8.0, 0.05);

	obs_properties_add_float_slider(
		p, "smooth_amount", "Régularité du contour",
		0.0, 1.0, 0.01);

	obs_properties_add_float_slider(
		p, "softness", "Douceur des bords",
		0.001, 0.5, 0.005);

	obs_properties_add_float_slider(
		p, "strength", "Intensité",
		0.0, 1.0, 0.01);

	obs_properties_add_bool(
		p, "debug", "Afficher le masque en noir et blanc");

	return p;
}

static bool parameters_valid(struct outline_filter *f)
{
	return f->p_texel &&
	       f->p_target &&
	       f->p_out &&
	       f->p_tolerance &&
	       f->p_trust &&
	       f->p_gap &&
	       f->p_bridge &&
	       f->p_thickness &&
	       f->p_smooth &&
	       f->p_softness &&
	       f->p_strength &&
	       f->p_debug;
}

static void filter_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);

	struct outline_filter *f = data;

	if (!f->effect || !parameters_valid(f)) {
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

	if (!obs_source_process_filter_begin(
		    f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel,
		 1.0f / (float)width,
		 1.0f / (float)height);

	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);

	gs_effect_set_float(f->p_tolerance, f->tolerance);
	gs_effect_set_float(f->p_trust, f->trust);
	gs_effect_set_float(f->p_gap, f->gap);
	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_thickness, f->thickness);
	gs_effect_set_float(f->p_smooth, f->smooth_amount);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	obs_source_process_filter_end(
		f->source, f->effect, 0, 0);
}

static struct obs_source_info filter_info = {
	.id = "valorant_outline_smooth",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = filter_name,
	.create = filter_create,
	.destroy = filter_destroy,
	.update = filter_update,
	.get_defaults = filter_defaults,
	.get_properties = filter_properties,
	.video_render = filter_render,
};

bool obs_module_load(void)
{
	obs_register_source(&filter_info);
	blog(LOG_INFO, "[outline-v14] Loaded");
	return true;
}
