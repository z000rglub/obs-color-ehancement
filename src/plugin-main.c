/*
 * Valorant Outline Smooth - filtre vidéo OBS (GPU, shader HLSL embarqué)
 *Test Modif
 * Principe : pour chaque pixel, on mesure dans un voisinage gaussien combien
 * de pixels ressemblent à la couleur de contour ennemi. Cette "couverture"
 * est seuillée (smoothstep) pour obtenir un bord net et continu, et on
 * repeint avec la couleur moyenne réelle des pixels de contour voisins.
 * Effet : trous comblés, escaliers lissés, contour plus lisible après
 * compression du stream.
 */
#include <obs-module.h>
#include <graphics/vec4.h>
#include <graphics/vec2.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("you")

const char *obs_module_name(void) { return "Valorant Outline Smooth"; }
const char *obs_module_description(void)
{
	return "Lisse et rend continu le contour des personnages (sortie stream uniquement)";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float tolerance;\n"
	"uniform float radius;\n"
	"uniform float thr_low;\n"
	"uniform float thr_high;\n"
	"uniform float strength;\n"
	"\n"
	"sampler_state textureSampler {\n"
	"	Filter = Linear; AddressU = Clamp; AddressV = Clamp;\n"
	"};\n"
	"\n"
	"struct VertData { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
	"\n"
	"VertData VSDefault(VertData v_in)\n"
	"{\n"
	"	VertData o;\n"
	"	o.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
	"	o.uv = v_in.uv;\n"
	"	return o;\n"
	"}\n"
	"\n"
	"float match_color(float3 c)\n"
	"{\n"
	"	float d = distance(c, target_color.rgb);\n"
	"	return 1.0 - smoothstep(tolerance * 0.6, tolerance, d);\n"
	"}\n"
	"\n"
	"float4 PSMain(VertData v_in) : TARGET\n"
	"{\n"
	"	float4 orig = image.Sample(textureSampler, v_in.uv);\n"
	"	float wsum = 0.0;\n"
	"	float msum = 0.0;\n"
	"	float3 csum = float3(0.0, 0.0, 0.0);\n"
	"	float sigma = max(radius * 0.5, 0.5);\n"
	"	for (int y = -4; y <= 4; y++) {\n"
	"		for (int x = -4; x <= 4; x++) {\n"
	"			float2 o = float2((float)x, (float)y);\n"
	"			float dist = length(o);\n"
	"			if (dist <= radius) {\n"
	"				float w = exp(-(dist * dist) / (2.0 * sigma * sigma));\n"
	"				float3 c = image.Sample(textureSampler, v_in.uv + o * texel).rgb;\n"
	"				float m = match_color(c);\n"
	"				wsum += w;\n"
	"				msum += w * m;\n"
	"				csum += w * m * c;\n"
	"			}\n"
	"		}\n"
	"	}\n"
	"	float coverage = msum / max(wsum, 0.0001);\n"
	"	float a = smoothstep(thr_low, thr_high, coverage) * strength;\n"
	"	float3 outline = (msum > 0.0001) ? (csum / msum) : target_color.rgb;\n"
	"	return float4(lerp(orig.rgb, outline, a), orig.a);\n"
	"}\n"
	"\n"
	"technique Draw\n"
	"{\n"
	"	pass\n"
	"	{\n"
	"		vertex_shader = VSDefault(v_in);\n"
	"		pixel_shader = PSMain(v_in);\n"
	"	}\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_texel;
	gs_eparam_t *p_color;
	gs_eparam_t *p_tol;
	gs_eparam_t *p_radius;
	gs_eparam_t *p_low;
	gs_eparam_t *p_high;
	gs_eparam_t *p_strength;

	struct vec4 color;
	float tolerance;
	float radius;
	float thr_low;
	float thr_high;
	float strength;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;
	uint32_t c = (uint32_t)obs_data_get_int(s, "color");
	vec4_from_rgba(&f->color, c | 0xFF000000u);
	f->tolerance = (float)obs_data_get_double(s, "tolerance");
	f->radius = (float)obs_data_get_double(s, "radius");
	f->thr_low = (float)obs_data_get_double(s, "thr_low");
	f->thr_high = (float)obs_data_get_double(s, "thr_high");
	if (f->thr_high <= f->thr_low)
		f->thr_high = f->thr_low + 0.01f;
	f->strength = (float)obs_data_get_double(s, "strength");
}

static void *of_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *f = bzalloc(sizeof(*f));
	f->source = source;

	obs_enter_graphics();
	char *err = NULL;
	f->effect = gs_effect_create(EFFECT_SRC, "valorant_outline_smooth", &err);
	if (!f->effect) {
		blog(LOG_ERROR, "[outline-smooth] shader error: %s", err ? err : "?");
	} else {
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
		f->p_color = gs_effect_get_param_by_name(f->effect, "target_color");
		f->p_tol = gs_effect_get_param_by_name(f->effect, "tolerance");
		f->p_radius = gs_effect_get_param_by_name(f->effect, "radius");
		f->p_low = gs_effect_get_param_by_name(f->effect, "thr_low");
		f->p_high = gs_effect_get_param_by_name(f->effect, "thr_high");
		f->p_strength = gs_effect_get_param_by_name(f->effect, "strength");
	}
	bfree(err);
	obs_leave_graphics();

	of_update(f, settings);
	return f;
}

static void of_destroy(void *data)
{
	struct outline_filter *f = data;
	obs_enter_graphics();
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void of_defaults(obs_data_t *s)
{
	/* violet par défaut (0xAABBGGRR) : R=200 G=60 B=255 */
	obs_data_set_default_int(s, "color", 0xFFFF3CC8);
	obs_data_set_default_double(s, "tolerance", 0.35);
	obs_data_set_default_double(s, "radius", 2.5);
	obs_data_set_default_double(s, "thr_low", 0.25);
	obs_data_set_default_double(s, "thr_high", 0.55);
	obs_data_set_default_double(s, "strength", 1.0);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur du contour ennemi");
	obs_properties_add_float_slider(p, "tolerance", "Tolérance couleur", 0.05, 1.0, 0.01);
	obs_properties_add_float_slider(p, "radius", "Rayon de lissage (px)", 1.0, 4.0, 0.1);
	obs_properties_add_float_slider(p, "thr_low", "Seuil bas (comblement)", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "thr_high", "Seuil haut (netteté)", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "strength", "Force", 0.0, 1.0, 0.01);
	return p;
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;
	struct outline_filter *f = data;

	if (!f->effect) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	obs_source_t *target = obs_filter_get_target(f->source);
	uint32_t w = obs_source_get_base_width(target);
	uint32_t h = obs_source_get_base_height(target);
	if (!w || !h) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_color, &f->color);
	gs_effect_set_float(f->p_tol, f->tolerance);
	gs_effect_set_float(f->p_radius, f->radius);
	gs_effect_set_float(f->p_low, f->thr_low);
	gs_effect_set_float(f->p_high, f->thr_high);
	gs_effect_set_float(f->p_strength, f->strength);

	obs_source_process_filter_end(f->source, f->effect, w, h);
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
	return true;
}
