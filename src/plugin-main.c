/*
 * Valorant Outline Smooth v4 - filtre video OBS (GPU, 4 passes, optimise)
 *
 * Detect (pleine res) : repere la couleur de contour -> masque brut.
 * Thin   (demi res)   : rejette les zones PLEINES (smokes, bulles, utilitaires)
 *                       car un contour de personnage est FIN. Reglage : Confiance.
 * Bridge (demi res)   : relie les interruptions le long d'une ligne, sans
 *                       remplir les espaces entre deux lignes paralleles.
 * Final  (pleine res) : contour uniforme, bords doux, dessine sur l'image
 *                       d'origine (le reste de l'image n'est pas modifie).
 *
 * v4 : correction du melange de couleurs (l'image d'origine n'est plus
 *      assombrie) + seuils recalibres + repli sur l'image brute en cas d'erreur.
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
	"uniform texture2d mask_tex;\n"
	"uniform float2 texel;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float fill_lo;\n"
	"uniform float gap_step;\n"
	"uniform float bridge;\n"
	"uniform float smooth_r;\n"
	"uniform float thr;\n"
	"uniform float soft;\n"
	"uniform float strength;\n"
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
	"float match_color(float3 c)\n"
	"{\n"
	"\tfloat d = distance(c, target_color.rgb);\n"
	"\treturn 1.0 - smoothstep(tolerance * 0.6, tolerance, d);\n"
	"}\n"
	"\n"
	"/* 1) Detection : image d'origine dans rgb, masque brut dans alpha */\n"
	"float4 PSDetect(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 o = image.Sample(textureSampler, v_in.uv);\n"
	"\treturn float4(o.rgb, match_color(o.rgb));\n"
	"}\n"
	"\n"
	"/* 2) Rejet des zones pleines (smokes, bulles) : densite locale elevee */\n"
	"float4 PSThin(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat m = image.Sample(textureSampler, v_in.uv).a;\n"
	"\tfloat dens = m;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 2.0).a;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 4.0).a;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 6.0).a;\n"
	"\t}\n"
	"\tdens = dens / 25.0;\n"
	"\tfloat rej = smoothstep(fill_lo, fill_lo + 0.2, dens);\n"
	"\tfloat t = saturate(m * 2.0) * (1.0 - rej);\n"
	"\treturn float4(t, t, t, t);\n"
	"}\n"
	"\n"
	"/* 3) Liaison des interruptions le long d'une ligne */\n"
	"float4 PSBridge(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat t0 = image.Sample(textureSampler, v_in.uv).a;\n"
	"\tfloat best = 0.0;\n"
	"\tfloat bang = 0.0;\n"
	"\tfloat cnt = 0.0;\n"
	"\tfor (int k = 0; k < 6; k++) {\n"
	"\t\tfloat ang = (float)k * 0.52359878;\n"
	"\t\tfloat2 dir = float2(cos(ang), sin(ang)) * texel * gap_step;\n"
	"\t\tfloat a = 0.0;\n"
	"\t\tfloat b = 0.0;\n"
	"\t\tfor (int i = 1; i <= 6; i++) {\n"
	"\t\t\tfloat fi = (float)i;\n"
	"\t\t\ta = max(a, image.Sample(textureSampler, v_in.uv + dir * fi).a);\n"
	"\t\t\tb = max(b, image.Sample(textureSampler, v_in.uv - dir * fi).a);\n"
	"\t\t}\n"
	"\t\tfloat bk = min(a, b);\n"
	"\t\tcnt += bk;\n"
	"\t\tif (bk > best) {\n"
	"\t\t\tbest = bk;\n"
	"\t\t\tbang = ang;\n"
	"\t\t}\n"
	"\t}\n"
	"\tfloat br = best * (1.0 - smoothstep(1.2, 2.2, cnt));\n"
	"\tfloat2 pd = float2(-sin(bang), cos(bang)) * texel;\n"
	"\tfloat perp = 0.0;\n"
	"\tperp = max(perp, image.Sample(textureSampler, v_in.uv + pd * 1.5).a);\n"
	"\tperp = max(perp, image.Sample(textureSampler, v_in.uv - pd * 1.5).a);\n"
	"\tperp = max(perp, image.Sample(textureSampler, v_in.uv + pd * 3.0).a);\n"
	"\tperp = max(perp, image.Sample(textureSampler, v_in.uv - pd * 3.0).a);\n"
	"\tbr = br * (1.0 - smoothstep(0.2, 0.6, perp));\n"
	"\tfloat m = max(t0, br * bridge);\n"
	"\treturn float4(m, m, m, m);\n"
	"}\n"
	"\n"
	"/* 4) Contour uniforme, bords doux, dessine sur l'image d'origine */\n"
	"float4 PSFinal(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 c = image.Sample(textureSampler, v_in.uv);\n"
	"\tfloat cov = 0.0;\n"
	"\tfor (int y = -1; y <= 1; y++) {\n"
	"\t\tfor (int x = -1; x <= 1; x++) {\n"
	"\t\t\tfloat2 o = float2((float)x, (float)y);\n"
	"\t\t\tfloat g = 1.0 - 0.4 * length(o);\n"
	"\t\t\tfloat m = mask_tex.Sample(textureSampler, v_in.uv + o * texel * smooth_r).a;\n"
	"\t\t\tcov = max(cov, g * m);\n"
	"\t\t}\n"
	"\t}\n"
	"\tfloat lo = thr - soft;\n"
	"\tfloat hi = min(thr + soft, 1.0);\n"
	"\tfloat a = smoothstep(lo, hi, cov);\n"
	"\tif (debug > 0.5)\n"
	"\t\treturn float4(a, a, a, 1.0);\n"
	"\treturn float4(lerp(c.rgb, out_color.rgb, a * strength), 1.0);\n"
	"}\n"
	"\n"
	"technique Detect\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSDetect(v_in);\n"
	"\t}\n"
	"}\n"
	"\n"
	"technique Thin\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSThin(v_in);\n"
	"\t}\n"
	"}\n"
	"\n"
	"technique Bridge\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSBridge(v_in);\n"
	"\t}\n"
	"}\n"
	"\n"
	"technique Final\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSFinal(v_in);\n"
	"\t}\n"
	"}\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_texrender_t *tr_full;
	gs_texrender_t *tr_thin;
	gs_texrender_t *tr_bridge;

	gs_eparam_t *p_image, *p_mask, *p_texel, *p_target, *p_out, *p_tol;
	gs_eparam_t *p_fill_lo, *p_gap_step, *p_bridge, *p_smooth_r;
	gs_eparam_t *p_thr, *p_soft, *p_strength, *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance, trust, gap, bridge, smooth_r, thr, soft, strength;
	bool debug;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;
	vec4_from_rgba(&f->target_color, (uint32_t)obs_data_get_int(s, "color") | 0xFF000000u);
	vec4_from_rgba(&f->out_color, (uint32_t)obs_data_get_int(s, "out_color") | 0xFF000000u);
	f->tolerance = (float)obs_data_get_double(s, "tolerance");
	f->trust = (float)obs_data_get_double(s, "trust");
	f->gap = (float)obs_data_get_double(s, "gap");
	f->bridge = (float)obs_data_get_double(s, "bridge");
	f->smooth_r = (float)obs_data_get_double(s, "smooth_r");
	float thickness = (float)obs_data_get_double(s, "thickness");
	f->thr = lerpf(0.95f, 0.35f, thickness); /* fin = seuil haut */
	f->soft = (float)obs_data_get_double(s, "soft");
	f->strength = (float)obs_data_get_double(s, "strength");
	f->debug = obs_data_get_bool(s, "debug");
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
#define P(n) gs_effect_get_param_by_name(f->effect, n)
		f->p_image = P("image");
		f->p_mask = P("mask_tex");
		f->p_texel = P("texel");
		f->p_target = P("target_color");
		f->p_out = P("out_color");
		f->p_tol = P("tolerance");
		f->p_fill_lo = P("fill_lo");
		f->p_gap_step = P("gap_step");
		f->p_bridge = P("bridge");
		f->p_smooth_r = P("smooth_r");
		f->p_thr = P("thr");
		f->p_soft = P("soft");
		f->p_strength = P("strength");
		f->p_debug = P("debug");
