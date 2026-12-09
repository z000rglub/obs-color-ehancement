/*
 * Valorant Outline Smooth V14
 * Conservative single-pass OBS filter.
 * No ONNX, OpenCV, CPU readback, intermediate render target or temporal state.
 */
#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <stdint.h>
#include <math.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("z000rglub")

const char *obs_module_name(void)
{
	return "Valorant Outline Smooth";
}

const char *obs_module_description(void)
{
	return "Conservative smooth continuous Valorant outline for OBS output";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float trust;\n"
	"uniform float gap_radius;\n"
	"uniform float continuity;\n"
	"uniform float thickness;\n"
	"uniform float smooth_amount;\n"
	"uniform float threshold;\n"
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
	"float color_mask(float2 uv)\n"
	"{\n"
	"    float3 c = image.Sample(textureSampler, uv).rgb;\n"
	"    float d = distance(c, target_color.rgb);\n"
	"    float lo = max(0.001, tolerance * 0.35);\n"
	"    float hi = max(lo + 0.0001, tolerance);\n"
	"    return 1.0 - smoothstep(lo, hi, d);\n"
	"}\n"
	"\n"
	"/* A thin outline has a tangent with color support and a mostly empty normal. */\n"
	"float line_confidence(float2 uv, float2 tangent)\n"
	"{\n"
	"    float2 normal = float2(-tangent.y, tangent.x);\n"
	"    float tangent_pair = min(\n"
	"        color_mask(uv + tangent * texel * 1.5),\n"
	"        color_mask(uv - tangent * texel * 1.5)\n"
	"    );\n"
	"    float tangent_far = min(\n"
	"        color_mask(uv + tangent * texel * 4.0),\n"
	"        color_mask(uv - tangent * texel * 4.0)\n"
	"    );\n"
	"    float support = max(tangent_pair, tangent_far * 0.70);\n"
	"\n"
	"    float normal_fill = max(\n"
	"        max(color_mask(uv + normal * texel * 1.25),\n"
	"            color_mask(uv - normal * texel * 1.25)),\n"
	"        max(color_mask(uv + normal * texel * 2.50),\n"
	"            color_mask(uv - normal * texel * 2.50))\n"
	"    );\n"
	"    float thin = 1.0 - smoothstep(0.20, 0.68, normal_fill);\n"
	"    return support * thin;\n"
	"}\n"
	"\n"
	"float base_mask(float2 uv)\n"
	"{\n"
	"    float raw = color_mask(uv);\n"
	"    float h = line_confidence(uv, float2(1.0, 0.0));\n"
	"    float d1 = line_confidence(uv, float2(0.70710678, 0.70710678));\n"
	"    float v = line_confidence(uv, float2(0.0, 1.0));\n"
	"    float d2 = line_confidence(uv, float2(-0.70710678, 0.70710678));\n"
	"    float confidence = max(max(h, d1), max(v, d2));\n"
	"    return raw * lerp(1.0, confidence, trust);\n"
	"}\n"
	"\n"
	"/* Only bridge pixels with matching evidence on both sides of a short gap. */\n"
	"float bridge_direction(float2 uv, float2 tangent)\n"
	"{\n"
	"    float distance_px = max(0.5, gap_radius);\n"
	"    float2 half_step = tangent * texel * distance_px * 0.50;\n"
	"    float2 full_step = tangent * texel * distance_px;\n"
	"    float pair_near = min(\n"
	"        color_mask(uv + half_step),\n"
	"        color_mask(uv - half_step)\n"
	"    );\n"
	"    float pair_far = min(\n"
	"        color_mask(uv + full_step),\n"
	"        color_mask(uv - full_step)\n"
	"    );\n"
	"    float endpoints = max(pair_near, pair_far * 0.72);\n"
	"    float line = line_confidence(uv, tangent);\n"
	"    float conservative = lerp(1.0, line, trust);\n"
	"    return endpoints * conservative * continuity;\n"
	"}\n"
	"\n"
	"float reconstructed_mask(float2 uv)\n"
	"{\n"
	"    float result = base_mask(uv);\n"
	"    result = max(result, bridge_direction(uv, float2(1.0, 0.0)));\n"
	"    result = max(result, bridge_direction(uv, float2(0.70710678, 0.70710678)));\n"
	"    result = max(result, bridge_direction(uv, float2(0.0, 1.0)));\n"
	"    result = max(result, bridge_direction(uv, float2(-0.70710678, 0.70710678)));\n"
	"    return result;\n"
	"}\n"
	"\n"
	"float expanded_mask(float2 uv)\n"
	"{\n"
	"    float result = reconstructed_mask(uv);\n"
	"    float radius = max(0.0, thickness);\n"
	"    for (int i = 0; i < 8; i++) {\n"
	"        float angle = (float)i * 0.78539816;\n"
	"        float2 direction = float2(cos(angle), sin(angle));\n"
	"        result = max(\n"
	"            result,\n"
	"            reconstructed_mask(uv + direction * texel * radius)\n"
	"        );\n"
	"    }\n"
	"    return result;\n"
	"}\n"
	"\n"
	"float4 PSOutline(VertData v) : TARGET\n"
	"{\n"
	"    float4 original = image.Sample(textureSampler, v.uv);\n"
	"    float center = reconstructed_mask(v.uv);\n"
	"    float expanded = expanded_mask(v.uv);\n"
	"    float average = center;\n"
	"    float smooth_step = max(0.5, thickness * 0.75);\n"
	"    average += reconstructed_mask(v.uv + float2(texel.x * smooth_step, 0.0));\n"
	"    average += reconstructed_mask(v.uv - float2(texel.x * smooth_step, 0.0));\n"
	"    average += reconstructed_mask(v.uv + float2(0.0, texel.y * smooth_step));\n"
	"    average += reconstructed_mask(v.uv - float2(0.0, texel.y * smooth_step));\n"
	"    average *= 0.20;\n"
	"    float accepted = max(expanded, lerp(center, average, smooth_amount));\n"
	"\n"
	"    float low = max(0.0, threshold - softness);\n"
	"    float high = max(low + 0.0001, threshold + softness);\n"
	"    float alpha = saturate(smoothstep(low, high, accepted) * strength);\n"
	"\n"
	"    if (debug_mode > 1.5)\n"
	"        return float4(color_mask(v.uv), color_mask(v.uv), color_mask(v.uv), 1.0);\n"
	"    if (debug_mode > 0.5)\n"
	"        return float4(accepted, accepted, accepted, 1.0);\n"
	"\n"
	"    return float4(lerp(original.rgb, out_color.rgb, alpha), original.a);\n"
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
	gs_eparam_t *p_trust;
	gs_eparam_t *p_gap_radius;
	gs_eparam_t *p_continuity;
	gs_eparam_t *p_thickness;
	gs_eparam_t *p_smooth_amount;
	gs_eparam_t *p_threshold;
	gs_eparam_t *p_softness;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug_mode;

	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance;
	float trust;
	float gap_radius;
	float continuity;
	float thickness;
	float smooth_amount;
	float threshold;
	float softness;
	float strength;
	int debug_mode;
};

