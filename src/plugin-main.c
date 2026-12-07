/*
 * Valorant Outline Smooth v2 - filtre vidéo OBS (GPU, 2 passes)
 *
 * Passe 1 "Mask"   : détecte la couleur de contour, puis COMBLE LES TROUS :
 *                    un pixel devient contour si, dans une même direction
 *                    (8 directions), on trouve du contour de chaque côté
 *                    dans la distance de liaison. Résultat stocké dans alpha.
 * Passe 2 "Smooth" : floute ce masque, le seuille avec un bord doux
 *                    (anti-aliasing) et redessine un contour de couleur
 *                    uniforme et d'épaisseur réglable.
 */
#include <obs-module.h>
#include <graphics/vec4.h>
#include <graphics/vec2.h>
#include <math.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("you")

const char *obs_module_name(void) { return "Valorant Outline Smooth"; }
const char *obs_module_description(void)
{
	return "Lisse et relie le contour des personnages (sortie stream uniquement)";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float gap_step;\n"
	"uniform float bridge;\n"
	"uniform float smooth_r;\n"
	"uniform float thr;\n"
	"uniform float soft;\n"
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
	"float sample_match(float2 uv)\n"
	"{\n"
	"	return match_color(image.Sample(textureSampler, uv).rgb);\n"
	"}\n"
	"\n"
	"/* Passe 1 : masque + liaison des trous, stocké dans alpha */\n"
	"float4 PSMask(VertData v_in) : TARGET\n"
	"{\n"
	"	float4 orig = image.Sample(textureSampler, v_in.uv);\n"
	"	float m0 = match_color(orig.rgb);\n"
	"	float br = 0.0;\n"
	"	for (int k = 0; k < 8; k++) {\n"
	"		float ang = (float)k * 0.39269908;\n"
	"		float2 dir = float2(cos(ang), sin(ang)) * texel * gap_step;\n"
	"		float a = 0.0;\n"
	"		float b = 0.0;\n"
	"		for (int i = 1; i <= 8; i++) {\n"
	"			float fi = (float)i;\n"
	"			a = max(a, sample_match(v_in.uv + dir * fi));\n"
	"			b = max(b, sample_match(v_in.uv - dir * fi));\n"
	"		}\n"
	"		br = max(br, min(a, b));\n"
	"	}\n"
	"	float m = max(m0, br * bridge);\n"
	"	return float4(orig.rgb, m);\n"
	"}\n"
	"\n"
	"/* Passe 2 : lissage du masque + contour uniforme */\n"
	"float4 PSSmooth(VertData v_in) : TARGET\n"
	"{\n"
	"	float4 c = image.Sample(textureSampler, v_in.uv);\n"
	"	float sigma = max(smooth_r * 0.5, 0.5);\n"
	"	float wsum = 0.0;\n"
	"	float asum = 0.0;\n"
	"	for (int y = -4; y <= 4; y++) {\n"
	"		for (int x = -4; x <= 4; x++) {\n"
	"			float2 o = float2((float)x, (float)y);\n"
	"			float dist = length(o);\n"
	"			if (dist <= smooth_r + 0.5) {\n"
	"				float w = exp(-(dist * dist) / (2.0 * sigma * sigma));\n"
	"				float m = image.Sample(textureSampler, v_in.uv + o * texel).a;\n"
	"				wsum += w;\n"
	"				asum += w * m;\n"
	"			}\n"
	"		}\n"
	"	}\n"
	"	float cov = asum / max(wsum, 0.0001);\n"
	"	float a = smoothstep(thr - soft, thr + soft, cov) * strength;\n"
	"	return float4(lerp(c.rgb, out_color.rgb, a), 1.0);\n"
	"}\n"
	"\n"
	"technique Mask\n"
	"{\n"
	"	pass\n"
	"	{\n"
	"		vertex_shader = VSDefault(v_in);\n"
	"		pixel_shader = PSMask(v_in);\n"
	"	}\n"
	"}\n"
	"\n"
	"technique Smooth\n"
	"{\n"
	"	pass\n"
	"	{\n"
	"		vertex_shader = VSDefault(v_in);\n"
	"		pixel_shader = PSSmooth(v_in);\n"
	"	}\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_texrender_t *tr;

	gs_eparam_t *p_image;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tol;
	gs_eparam_t *p_gap_step;
	gs_eparam_t *p_bridge;
	gs_eparam_t *p_smooth_r;
	gs_eparam_t *p_thr;
	gs_eparam_t *p_soft;
	gs_eparam_t *p_strength;

	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance;
	float gap;
	float bridge;
	float smooth_r;
	float thr;
	float soft;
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
	uint32_t oc = (uint32_t)obs_data_get_int(s, "out_color");
	vec4_from_rgba(&f->target_color, c | 0xFF000000u);
	vec4_from_rgba(&f->out_color, oc | 0xFF000000u);
	f->tolerance = (float)obs_data_get_double(s, "tolerance");
	f->gap = (float)obs_data_get_double(s, "gap");
	f->bridge = (float)obs_data_get_double(s, "bridge");
	f->smooth_r = (float)obs_data_get_double(s, "smooth_r");
	float thickness = (float)obs_data_get_double(s, "thickness");
	f->thr = 0.55f - 0.45f * thickness; /* épais = seuil bas */
	f->soft = (float)obs_data_get_double(s, "soft");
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
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
		f->p_target = gs_effect_get_param_by_name(f->effect, "target_color");
		f->p_out = gs_effect_get_param_by_name(f->effect, "out_color");
		f->p_tol = gs_effect_get_param_by_name(f->effect, "tolerance");
		f->p_gap_step = gs_effect_get_param_by_name(f->effect, "gap_step");
		f->p_bridge = gs_effect_get_param_by_name(f->effect, "bridge");
		f->p_smooth_r = gs_effect_get_param_by_name(f->effect, "smooth_r");
		f->p_thr = gs_effect_get_param_by_name(f->effect, "thr");
		f->p_soft = gs_effect_get_param_by_name(f->effect, "soft");
		f->p_strength = gs_effect_get_param_by_name(f->effect, "strength");
	}
	bfree(err);
	f->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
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
	if (f->tr)
		gs_texrender_destroy(f->tr);
	obs_leave_graphics();
	bfree(f);
}