#undef P
	}
	bfree(err);
	f->tr_full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_thin = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_bridge = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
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
	if (f->tr_full)
		gs_texrender_destroy(f->tr_full);
	if (f->tr_thin)
		gs_texrender_destroy(f->tr_thin);
	if (f->tr_bridge)
		gs_texrender_destroy(f->tr_bridge);
	obs_leave_graphics();
	bfree(f);
}

static void of_defaults(obs_data_t *s)
{
	/* violet (0xAABBGGRR) : R=200 G=60 B=255 */
	obs_data_set_default_int(s, "color", 0xFFFF3CC8);
	obs_data_set_default_int(s, "out_color", 0xFFFF3CC8);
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
	obs_properties_add_color(p, "color", "Couleur du contour dans le jeu");
	obs_properties_add_float_slider(p, "tolerance", "Tolerance de detection", 0.05, 1.0, 0.01);
	obs_properties_add_float_slider(p, "trust", "Confiance (strict = rejette smokes/utilitaires)", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "gap", "Distance de liaison (px)", 2.0, 24.0, 1.0);
	obs_properties_add_float_slider(p, "bridge", "Force de liaison", 0.0, 1.0, 0.01);
	obs_properties_add_color(p, "out_color", "Couleur du contour affiche");
	obs_properties_add_float_slider(p, "thickness", "Epaisseur (0 = tres fin)", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "smooth_r", "Lissage", 0.5, 2.0, 0.05);
	obs_properties_add_float_slider(p, "soft", "Douceur des bords", 0.02, 0.4, 0.01);
	obs_properties_add_float_slider(p, "strength", "Force globale", 0.0, 1.0, 0.01);
	obs_properties_add_bool(p, "debug", "Afficher le masque (reglage)");
	return p;
}

