/*
 * Valorant Outline Smooth v12 - filtre OBS fiable / single pass
 *
 * Cette version utilise le chemin standard des filtres OBS :
 *   obs_source_process_filter_begin()
 *   parametres GPU
 *   obs_source_process_filter_tech_end()
 *
 * Aucun texrender intermediaire n'est necessaire. Cela evite que les valeurs
 * de l'interface soient perdues entre plusieurs passes ou que l'image source
 * soit remplacee par une texture intermediaire mal parametree.
 *
 * IMPORTANT : recompiler cette source et remplacer la DLL/SO chargee par OBS.
 * Le code source seul ne modifie pas un binaire deja charge.
 */
#include <obs-module.h>
#include <graphics/vec4.h>
#include <math.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("you")

const char *obs_module_name(void)
{
	return "Valorant Outline Smooth";
}

const char *obs_module_description(void)
{
	return "Contour Valorant reglable en direct";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float2 texel;\n"
	"uniform float tolerance;\n"
	"uniform float sat_min;\n"
	"uniform float lum_min;\n"
	"uniform float trust;\n"
	"uniform float gap;\n"
	"uniform float bridge;\n"
	"uniform float sigma;\n"
	"uniform float continuity;\n"
	"uniform float finesse;\n"
	"uniform float extra;\n"
	"uniform float soft;\n"
	"uniform float strength;\n"
	"uniform float nms;\n"
	"uniform float debug;\n"
	"\n"
	"sampler_state textureSampler {\n"
	"\tFilter = Linear;\n"
	"\tAddressU = Clamp;\n"
	"\tAddressV = Clamp;\n"
	"};\n"
	"\n"
	"struct VertData {\n"
	"\tfloat4 pos : POSITION;\n"
	"\tfloat2 uv : TEXCOORD0;\n"
	"};\n"
	"\n"
	"VertData VSDefault(VertData v_in)\n"
	"{\n"
	"\tVertData o;\n"
	"\to.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
	"\to.uv = v_in.uv;\n"
	"\treturn o;\n"
	"}\n"
	"\n"
	"float3 chroma_dir(float3 c)\n"
	"{\n"
	"\tfloat mn = min(c.r, min(c.g, c.b));\n"
	"\tfloat3 ch = max(c - mn.xxx, 0.0);\n"
	"\treturn ch / (sqrt(dot(ch, ch)) + 0.0001);\n"
	"}\n"
	"\n"
	"float chroma_sat(float3 c)\n"
	"{\n"
	"\tfloat mx = max(c.r, max(c.g, c.b));\n"
	"\tfloat mn = min(c.r, min(c.g, c.b));\n"
	"\treturn saturate((mx - mn) / (mx + 0.035));\n"
	"}\n"
	"\n"
	"float hue_mask(float3 c)\n"
	"{\n"
	"\tfloat3 u = chroma_dir(c);\n"
	"\tfloat3 t = chroma_dir(target_color.rgb);\n"
	"\tfloat d = distance(u, t);\n"
	"\tfloat mx = max(c.r, max(c.g, c.b));\n"
	"\tfloat h = 1.0 - smoothstep(tolerance * 0.45, tolerance, d);\n"
	"\tfloat s = smoothstep(sat_min, sat_min + 0.08, chroma_sat(c));\n"
	"\tfloat l = smoothstep(lum_min * 0.25, lum_min + 0.10, mx);\n"
	"\treturn h * s * l;\n"
	"}\n"
	"\n"
	"float mask_at(float2 uv)\n"
	"{\n"
	"\treturn hue_mask(image.Sample(textureSampler, uv).rgb);\n"
	"}\n"
	"\n"
	"/* Densite autour du pixel : les grands aplats sont attenues par trust. */\n"
	"float local_fill(float2 uv, float radius)\n"
	"{\n"
	"\tfloat a = 0.0;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel * radius;\n"
	"\t\ta += mask_at(uv + d);\n"
	"\t}\n"
	"\treturn a / 8.0;\n"
	"}\n"
	"\n"
	"/* Maximum local autour du pixel. gap agit directement sur la distance. */\n"
	"float ring_max(float2 uv, float radius)\n"
	"{\n"
	"\tfloat a = 0.0;\n"
	"\tfor (int k = 0; k < 12; k++) {\n"
	"\t\tfloat ang = (float)k * 0.52359878;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel * radius;\n"
	"\t\ta = max(a, mask_at(uv + d));\n"
	"\t}\n"
	"\treturn a;\n"
	"}\n"
	"\n"
	"float4 PSMain(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat2 uv = v_in.uv;\n"
	"\tfloat4 src = image.Sample(textureSampler, uv);\n"
	"\tfloat center = hue_mask(src.rgb);\n"
	"\n"
	"\t/* sigma lisse localement, sans memoire temporelle. */\n"
	"\tfloat smooth_m = center;\n"
	"\tfloat sw = 1.0;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat w = lerp(0.0, 0.35, saturate(sigma / 4.0));\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel * max(0.5, sigma);\n"
	"\t\tsmooth_m += mask_at(uv + d) * w;\n"
	"\t\tsw += w;\n"
	"\t}\n"
	"\tsmooth_m /= sw;\n"
	"\n"
	"\tfloat fill = local_fill(uv, max(1.5, sigma * 2.5));\n"
	"\tfloat flat_reject = smoothstep(0.45, 0.92, fill) * trust;\n"
	"\n"
	"\t/* Le contour reste centre sur la ligne coloree. Les voisins servent\n"
	"\t * seulement a reparer les interruptions et a ajouter l'epaisseur. */\n"
	"\tfloat bridge_radius = max(1.0, min(gap, 40.0));\n"
	"\tfloat bridged = ring_max(uv, bridge_radius);\n"
	"\tfloat repair = bridged * bridge * continuity;\n"
	"\tfloat line = max(smooth_m, repair);\n"
	"\tline *= 1.0 - flat_reject;\n"
	"\n"
	"\t/* NMS : un voisin tres fort reduit les grosses zones pleines. */\n"
	"\tfloat neighbour = ring_max(uv, max(1.0, sigma));\n"
	"\tfloat nms_gate = lerp(1.0, saturate(1.0 - neighbour * 0.78), nms);\n"
	"\tline *= nms_gate;\n"
	"\n"
	"\t/* finesse hausse le seuil ; extra controle l'expansion finale. */\n"
	"\tfloat threshold = lerp(0.12, 0.52, finesse);\n"
	"\tfloat alpha = smoothstep(threshold - soft, threshold + soft, line);\n"
	"\tfloat expand_radius = max(0.0, min(extra, 12.0));\n"
	"\tif (expand_radius > 0.01) {\n"
	"\t\tfloat expanded = ring_max(uv, expand_radius);\n"
	"\t\talpha = max(alpha, smoothstep(threshold - soft, threshold + soft, expanded) *\n"
	"\t\t\t\t saturate((expand_radius + 1.0) / (expand_radius + 2.0)));\n"
	"\t}\n"
	"\n"
	"\talpha = saturate(alpha * strength);\n"
	"\tif (debug > 0.5)\n"
	"\t\treturn float4(alpha, alpha, alpha, 1.0);\n"
	"\treturn float4(lerp(src.rgb, out_color.rgb, alpha), src.a);\n"
	"}\n"
	"\n"
	"technique Draw { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSMain(v_in); } }\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_tolerance;
	gs_eparam_t *p_sat_min;
	gs_eparam_t *p_lum_min;
	gs_eparam_t *p_trust;
	gs_eparam_t *p_gap;
	gs_eparam_t *p_bridge;
	gs_eparam_t *p_sigma;
	gs_eparam_t *p_continuity;
	gs_eparam_t *p_finesse;
	gs_eparam_t *p_extra;
	gs_eparam_t *p_soft;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_nms;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance;
	float sat_min;
	float lum_min;
	float trust;
	float gap;
	float bridge;
	float sigma;
	float continuity;
	float finesse;
	float extra;
	float soft;
	float strength;
	float nms;
	bool debug;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth v12";
}

