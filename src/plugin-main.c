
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
	return "Continuous character outline reconstruction";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float thickness;\n"
	"uniform float gap_distance;\n"
	"uniform float continuity;\n"
	"uniform float uniformity;\n"
	"uniform float density_reject;\n"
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
	"VertData VSDefault(VertData v_in)\n"
	"{\n"
	"    VertData o;\n"
	"    o.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
	"    o.uv = v_in.uv;\n"
	"    return o;\n"
	"}\n"
	"\n"
	"float mask_at(float2 uv)\n"
	"{\n"
	"    float3 c = image.Sample(textureSampler, uv).rgb;\n"
	"    float d = distance(c, target_color.rgb);\n"
	"    return 1.0 - smoothstep(tolerance * 0.45, tolerance, d);\n"
	"}\n"
	"\n"
	"float4 PSOutline(VertData v_in) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v_in.uv);\n"
	"    float center = mask_at(v_in.uv);\n"
	"\n"
	"    float maximum = center;\n"
	"    float average = center;\n"
	"    float count = 1.0;\n"
	"\n"
	"    for (int k = 0; k < 16; k++) {\n"
	"        float angle = (float)k * 0.39269908;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"\n"
	"        float2 p1 = v_in.uv + dir * texel * thickness * 0.5;\n"
	"        float2 p2 = v_in.uv + dir * texel * thickness;\n"
	"        float2 p3 = v_in.uv + dir * texel * thickness * 1.5;\n"
	"\n"
	"        float a = mask_at(p1);\n"
	"        float b = mask_at(p2);\n"
	"        float c = mask_at(p3);\n"
	"\n"
	"        maximum = max(maximum, max(a, max(b, c)));\n"
	"        average += a + b + c;\n"
	"        count += 3.0;\n"
	"    }\n"
	"\n"
	"    average /= count;\n"
	"\n"
	"    float reconstructed = lerp(\n"
	"        maximum,\n"
	"        max(maximum * 0.35, average * 2.5),\n"
	"        uniformity\n"
	"    );\n"
	"\n"
	"    float bridge_mask = 0.0;\n"
	"\n"
	"    if (gap_distance > 0.01) {\n"
	"        for (int k = 0; k < 16; k++) {\n"
	"            float angle = (float)k * 0.39269908;\n"
	"            float2 dir = float2(cos(angle), sin(angle));\n"
	"            float2 offset = dir * texel * gap_distance;\n"
	"\n"
	"            float a = max(\n"
	"                mask_at(v_in.uv + offset * 0.5),\n"
	"                mask_at(v_in.uv + offset)\n"
	"            );\n"
	"\n"
	"            float b = max(\n"
	"                mask_at(v_in.uv - offset * 0.5),\n"
	"                mask_at(v_in.uv - offset)\n"
	"            );\n"
	"\n"
	"            bridge_mask = max(bridge_mask, min(a, b));\n"
	"        }\n"
	"    }\n"
	"\n"
	"    reconstructed = max(\n"
	"        reconstructed,\n"
	"        bridge_mask * continuity\n"
	"    );\n"
	"\n"
	"    float density = 0.0;\n"
	"\n"
	"    for (int k = 0; k < 8; k++) {\n"
	"        float angle = (float)k * 0.78539816;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        density += mask_at(\n"
	"            v_in.uv + dir * texel * max(thickness, 1.0)\n"
	"        );\n"
	"    }\n"
	"\n"
	"    density *= 0.125;\n"
	"\n"
	"    float rejection = smoothstep(0.30, 0.80, density);\n"
	"    reconstructed *= 1.0 - rejection * density_reject;\n"
	"\n"
	"    float low = max(0.0, threshold - softness);\n"
	"    float high = min(1.0, threshold + softness);\n"
	"    high = max(high, low + 0.0001);\n"
	"\n"
	"    float alpha = smoothstep(low, high, reconstructed);\n"
	"    alpha = saturate(alpha * strength);\n"
	"\n"
	"    if (debug > 0.5)\n"
	"        return float4(alpha, alpha, alpha, 1.0);\n"
	"\n"
	"    return float4(\n"
	"        lerp(original.rgb, out_color.rgb, alpha),\n"
	"        1.0\n"
	"    );\n"
	"}\n"
	"\n"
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

	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tolerance;
	gs_eparam_t *p_thickness;
	gs_eparam_t *p_gap_distance;
	gs_eparam_t *p_continuity;
	gs_eparam_t *p_uniformity;
	gs_eparam_t *p_density_reject;
	gs_eparam_t *p_threshold;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float thickness;
	float gap_distance;
	float continuity;
	float uniformity;
	float density_reject;
	float threshold;
	float softness;
	float strength;

	bool debug;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