/* Rend `tech` dans `dst` (dw x dh) en lisant `src`. Retourne false si echec. */
static bool draw_pass(struct outline_filter *f, gs_texrender_t *dst, uint32_t dw, uint32_t dh, gs_texture_t *src,
		      const char *tech)
{
	gs_texrender_reset(dst);
	if (!gs_texrender_begin(dst, dw, dh))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	gs_effect_set_texture(f->p_image, src);
	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(src, 0, dw, dh);
	gs_blend_state_pop();
	gs_texrender_end(dst);
	return true;
}

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;
	struct outline_filter *f = data;

	if (!f->effect || !f->tr_full || !f->tr_thin || !f->tr_bridge) {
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
	uint32_t hw = w / 2 > 0 ? w / 2 : 1;
	uint32_t hh = h / 2 > 0 ? h / 2 : 1;

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	/* Parametres (tolerance et seuil de rejet dependent de la confiance) */
	float tol_eff = f->tolerance * lerpf(1.0f, 0.65f, f->trust);
	float fill_lo = lerpf(0.50f, 0.30f, f->trust);
	float gap_step = f->gap / 12.0f; /* demi-res, 6 pas par cote */
	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)hw, 1.0f / (float)hh);

	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_float(f->p_tol, tol_eff);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_float(f->p_fill_lo, fill_lo);
	gs_effect_set_float(f->p_gap_step, gap_step);
	gs_effect_set_float(f->p_bridge, f->bridge);

	/* Passe 1 : Detect (pleine resolution). Le melange est force a
	 * "copie brute" pour ne pas assombrir l'image d'origine. */
	gs_texrender_reset(f->tr_full);
	if (!gs_texrender_begin(f->tr_full, w, h)) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Detect");
	gs_blend_state_pop();
	gs_texrender_end(f->tr_full);

	gs_texture_t *tex_full = gs_texrender_get_texture(f->tr_full);
	if (!tex_full) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* Passes 2 et 3 : demi-resolution */
	if (!draw_pass(f, f->tr_thin, hw, hh, tex_full, "Thin")) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_texture_t *tex_thin = gs_texrender_get_texture(f->tr_thin);
	if (!tex_thin) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	if (!draw_pass(f, f->tr_bridge, hw, hh, tex_thin, "Bridge")) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_texture_t *tex_bridge = gs_texrender_get_texture(f->tr_bridge);
	if (!tex_bridge) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* Passe 4 : Final (pleine resolution, a l'ecran) */
	gs_effect_set_texture(f->p_image, tex_full);
	gs_effect_set_texture(f->p_mask, tex_bridge);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_float(f->p_smooth_r, f->smooth_r);
	gs_effect_set_float(f->p_thr, f->thr);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Final"))
		gs_draw_sprite(tex_full, 0, w, h);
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
	blog(LOG_INFO, "[outline-smooth] v4 charge");
	return true;
}
