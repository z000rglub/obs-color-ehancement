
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
	return "Valorant Outline Smooth";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float near_radius;\n"
	"uniform float far_radius;\n"
	"uniform float bridge;\n"
	"uniform float soft;\n"
	"uniform float strength;\n"
	"uniform float debug;\n"

	"sampler_state textureSampler {\n"
	"    Filter = Linear;\n"
	"    AddressU = Clamp;\n"
	"    AddressV = Clamp;\n"
	"};\n"

	"struct VertData {\n"
	"    float4 pos : POSITION;\n"
	"    float2 uv : TEXCOORD0;\n"
	"};\n"

	"VertData VSDefault(VertData v_in)\n"
	"{\n"
	"    VertData o;\n"
	"    o.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
	"    o.uv = v_in.uv;\n"
	"    return o;\n"
	"}\n"

	"float match_color(float2 uv)\n"
	"{\n"
	"    float3 c = image.Sample(textureSampler, uv).rgb;\n"
	"    float d = distance(c, target_color.rgb);\n"
	"    return 1.0 - smoothstep(tolerance * 0.6, tolerance, d);\n"
	"}\n"

	"float4 PSOutline(VertData v_in) : TARGET\n"
	"{\n"
	"    float2 uv = v_in.uv;\n"
	"    float4 original = image.Sample(textureSampler, uv);\n"
	"    float center = match_color(uv);\n"

	"    float near_max = 0.0;\n"
	"    float near_min = 1.0;\n"
	"    float far_max = 0.0;\n"

	"    float2 directions[8] = {\n"
	"        float2(1.0, 0.0),\n"
	"        float2(-1.0, 0.0),\n"
	"        float2(0.0, 1.0),\n"
	"        float2(0.0, -1.0),\n"
	"        float2(0.7071, 0.7071),\n"
	"        float2(-0.7071, 0.7071),\n"
	"        float2(0.7071, -0.7071),\n"
	"        float2(-0.7071, -0.7071)\n"
	"    };\n"

	"    for (int i = 0; i < 8; i++) {\n"
	"        float2 offset = directions[i] * texel;\n"

	"        float n = match_color(uv + offset * near_radius);\n"
	"        float f = match_color(uv + offset * far_radius);\n"

	"        near_max = max(near_max, n);\n"
	"        near_min = min(near_min, n);\n"
	"        far_max = max(far_max, f);\n"
	"    }\n"

	"    float outer_edge = saturate(near_max - center);\n"
	"    float inner_edge = saturate(center - near_min);\n"
	"    float extended_edge = saturate(far_max * bridge * (1.0 - center));\n"

	"    float edge = max(outer_edge, inner_edge);\n"
	"    edge = max(edge, extended_edge);\n"

	"    float alpha = smoothstep(0.0, max(soft, 0.001), edge);\n"
	"    alpha = saturate(alpha * strength);\n"

	"    if (debug > 0.5)\n"
	"        return float4(edge, edge, edge, 1.0);\n"

	"    float3 result = lerp(original.rgb, out_color.rgb, alpha);\n"
	"    return float4(result, original.a);\n"
	"}\n"

	"technique Draw\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSOutline(v_in);\n"
	"    }\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_image;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tol;
	gs_eparam_t *p_near;
	gs_eparam_t *p_far;
	gs_eparam_t *p_bridge;
	gs_eparam_t *p_soft;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float trust;
	float gap;
	float bridge;
	float thickness;
	float smooth_r;
	float soft;
	float strength;

	bool debug;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