static const char *of_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Valorant Outline Smooth V14";
}

static float clampf_local(float value, float low, float high)
{
	return fminf(high, fmaxf(low, value));
}

static void of_update(void *data, obs_data_t *settings)
{
	struct outline_filter *f = data;
	if (!f || !settings)
		return;

	vec4_from_rgba(&f->target_color,
		(uint32_t)obs_data_get_int(settings, "color") | 0xFF000000u);
	vec4_from_rgba(&f->out_color,
		(uint32_t)obs_data_get_int(settings, "out_color") | 0xFF000000u);

	f->tolerance = clampf_local((float)obs_data_get_double(settings, "tolerance"), 0.01f, 1.0f);
	f->trust = clampf_local((float)obs_data_get_double(settings, "trust"), 0.0f, 1.0f);
	f->gap_radius = clampf_local((float)obs_data_get_double(settings, "gap_radius"), 0.0f, 24.0f);
	f->continuity = clampf_local((float)obs_data_get_double(settings, "continuity"), 0.0f, 1.0f);
	f->thickness = clampf_local((float)obs_data_get_double(settings, "thickness"), 0.0f, 4.0f);
	f->smooth_amount = clampf_local((float)obs_data_get_double(settings, "smooth_amount"), 0.0f, 1.0f);
	f->threshold = clampf_local((float)obs_data_get_double(settings, "threshold"), 0.0f, 1.0f);
	f->softness = clampf_local((float)obs_data_get_double(settings, "softness"), 0.0f, 0.5f);
	f->strength = clampf_local((float)obs_data_get_double(settings, "strength"), 0.0f, 1.0f);
	f->debug_mode = (int)obs_data_get_int(settings, "debug_mode");
	if (f->debug_mode < 0 || f->debug_mode > 2)
		f->debug_mode = 0;
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();
	char *error = NULL;
	f->effect = gs_effect_create(EFFECT_SRC, "valorant_outline_smooth_v14", &error);
	if (!f->effect) {
		blog(LOG_ERROR, "[outline-v14] shader error: %s", error ? error : "unknown");
	} else {
#define GET_PARAM(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_texel = GET_PARAM("texel");
		f->p_target = GET_PARAM("target_color");
		f->p_out = GET_PARAM("out_color");
		f->p_tolerance = GET_PARAM("tolerance");
		f->p_trust = GET_PARAM("trust");
		f->p_gap_radius = GET_PARAM("gap_radius");
		f->p_continuity = GET_PARAM("continuity");
		f->p_thickness = GET_PARAM("thickness");
		f->p_smooth_amount = GET_PARAM("smooth_amount");
		f->p_threshold = GET_PARAM("threshold");
		f->p_softness = GET_PARAM("softness");
		f->p_strength = GET_PARAM("strength");
		f->p_debug_mode = GET_PARAM("debug_mode");
#undef GET_PARAM
	}
	bfree(error);
	obs_leave_graphics();

	if (!f->effect || !f->p_texel || !f->p_target || !f->p_out ||
	    !f->p_tolerance || !f->p_trust || !f->p_gap_radius ||
	    !f->p_continuity || !f->p_thickness || !f->p_smooth_amount ||
	    !f->p_threshold || !f->p_softness || !f->p_strength ||
	    !f->p_debug_mode) {
		blog(LOG_ERROR, "[outline-v14] effect or shader parameter missing");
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

static void of_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "color", 0xFFFF3CC8);
	obs_data_set_default_int(settings, "out_color", 0xFFFF3CC8);
	obs_data_set_default_double(settings, "tolerance", 0.22);
	obs_data_set_default_double(settings, "trust", 0.78);
	obs_data_set_default_double(settings, "gap_radius", 7.0);
	obs_data_set_default_double(settings, "continuity", 0.72);
	obs_data_set_default_double(settings, "thickness", 0.45);
	obs_data_set_default_double(settings, "smooth_amount", 0.18);
	obs_data_set_default_double(settings, "threshold", 0.34);
	obs_data_set_default_double(settings, "softness", 0.045);
	obs_data_set_default_double(settings, "strength", 1.0);
	obs_data_set_default_int(settings, "debug_mode", 0);
}