static float clampf(float value, float lo, float hi)
{
	return value < lo ? lo : value > hi ? hi : value;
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

	f->tolerance = clampf((float)obs_data_get_double(settings, "tolerance"), 0.03f, 1.0f);
	f->sat_min = clampf((float)obs_data_get_double(settings, "sat_min"), 0.0f, 0.8f);
	f->lum_min = clampf((float)obs_data_get_double(settings, "lum_min"), 0.0f, 0.8f);
	f->trust = clampf((float)obs_data_get_double(settings, "trust"), 0.0f, 1.0f);
	f->gap = clampf((float)obs_data_get_double(settings, "gap"), 0.0f, 40.0f);
	f->bridge = clampf((float)obs_data_get_double(settings, "bridge"), 0.0f, 1.0f);
	f->sigma = clampf((float)obs_data_get_double(settings, "sigma"), 0.3f, 4.0f);
	f->continuity = clampf((float)obs_data_get_double(settings, "continuity"), 0.0f, 1.0f);
	f->finesse = clampf((float)obs_data_get_double(settings, "finesse"), 0.0f, 1.0f);
	f->extra = clampf((float)obs_data_get_double(settings, "extra"), 0.0f, 12.0f);
	f->soft = clampf((float)obs_data_get_double(settings, "soft"), 0.01f, 0.5f);
	f->strength = clampf((float)obs_data_get_double(settings, "strength"), 0.0f, 1.0f);
	f->nms = clampf((float)obs_data_get_double(settings, "nms"), 0.0f, 1.0f);
	f->debug = obs_data_get_bool(settings, "debug");

	blog(LOG_DEBUG,
		"[outline-smooth] update tolerance=%.3f sat=%.3f lum=%.3f trust=%.3f gap=%.2f bridge=%.3f sigma=%.2f continuity=%.3f finesse=%.3f extra=%.2f soft=%.3f strength=%.3f nms=%.3f debug=%d",
		f->tolerance, f->sat_min, f->lum_min, f->trust, f->gap,
		f->bridge, f->sigma, f->continuity, f->finesse, f->extra,
		f->soft, f->strength, f->nms, f->debug ? 1 : 0);
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();
	char *error = NULL;
	f->effect = gs_effect_create(EFFECT_SRC, "valorant_outline_smooth_v12", &error);
	if (!f->effect) {
		blog(LOG_ERROR, "[outline-smooth] shader error: %s", error ? error : "unknown");
	} else {
#define GET_PARAM(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_target = GET_PARAM("target_color");
		f->p_out = GET_PARAM("out_color");
		f->p_texel = GET_PARAM("texel");
		f->p_tolerance = GET_PARAM("tolerance");
		f->p_sat_min = GET_PARAM("sat_min");
		f->p_lum_min = GET_PARAM("lum_min");
		f->p_trust = GET_PARAM("trust");
		f->p_gap = GET_PARAM("gap");
		f->p_bridge = GET_PARAM("bridge");
		f->p_sigma = GET_PARAM("sigma");
		f->p_continuity = GET_PARAM("continuity");
		f->p_finesse = GET_PARAM("finesse");
		f->p_extra = GET_PARAM("extra");
		f->p_soft = GET_PARAM("soft");
		f->p_strength = GET_PARAM("strength");
		f->p_nms = GET_PARAM("nms");
		f->p_debug = GET_PARAM("debug");
#undef GET_PARAM
	}
	obs_leave_graphics();
	bfree(error);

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
	obs_data_set_default_double(settings, "tolerance", 0.35);
	obs_data_set_default_double(settings, "sat_min", 0.08);
	obs_data_set_default_double(settings, "lum_min", 0.03);
	obs_data_set_default_double(settings, "trust", 0.75);
	obs_data_set_default_double(settings, "gap", 8.0);
	obs_data_set_default_double(settings, "bridge", 0.75);
	obs_data_set_default_double(settings, "sigma", 0.70);
	obs_data_set_default_double(settings, "continuity", 0.70);
	obs_data_set_default_double(settings, "finesse", 0.55);
	obs_data_set_default_double(settings, "extra", 0.0);
	obs_data_set_default_double(settings, "soft", 0.12);
	obs_data_set_default_double(settings, "strength", 1.0);
	obs_data_set_default_double(settings, "nms", 0.82);
	obs_data_set_default_bool(settings, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur du contour detecte");
	obs_properties_add_float_slider(p, "tolerance", "1 - Tolerance de teinte", 0.03, 1.0, 0.005);
	obs_properties_add_float_slider(p, "sat_min", "2 - Saturation minimale", 0.0, 0.8, 0.005);
	obs_properties_add_float_slider(p, "lum_min", "3 - Luminosite minimale", 0.0, 0.8, 0.005);
	obs_properties_add_float_slider(p, "trust", "4 - Rejet des aplats", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "gap", "5 - Distance de liaison", 0.0, 40.0, 0.5);
	obs_properties_add_float_slider(p, "bridge", "6 - Force de liaison", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "sigma", "7 - Lissage spatial", 0.3, 4.0, 0.01);
	obs_properties_add_float_slider(p, "continuity", "8 - Continuite", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "finesse", "9 - Finesse / seuil", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "extra", "10 - Epaisseur ajoutee", 0.0, 12.0, 0.1);
	obs_properties_add_float_slider(p, "soft", "11 - Douceur des bords", 0.01, 0.5, 0.005);
	obs_properties_add_float_slider(p, "strength", "12 - Force globale", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "nms", "13 - Suppression des aplats", 0.0, 1.0, 0.005);
	obs_properties_add_color(p, "out_color", "Couleur affichee");
	obs_properties_add_bool(p, "debug", "Afficher le masque");
	return p;
}

static bool params_ready(const struct outline_filter *f)
{
	return f && f->effect && f->p_target && f->p_out && f->p_texel &&
	       f->p_tolerance && f->p_sat_min && f->p_lum_min && f->p_trust &&
	       f->p_gap && f->p_bridge && f->p_sigma && f->p_continuity &&
	       f->p_finesse && f->p_extra && f->p_soft && f->p_strength &&
	       f->p_nms && f->p_debug;
}

static void apply_params(struct outline_filter *f, uint32_t width, uint32_t height)
{
	if (!params_ready(f))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)width, 1.0f / (float)height);

	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_float(f->p_tolerance, f->tolerance);
	gs_effect_set_float(f->p_sat_min, f->sat_min);
	gs_effect_set_float(f->p_lum_min, f->lum_min);
	gs_effect_set_float(f->p_trust, f->trust);
	gs_effect_set_float(f->p_gap, f->gap);
	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_sigma, f->sigma);
	gs_effect_set_float(f->p_continuity, f->continuity);
	gs_effect_set_float(f->p_finesse, f->finesse);
	gs_effect_set_float(f->p_extra, f->extra);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_nms, f->nms);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;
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

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	if (!params_ready(f)) {
		blog(LOG_ERROR, "[outline-smooth] V12 parameter lookup failed; shader is not usable");
		obs_source_skip_video_filter(f->source);
		return;
	}
	apply_params(f, width, height);
	obs_source_process_filter_tech_end(f->source, f->effect, width, height, "Draw");
}

static struct obs_source_info outline_filter_info = {
	.id = "valorant_outline_smooth_v12",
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
	blog(LOG_INFO, "[outline-smooth] V12 single-pass chargee");
	return true;
}