static void of_defaults(obs_data_t *s)
{
	/* violet (0xAABBGGRR) : R=200 G=60 B=255 */
	obs_data_set_default_int(s, "color", 0xFFFF3CC8);
	obs_data_set_default_int(s, "out_color", 0xFFFF3CC8);
	obs_data_set_default_double(s, "tolerance", 0.40);
	obs_data_set_default_double(s, "gap", 12.0);
	obs_data_set_default_double(s, "bridge", 1.0);
	obs_data_set_default_double(s, "smooth_r", 2.0);
	obs_data_set_default_double(s, "thickness", 0.6);
	obs_data_set_default_double(s, "soft", 0.12);
	obs_data_set_default_double(s, "strength", 1.0);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur du contour dans le jeu");
	obs_properties_add_float_slider(p, "tolerance", "Tolérance de détection", 0.05, 1.0, 0.01);
	obs_properties_add_float_slider(p, "gap", "Distance de liaison (px)", 1.0, 32.0, 1.0);
	obs_properties_add_float_slider(p, "bridge", "Force de liaison", 0.0, 1.0, 0.01);
	obs_properties_add_color(p, "out_color", "Couleur du contour affiché");
	obs_properties_add_float_slider(p, "thickness", "Épaisseur", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "smooth_r", "Lissage (px)", 1.0, 4.0, 0.1);
	obs_properties_add_float_slider(p, "soft", "Douceur des bords", 0.02, 0.4, 0.01);
	obs_properties_add_float_slider(p, "strength", "Force globale", 0.0, 1.0, 0.01);
	return p;
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;
	struct outline_filter *f = data;

	if (!f->effect || !f->tr) {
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
	float gap_step = (f->gap < 1.0f ? 1.0f : f->gap) / 8.0f;

	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_float(f->p_tol, f->tolerance);
	gs_effect_set_float(f->p_gap_step, gap_step);
	gs_effect_set_float(f->p_bridge, f->bridge);

	/* Passe 1 : masque + liaison, rendu dans une texture */
	gs_texrender_reset(f->tr);
	if (!gs_texrender_begin(f->tr, w, h)) {
		obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Mask");
		return;
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Mask");
	gs_texrender_end(f->tr);

	/* Passe 2 : lissage + contour uniforme, dessiné à l'écran */
	gs_texture_t *tex = gs_texrender_get_texture(f->tr);
	if (!tex)
		return;

	gs_effect_set_texture(f->p_image, tex);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_float(f->p_smooth_r, f->smooth_r);
	gs_effect_set_float(f->p_thr, f->thr);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Smooth"))
		gs_draw_sprite(tex, 0, w, h);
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
	return true;
}