static bool check_params(struct outline_filter *f)
{
	if (!f->p_image || !f->p_texel ||
	    !f->p_target || !f->p_out ||
	    !f->p_tol || !f->p_near ||
	    !f->p_far || !f->p_bridge ||
	    !f->p_soft || !f->p_strength ||
	    !f->p_debug) {
		blog(LOG_ERROR, "[outline-smooth] Missing shader parameter");
		return false;
	}

	return true;
}

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;

	uint32_t color = (uint32_t)obs_data_get_int(s, "color");
	uint32_t out_color = (uint32_t)obs_data_get_int(s, "out_color");

	vec4_from_rgba(&f->target_color, color | 0xFF000000u);
	vec4_from_rgba(&f->out_color, out_color | 0xFF000000u);

	f->tolerance = (float)obs_data_get_double(s, "tolerance");
	f->trust = (float)obs_data_get_double(s, "trust");
	f->gap = (float)obs_data_get_double(s, "gap");
	f->bridge = (float)obs_data_get_double(s, "bridge");
	f->thickness = (float)obs_data_get_double(s, "thickness");
	f->smooth_r = (float)obs_data_get_double(s, "smooth_r");
	f->soft = (float)obs_data_get_double(s, "soft");
	f->strength = (float)obs_data_get_double(s, "strength");

	f->debug = obs_data_get_bool(s, "debug");

	f->tolerance = fmaxf(0.001f, fminf(f->tolerance, 1.0f));
	f->trust = fmaxf(0.0f, fminf(f->trust, 1.0f));
	f->gap = fmaxf(2.0f, fminf(f->gap, 24.0f));
	f->bridge = fmaxf(0.0f, fminf(f->bridge, 1.0f));
	f->thickness = fmaxf(0.0f, fminf(f->thickness, 1.0f));
	f->smooth_r = fmaxf(0.5f, fminf(f->smooth_r, 2.0f));
	f->soft = fmaxf(0.001f, fminf(f->soft, 0.4f));
	f->strength = fmaxf(0.0f, fminf(f->strength, 1.0f));
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));

	f->source = source;

	obs_enter_graphics();

	char *err = NULL;

	f->effect = gs_effect_create(
		EFFECT_SRC,
		"valorant_outline_smooth",
		&err);

	if (!f->effect) {
		blog(LOG_ERROR, "[outline-smooth] Shader error: %s",
		     err ? err : "unknown");
	} else {
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
		f->p_target = gs_effect_get_param_by_name(f->effect, "target_color");
		f->p_out = gs_effect_get_param_by_name(f->effect, "out_color");
		f->p_tol = gs_effect_get_param_by_name(f->effect, "tolerance");
		f->p_near = gs_effect_get_param_by_name(f->effect, "near_radius");
		f->p_far = gs_effect_get_param_by_name(f->effect, "far_radius");
		f->p_bridge = gs_effect_get_param_by_name(f->effect, "bridge");
		f->p_soft = gs_effect_get_param_by_name(f->effect, "soft");
		f->p_strength = gs_effect_get_param_by_name(f->effect, "strength");
		f->p_debug = gs_effect_get_param_by_name(f->effect, "debug");

		if (!check_params(f)) {
			gs_effect_destroy(f->effect);
			f->effect = NULL;
		}
	}

	bfree(err);

	obs_leave_graphics();

	if (!f->effect) {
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

static void of_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "color", 0xC83CFF);
	obs_data_set_default_int(s, "out_color", 0xC83CFF);

	obs_data_set_default_double(s, "tolerance", 0.40);
	obs_data_set_default_double(s, "trust", 0.60);

	obs_data_set_default_double(s, "gap", 10.0);
	obs_data_set_default_double(s, "bridge", 1.0);

	obs_data_set_default_double(s, "thickness", 0.35);
	obs_data_set_default_double(s, "smooth_r", 1.0);

	obs_data_set_default_double(s, "soft", 0.12);
	obs_data_set_default_double(s, "strength", 1.0);

	obs_data_set_default_bool(s, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(
		p, "color",
		"Couleur du contour dans le jeu");

	obs_properties_add_float_slider(
		p, "tolerance",
		"Tolerance de detection",
		0.05, 1.0, 0.01);

	obs_properties_add_float_slider(
		p, "trust",
		"Confiance",
		0.0, 1.0, 0.01);

	obs_properties_add_float_slider(
		p, "gap",
		"Distance de liaison (px)",
		2.0, 24.0, 1.0);

	obs_properties_add_float_slider(
		p, "bridge",
		"Force de liaison",
		0.0, 1.0, 0.01);

	obs_properties_add_color(
		p, "out_color",
		"Couleur du contour affiche");

	obs_properties_add_float_slider(
		p, "thickness",
		"Epaisseur",
		0.0, 1.0, 0.01);

	obs_properties_add_float_slider(
		p, "smooth_r",
		"Lissage",
		0.5, 2.0, 0.05);

	obs_properties_add_float_slider(
		p, "soft",
		"Douceur des bords",
		0.02, 0.4, 0.01);

	obs_properties_add_float_slider(
		p, "strength",
		"Force globale",
		0.0, 1.0, 0.01);

	obs_properties_add_bool(
		p, "debug",
		"Afficher le masque");

	return p;
}

static void of_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);

	struct outline_filter *f = data;

	if (!f || !f->effect) {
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
		    f->source,
		    GS_RGBA,
		    OBS_NO_DIRECT_RENDERING)) {
		return;
	}

	struct vec2 texel;

	vec2_set(
		&texel,
		1.0f / (float)width,
		1.0f / (float)height);

	float effective_tolerance =
		f->tolerance * (1.0f - 0.35f * f->trust);

	float near_radius =
		(0.5f + f->thickness * 2.5f) * f->smooth_r;

	float far_radius =
		fmaxf(near_radius, f->gap * 0.25f * f->smooth_r);

	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);

	gs_effect_set_float(f->p_tol, effective_tolerance);
	gs_effect_set_float(f->p_near, near_radius);
	gs_effect_set_float(f->p_far, far_radius);
	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	gs_blend_state_push();

	gs_blend_function(
		GS_BLEND_ONE,
		GS_BLEND_INVSRCALPHA);

	obs_source_process_filter_tech_end(
		f->source,
		f->effect,
		0,
		0,
		"Draw");

	gs_blend_state_pop();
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
};

bool obs_module_load(void)
{
	obs_register_source(&outline_filter_info);

	blog(LOG_INFO, "[outline-smooth] v6 loaded");

	return true;
}