static float clampf(float v, float lo, float hi)
{
	return fminf(hi, fmaxf(lo, v));
}

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;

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

	f->thickness = clampf(
		(float)obs_data_get_double(s, "thickness"),
		0.5f, 15.0f
	);

	f->gap_distance = clampf(
		(float)obs_data_get_double(s, "gap_distance"),
		0.0f, 40.0f
	);

	f->continuity = clampf(
		(float)obs_data_get_double(s, "continuity"),
		0.0f, 1.0f
	);

	f->uniformity = clampf(
		(float)obs_data_get_double(s, "uniformity"),
		0.0f, 1.0f
	);

	f->density_reject = clampf(
		(float)obs_data_get_double(s, "density_reject"),
		0.0f, 1.0f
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
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();

	char *error = NULL;
	f->effect = gs_effect_create(
		EFFECT_SRC,
		"valorant_outline_smooth",
		&error
	);

	if (!f->effect) {
		blog(LOG_ERROR, "[outline-smooth] Shader error: %s",
		     error ? error : "unknown");
	} else {
#define P(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_texel = P("texel");
		f->p_target = P("target_color");
		f->p_out = P("out_color");
		f->p_tolerance = P("tolerance");
		f->p_thickness = P("thickness");
		f->p_gap_distance = P("gap_distance");
		f->p_continuity = P("continuity");
		f->p_uniformity = P("uniformity");
		f->p_density_reject = P("density_reject");
		f->p_threshold = P("threshold");
		f->p_softness = P("softness");
		f->p_strength = P("strength");
		f->p_debug = P("debug");
#undef P
	}

	bfree(error);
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

	obs_leave_graphics();

	bfree(f);
}

static void of_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "color", 0xFFC83CFF);
	obs_data_set_default_int(s, "out_color", 0xFFC83CFF);

	obs_data_set_default_double(s, "tolerance", 0.18);
	obs_data_set_default_double(s, "thickness", 2.5);
	obs_data_set_default_double(s, "gap_distance", 8.0);
	obs_data_set_default_double(s, "continuity", 0.75);
	obs_data_set_default_double(s, "uniformity", 0.45);
	obs_data_set_default_double(s, "density_reject", 0.10);
	obs_data_set_default_double(s, "threshold", 0.20);
	obs_data_set_default_double(s, "softness", 0.08);
	obs_data_set_default_double(s, "strength", 1.0);

	obs_data_set_default_bool(s, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(
		p, "color",
		"Couleur cible du contour dans le jeu"
	);

	obs_properties_add_float_slider(
		p, "tolerance",
		"01 - Tolérance de couleur",
		0.001, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "thickness",
		"02 - Épaisseur du contour",
		0.5, 15.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "gap_distance",
		"03 - Distance de fermeture des interruptions",
		0.0, 40.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "continuity",
		"04 - Force de continuité",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "uniformity",
		"05 - Régularité du tracé",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "density_reject",
		"06 - Rejet des zones trop remplies",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "threshold",
		"07 - Seuil de visibilité",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "softness",
		"08 - Douceur des bords",
		0.0, 0.5, 0.001
	);

	obs_properties_add_float_slider(
		p, "strength",
		"09 - Intensité",
		0.0, 1.0, 0.001
	);

	obs_properties_add_color(
		p, "out_color",
		"Couleur finale du contour"
	);

	obs_properties_add_bool(
		p, "debug",
		"Afficher le masque de détection"
	);

	return p;
}

static bool parameters_valid(struct outline_filter *f)
{
	return f->p_texel &&
	       f->p_target &&
	       f->p_out &&
	       f->p_tolerance &&
	       f->p_thickness &&
	       f->p_gap_distance &&
	       f->p_continuity &&
	       f->p_uniformity &&
	       f->p_density_reject &&
	       f->p_threshold &&
	       f->p_softness &&
	       f->p_strength &&
	       f->p_debug;
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;

	struct outline_filter *f = data;

	if (!f)
		return;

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
		f->source,
		GS_RGBA,
		OBS_NO_DIRECT_RENDERING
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
	gs_effect_set_float(f->p_thickness, f->thickness);
	gs_effect_set_float(f->p_gap_distance, f->gap_distance);
	gs_effect_set_float(f->p_continuity, f->continuity);
	gs_effect_set_float(f->p_uniformity, f->uniformity);
	gs_effect_set_float(f->p_density_reject, f->density_reject);
	gs_effect_set_float(f->p_threshold, f->threshold);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	obs_source_process_filter_tech_end(
		f->source,
		f->effect,
		width,
		height,
		"Draw"
	);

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
	blog(LOG_INFO, "[outline-smooth] v8 loaded");
	return true;
}