static obs_properties_t *of_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur cible Valorant");
	obs_properties_add_color(p, "out_color", "Couleur finale de l'outline");
	obs_properties_add_float_slider(p, "tolerance", "01 - Tolérance de couleur", 0.01, 1.0, 0.005);
	obs_properties_add_float_slider(p, "trust", "02 - Confiance / rejet des effets", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "gap_radius", "03 - Distance maximale de liaison (px)", 0.0, 24.0, 0.25);
	obs_properties_add_float_slider(p, "continuity", "04 - Force de continuité", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "thickness", "05 - Épaisseur finale (px)", 0.0, 4.0, 0.05);
	obs_properties_add_float_slider(p, "smooth_amount", "06 - Lissage spatial", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "threshold", "07 - Seuil d'acceptation", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "softness", "08 - Douceur du bord", 0.0, 0.5, 0.005);
	obs_properties_add_float_slider(p, "strength", "09 - Intensité de l'outline", 0.0, 1.0, 0.005);

	obs_property_t *debug = obs_properties_add_list(
		p, "debug_mode", "Mode de diagnostic", OBS_COMBO_TYPE_LIST,
		OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(debug, "Output normal", 0);
	obs_property_list_add_int(debug, "Masque accepté", 1);
	obs_property_list_add_int(debug, "Masque couleur brut", 2);
	return p;
}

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

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)width, 1.0f / (float)height);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_float(f->p_tolerance, f->tolerance);
	gs_effect_set_float(f->p_trust, f->trust);
	gs_effect_set_float(f->p_gap_radius, f->gap_radius);
	gs_effect_set_float(f->p_continuity, f->continuity);
	gs_effect_set_float(f->p_thickness, f->thickness);
	gs_effect_set_float(f->p_smooth_amount, f->smooth_amount);
	gs_effect_set_float(f->p_threshold, f->threshold);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug_mode, (float)f->debug_mode);

	obs_source_process_filter_end(f->source, f->effect, 0, 0);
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
	blog(LOG_INFO, "[outline-v14] loaded: conservative single-pass mode");
	return true;
}
