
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
	return "Reconstructed and uniform character outline";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float thickness;\n"
	"uniform float gap;\n"
	"uniform float continuity;\n"
	"uniform float smooth_amount;\n"
	"uniform float smooth_radius;\n"
	"uniform float uniformity;\n"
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
	"    return 1.0 - smoothstep(tolerance * 0.45, tolerance, d);\n"
	"}\n"
	"\n"
	"float closed_mask(float2 uv)\n"
	"{\n"
	"    float center = raw_mask(uv);\n"
	"    float bridge_value = 0.0;\n"
	"\n"
	"    if (gap > 0.01 && continuity > 0.001) {\n"
	"        for (int i = 0; i < 8; i++) {\n"
	"            float angle = (float)i * 0.78539816;\n"
	"            float2 dir = float2(cos(angle), sin(angle));\n"
	"            float2 offset = dir * texel * gap;\n"
	"\n"
	"            float a = raw_mask(uv + offset * 0.5);\n"
	"            float b = raw_mask(uv - offset * 0.5);\n"
	"            float c = raw_mask(uv + offset);\n"
	"            float d = raw_mask(uv - offset);\n"
	"\n"
	"            float pair_near = min(a, b);\n"
	"            float pair_far = min(c, d);\n"
	"\n"
	"            bridge_value = max(\n"
	"                bridge_value,\n"
	"                max(pair_near, pair_far * 0.75)\n"
	"            );\n"
	"        }\n"
	"    }\n"
	"\n"
	"    return max(center, bridge_value * continuity);\n"
	"}\n"
	"\n"
	"float shape_mask(float2 uv)\n"
	"{\n"
	"    float center = closed_mask(uv);\n"
	"\n"
	"    if (smooth_amount <= 0.001 || smooth_radius <= 0.001)\n"
	"        return center;\n"
	"\n"
	"    float average = 0.0;\n"
	"\n"
	"    for (int i = 0; i < 8; i++) {\n"
	"        float angle = (float)i * 0.78539816;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"        average += closed_mask(\n"
	"            uv + dir * texel * smooth_radius\n"
	"        );\n"
	"    }\n"
	"\n"
	"    average *= 0.125;\n"
	"\n"
	"    float filtered = lerp(center, average, smooth_amount);\n"
	"\n"
	"    return max(filtered, center * (1.0 - smooth_amount * 0.15));\n"
	"}\n"
	"\n"
	"float4 PSOutline(VertData v) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v.uv);\n"
	"    float center = shape_mask(v.uv);\n"
	"\n"
	"    float expanded = center;\n"
	"    float average = center;\n"
	"\n"
	"    for (int i = 0; i < 16; i++) {\n"
	"        float angle = (float)i * 0.39269908;\n"
	"        float2 dir = float2(cos(angle), sin(angle));\n"
	"\n"
	"        float2 offset = dir * texel * thickness;\n"
	"\n"
	"        float a = shape_mask(v.uv + offset * 0.75);\n"
	"        float b = shape_mask(v.uv + offset);\n"
	"        float c = shape_mask(v.uv + offset * 1.25);\n"
	"\n"
	"        float local_max = max(a, max(b, c));\n"
	"        expanded = max(expanded, local_max);\n"
	"        average += local_max;\n"
	"    }\n"
	"\n"
	"    average /= 17.0;\n"
	"\n"
	"    float regularized = lerp(\n"
	"        expanded,\n"
	"        max(expanded * 0.65, average * 1.5),\n"
	"        uniformity\n"
	"    );\n"
	"\n"
	"    float ring = saturate(regularized - center);\n"
	"\n"
	"    float low = max(0.0, threshold - softness);\n"
	"    float high = min(1.0, threshold + softness);\n"
	"    high = max(high, low + 0.0001);\n"
	"\n"
	"    float alpha = smoothstep(low, high, ring);\n"
	"    alpha = saturate(alpha * strength);\n"
	"\n"
	"    if (debug > 0.5)\n"
	"        return float4(center, center, center, 1.0);\n"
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
	"        vertex_shader = VSDefault(v);\n"
	"        pixel_shader = PSOutline(v);\n"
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
	gs_eparam_t *p_gap;
	gs_eparam_t *p_continuity;
	gs_eparam_t *p_smooth_amount;
	gs_eparam_t *p_smooth_radius;
	gs_eparam_t *p_uniformity;
	gs_eparam_t *p_threshold;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float thickness;
	float gap;
	float continuity;
	float smooth_amount;
	float smooth_radius;
	float uniformity;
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

static float clampf(float value, float min, float max)
{
	return fminf(max, fmaxf(min, value));
}

static void of_update(void *data, obs_data_t *settings)
{
	struct outline_filter *f = data;

	vec4_from_rgba(
		&f->target_color,
		(uint32_t)obs_data_get_int(settings, "color") | 0xFF000000u
	);

	vec4_from_rgba(
		&f->out_color,
		(uint32_t)obs_data_get_int(settings, "out_color") | 0xFF000000u
	);

	f->tolerance = clampf(
		(float)obs_data_get_double(settings, "tolerance"),
		0.001f, 1.0f
	);

	f->thickness = clampf(
		(float)obs_data_get_double(settings, "thickness"),
		0.5f, 20.0f
	);

	f->gap = clampf(
		(float)obs_data_get_double(settings, "gap"),
		0.0f, 40.0f
	);

	f->continuity = clampf(
		(float)obs_data_get_double(settings, "continuity"),
		0.0f, 1.0f
	);

	f->smooth_amount = clampf(
		(float)obs_data_get_double(settings, "smooth_amount"),
		0.0f, 1.0f
	);

	f->smooth_radius = clampf(
		(float)obs_data_get_double(settings, "smooth_radius"),
		0.0f, 8.0f
	);

	f->uniformity = clampf(
		(float)obs_data_get_double(settings, "uniformity"),
		0.0f, 1.0f
	);

	f->threshold = clampf(
		(float)obs_data_get_double(settings, "threshold"),
		0.0f, 1.0f
	);

	f->softness = clampf(
		(float)obs_data_get_double(settings, "softness"),
		0.0f, 0.5f
	);

	f->strength = clampf(
		(float)obs_data_get_double(settings, "strength"),
		0.0f, 1.0f
	);

	f->debug = obs_data_get_bool(settings, "debug");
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
#define GET_PARAM(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_texel = GET_PARAM("texel");
		f->p_target = GET_PARAM("target_color");
		f->p_out = GET_PARAM("out_color");
		f->p_tolerance = GET_PARAM("tolerance");
		f->p_thickness = GET_PARAM("thickness");
		f->p_gap = GET_PARAM("gap");
		f->p_continuity = GET_PARAM("continuity");
		f->p_smooth_amount = GET_PARAM("smooth_amount");
		f->p_smooth_radius = GET_PARAM("smooth_radius");
		f->p_uniformity = GET_PARAM("uniformity");
		f->p_threshold = GET_PARAM("threshold");
		f->p_softness = GET_PARAM("softness");
		f->p_strength = GET_PARAM("strength");
		f->p_debug = GET_PARAM("debug");
#undef GET_PARAM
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

static void of_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "color", 0xFFC83CFF);
	obs_data_set_default_int(settings, "out_color", 0xFFC83CFF);

	obs_data_set_default_double(settings, "tolerance", 0.18);
	obs_data_set_default_double(settings, "thickness", 3.0);
	obs_data_set_default_double(settings, "gap", 6.0);
	obs_data_set_default_double(settings, "continuity", 0.80);
	obs_data_set_default_double(settings, "smooth_amount", 0.45);
	obs_data_set_default_double(settings, "smooth_radius", 2.0);
	obs_data_set_default_double(settings, "uniformity", 0.65);
	obs_data_set_default_double(settings, "threshold", 0.10);
	obs_data_set_default_double(settings, "softness", 0.06);
	obs_data_set_default_double(settings, "strength", 1.0);

	obs_data_set_default_bool(settings, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;

	obs_properties_t *p = obs_properties_create();

	obs_properties_add_color(
		p, "color",
		"Couleur cible"
	);

	obs_properties_add_float_slider(
		p, "tolerance",
		"01 - Detection tolerance",
		0.001, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "gap",
		"02 - Gap closing distance (pixels)",
		0.0, 40.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "continuity",
		"03 - Silhouette reconstruction",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "thickness",
		"04 - Outline thickness (pixels)",
		0.5, 20.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "uniformity",
		"05 - Outline uniformity",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "smooth_amount",
		"06 - Smooth amount",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "smooth_radius",
		"07 - Smooth radius (pixels)",
		0.0, 8.0, 0.1
	);

	obs_properties_add_float_slider(
		p, "threshold",
		"08 - Detection threshold",
		0.0, 1.0, 0.001
	);

	obs_properties_add_float_slider(
		p, "softness",
		"09 - Edge softness",
		0.0, 0.5, 0.001
	);

	obs_properties_add_float_slider(
		p, "strength",
		"10 - Outline strength",
		0.0, 1.0, 0.001
	);

	obs_properties_add_color(
		p, "out_color",
		"Outline color"
	);

	obs_properties_add_bool(
		p, "debug",
		"Show reconstructed mask"
	);

	return p;
}

static bool of_parameters_valid(struct outline_filter *f)
{
	return f->p_texel &&
	       f->p_target &&
	       f->p_out &&
	       f->p_tolerance &&
	       f->p_thickness &&
	       f->p_gap &&
	       f->p_continuity &&
	       f->p_smooth_amount &&
	       f->p_smooth_radius &&
	       f->p_uniformity &&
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

	if (!f->effect || !of_parameters_valid(f)) {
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
	gs_effect_set_float(f->p_gap, f->gap);
	gs_effect_set_float(f->p_continuity, f->continuity);
	gs_effect_set_float(f->p_smooth_amount, f->smooth_amount);
	gs_effect_set_float(f->p_smooth_radius, f->smooth_radius);
	gs_effect_set_float(f->p_uniformity, f->uniformity);
	gs_effect_set_float(f->p_threshold, f->threshold);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	obs_source_process_filter_tech_end(
		f->source,
		f->effect,
		0,
		0,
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
	blog(LOG_INFO, "[outline-smooth] v9 loaded");
	return true;
}
