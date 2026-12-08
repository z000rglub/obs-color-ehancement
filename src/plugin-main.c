/*
 * Valorant Outline Smooth v10 - filtre video OBS (GPU, 7 passes)
 *
 * Objectif : a partir de fragments de contour (peu visibles, interrompus,
 * d'epaisseur variable), reconstruire un contour CONTINU et d'epaisseur
 * UNIFORME qui suit la silhouette approximative du personnage, sans
 * memoire temporelle (aucun retard, aucune traine).
 *
 *  1 Detect  (pleine res) : couleur de contour -> masque brut
 *  2 Thin    (demi res)   : rejette les zones pleines (smokes, utilitaires)
 *  3 Bridge  (demi res)   : relie les interruptions le long d'une ligne
 *  4 Blur H  (demi res)   : lissage spatial (stabilise la forme)
 *  5 Blur V  (demi res)
 *  6 Ridge   (demi res)   : ligne centrale -> epaisseur independante du
 *                           trait d'origine (epaules = tete)
 *  7 Final   (pleine res) : epaisseur reglable, bords doux, dessin
 *
 * CORRECTION IMPORTANTE (cause du "plus de video" des v3/v4) :
 * libobs EFFACE tous les parametres du shader a la fin de chaque passe
 * (gs_technique_end). Il faut donc re-appliquer TOUS les parametres
 * avant CHAQUE passe : c'est le role de apply_params().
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
	return "Contour continu et uniforme des personnages (sortie stream uniquement)";
}

static const char *EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform texture2d mask_tex;\n"
	"uniform float2 texel;\n"
	"uniform float2 texel_full;\n"
	"uniform float2 blur_dir;\n"
	"uniform float4 target_color;\n"
	"uniform float4 out_color;\n"
	"uniform float tolerance;\n"
	"uniform float fill_lo;\n"
	"uniform float gap_step;\n"
	"uniform float bridge;\n"
	"uniform float rho;\n"
	"uniform float q0;\n"
	"uniform float cut;\n"
	"uniform float half_w;\n"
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
	"/* Passe 1 (pleine res) : image d'origine dans rgb, masque brut dans alpha */\n"
	"float4 PSDetect(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 o = image.Sample(textureSampler, v_in.uv);\n"
	"\treturn float4(o.rgb, match_color(o.rgb));\n"
	"}\n"
	"\n"
	"/* Passe 2 (demi res) : rejet des zones pleines (smokes, bulles, utilitaires) */\n"
	"float4 PSThin(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat m = image.Sample(textureSampler, v_in.uv).a;\n"
	"\tfloat dens = m;\n"
	"\tfloat d68 = 0.0;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 2.0).a;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 4.0).a;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 6.0).a;\n"
	"\t\tfloat ang2 = ang + 0.2;\n"
	"\t\tfloat2 d2 = float2(cos(ang2), sin(ang2)) * texel;\n"
	"\t\td68 += image.Sample(textureSampler, v_in.uv + d2 * 7.0).a;\n"
	"\t}\n"
	"\tdens = dens / 25.0;\n"
	"\tdens = max(dens, 1.5 * (d68 / 8.0));\n"
	"\tfloat rej = smoothstep(fill_lo, fill_lo + 0.2, dens);\n"
	"\tfloat t = saturate(m * 2.0) * (1.0 - rej);\n"
	"\treturn float4(t, t, t, t);\n"
	"}\n"
	"\n"
	"/* Passe 3 (demi res) : liaison des interruptions le long d'une ligne */\n"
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
	"/* Passe 4 et 5 (demi res) : flou gaussien separable (H puis V) */\n"
	"float4 PSBlur(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat acc = 0.0;\n"
	"\tfloat wsum = 0.0;\n"
	"\tfor (int k = -4; k <= 4; k++) {\n"
	"\t\tfloat fk = (float)k;\n"
	"\t\tfloat w = exp(-(fk * fk) / 5.12);\n"
	"\t\tacc += w * image.Sample(textureSampler, v_in.uv + blur_dir * fk).a;\n"
	"\t\twsum += w;\n"
	"\t}\n"
	"\tfloat b = acc / wsum;\n"
	"\treturn float4(b, b, b, b);\n"
	"}\n"
	"\n"
	"/* Passe 6 (demi res) : ligne centrale (crete) -> trait d'epaisseur uniforme */\n"
	"float4 PSRidge(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat b = image.Sample(textureSampler, v_in.uv).a;\n"
	"\tfloat bmax = b;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"\t\tbmax = max(bmax, image.Sample(textureSampler, v_in.uv + d * rho * 0.5).a);\n"
	"\t\tbmax = max(bmax, image.Sample(textureSampler, v_in.uv + d * rho).a);\n"
	"\t}\n"
	"\tfloat r = saturate((b / (bmax + 0.0001) - q0) / (1.0 - q0));\n"
	"\tr = r * smoothstep(0.10, 0.25, bmax);\n"
	"\treturn float4(r, r, r, r);\n"
	"}\n"
	"\n"
	"/* Passe 7 (pleine res) : epaisseur reglable, bords doux, dessin sur l'image */\n"
	"float4 PSFinal(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 c = image.Sample(textureSampler, v_in.uv);\n"
	"\tfloat lo = cut - soft;\n"
	"\tfloat hi = cut + soft;\n"
	"\tfloat best = smoothstep(lo, hi, mask_tex.Sample(textureSampler, v_in.uv).a);\n"
	"\tfloat reach = half_w + 1.0;\n"
	"\tfor (int k = 0; k < 12; k++) {\n"
	"\t\tfloat ang = (float)k * 0.52359878;\n"
	"\t\tfloat2 dir = float2(cos(ang), sin(ang)) * texel_full;\n"
	"\t\tfor (int j = 1; j <= 3; j++) {\n"
	"\t\t\tfloat rad = reach * (float)j / 3.0;\n"
	"\t\t\tfloat q = mask_tex.Sample(textureSampler, v_in.uv + dir * rad).a;\n"
	"\t\t\tfloat e = saturate(half_w + 1.0 - rad);\n"
	"\t\t\tbest = max(best, smoothstep(lo, hi, q) * e);\n"
	"\t\t}\n"
	"\t}\n"
	"\tif (debug > 0.5)\n"
	"\t\treturn float4(best, best, best, 1.0);\n"
	"\treturn float4(lerp(c.rgb, out_color.rgb, best * strength), 1.0);\n"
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
	"technique Blur\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSBlur(v_in);\n"
	"\t}\n"
	"}\n"
	"\n"
	"technique Ridge\n"
	"{\n"
	"\tpass\n"
	"\t{\n"
	"\t\tvertex_shader = VSDefault(v_in);\n"
	"\t\tpixel_shader = PSRidge(v_in);\n"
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
	gs_texrender_t *tr_full; /* pleine res : image + masque brut */
	gs_texrender_t *tr_a;    /* demi res (ping) */
	gs_texrender_t *tr_b;    /* demi res (pong) */

	gs_eparam_t *p_image, *p_mask;
	gs_eparam_t *p_texel, *p_texel_full, *p_blur_dir;
	gs_eparam_t *p_target, *p_out;
	gs_eparam_t *p_tol, *p_fill_lo, *p_gap_step, *p_bridge;
	gs_eparam_t *p_rho, *p_q0, *p_cut, *p_half_w, *p_soft, *p_strength, *p_debug;

	/* reglages utilisateur */
	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance, trust, gap, bridge, smooth, continuity, thickness, soft, strength;
	bool debug;

	/* valeurs derivees (calculees dans of_update) */
	float tol_eff, fill_lo, gap_step, blur_step, rho, q0, cut, half_w;
};

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;
	vec4_from_rgba(&f->target_color, (uint32_t)obs_data_get_int(s, "color") | 0xFF000000u);
	vec4_from_rgba(&f->out_color, (uint32_t)obs_data_get_int(s, "out_color") | 0xFF000000u);

	f->tolerance = clampf((float)obs_data_get_double(s, "tolerance"), 0.02f, 1.0f);
	f->trust = clampf((float)obs_data_get_double(s, "trust"), 0.0f, 1.0f);
	f->gap = clampf((float)obs_data_get_double(s, "gap"), 1.0f, 32.0f);
	f->bridge = clampf((float)obs_data_get_double(s, "bridge"), 0.0f, 1.0f);
	f->smooth = clampf((float)obs_data_get_double(s, "smooth"), 0.4f, 3.0f);
	f->continuity = clampf((float)obs_data_get_double(s, "continuity"), 0.0f, 1.0f);
	f->thickness = clampf((float)obs_data_get_double(s, "thickness"), 0.0f, 1.0f);
	f->soft = clampf((float)obs_data_get_double(s, "soft"), 0.02f, 0.4f);
	f->strength = clampf((float)obs_data_get_double(s, "strength"), 0.0f, 1.0f);
	f->debug = obs_data_get_bool(s, "debug");

	/* derives */
	f->tol_eff = f->tolerance * lerpf(1.0f, 0.65f, f->trust);
	f->fill_lo = lerpf(0.50f, 0.30f, f->trust);
	f->gap_step = f->gap / 12.0f; /* demi-res, 6 pas par cote */
	f->blur_step = f->smooth / 1.6f;
	if (f->blur_step < 0.25f)
		f->blur_step = 0.25f;
	f->rho = 1.5f * f->smooth + 1.0f;
	f->q0 = lerpf(0.80f, 0.35f, f->continuity);
	f->cut = lerpf(0.45f, 0.20f, f->thickness);
	f->half_w = f->thickness > 0.3f ? (f->thickness - 0.3f) / 0.7f * 3.5f : 0.0f;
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
		f->p_texel_full = P("texel_full");
		f->p_blur_dir = P("blur_dir");
		f->p_target = P("target_color");
		f->p_out = P("out_color");
		f->p_tol = P("tolerance");
		f->p_fill_lo = P("fill_lo");
		f->p_gap_step = P("gap_step");
		f->p_bridge = P("bridge");
		f->p_rho = P("rho");
		f->p_q0 = P("q0");
		f->p_cut = P("cut");
		f->p_half_w = P("half_w");
		f->p_soft = P("soft");
		f->p_strength = P("strength");
		f->p_debug = P("debug");
#undef P
	}
	bfree(err);
	f->tr_full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_a = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_b = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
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
	if (f->tr_a)
		gs_texrender_destroy(f->tr_a);
	if (f->tr_b)
		gs_texrender_destroy(f->tr_b);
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
	obs_data_set_default_double(s, "smooth", 1.0);
	obs_data_set_default_double(s, "continuity", 0.70);
	obs_data_set_default_double(s, "thickness", 0.30);
	obs_data_set_default_double(s, "soft", 0.12);
	obs_data_set_default_double(s, "strength", 1.0);
	obs_data_set_default_bool(s, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur du contour dans le jeu");
	obs_properties_add_float_slider(p, "tolerance", "1 - Tolérance de détection", 0.05, 1.0, 0.01);
	obs_properties_add_float_slider(p, "trust", "2 - Confiance (strict = rejette smokes/utilitaires)", 0.0, 1.0,
					0.01);
	obs_properties_add_float_slider(p, "gap", "3 - Distance de liaison (px)", 2.0, 24.0, 1.0);
	obs_properties_add_float_slider(p, "bridge", "4 - Force de liaison", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "smooth", "5 - Lissage de la forme", 0.4, 3.0, 0.05);
	obs_properties_add_float_slider(p, "continuity", "6 - Continuité du trait", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "thickness", "7 - Épaisseur (0 = très fin)", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "soft", "8 - Douceur des bords", 0.02, 0.4, 0.01);
	obs_properties_add_float_slider(p, "strength", "9 - Force globale", 0.0, 1.0, 0.01);
	obs_properties_add_color(p, "out_color", "Couleur du contour affiché");
	obs_properties_add_bool(p, "debug", "Afficher le masque (réglage)");
	return p;
}

/* Re-applique TOUS les parametres : indispensable avant CHAQUE passe,
 * car libobs les efface a la fin de chaque technique. */
static void apply_params(struct outline_filter *f, const struct vec2 *texel, const struct vec2 *texel_full,
			 const struct vec2 *blur_dir)
{
	gs_effect_set_vec2(f->p_texel, texel);
	gs_effect_set_vec2(f->p_texel_full, texel_full);
	gs_effect_set_vec2(f->p_blur_dir, blur_dir);
	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);
	gs_effect_set_float(f->p_tol, f->tol_eff);
	gs_effect_set_float(f->p_fill_lo, f->fill_lo);
	gs_effect_set_float(f->p_gap_step, f->gap_step);
	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_rho, f->rho);
	gs_effect_set_float(f->p_q0, f->q0);
	gs_effect_set_float(f->p_cut, f->cut);
	gs_effect_set_float(f->p_half_w, f->half_w);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);
}

/* Rend `tech` dans `dst` (dw x dh) en lisant `src`. */
static bool draw_pass(struct outline_filter *f, gs_texrender_t *dst, uint32_t dw, uint32_t dh, gs_texture_t *src,
		      const char *tech, const struct vec2 *texel, const struct vec2 *texel_full,
		      const struct vec2 *blur_dir)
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
	apply_params(f, texel, texel_full, blur_dir);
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

	if (!f->effect || !f->tr_full || !f->tr_a || !f->tr_b || !f->p_image || !f->p_mask) {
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

	struct vec2 texel, texel_full, blur_h, blur_v, zero;
	vec2_set(&texel, 1.0f / (float)hw, 1.0f / (float)hh);
	vec2_set(&texel_full, 1.0f / (float)w, 1.0f / (float)h);
	vec2_set(&blur_h, f->blur_step / (float)hw, 0.0f);
	vec2_set(&blur_v, 0.0f, f->blur_step / (float)hh);
	vec2_zero(&zero);

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	/* Passe 1 : Detect (pleine resolution) */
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
	apply_params(f, &texel, &texel_full, &zero);
	obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Detect");
	gs_blend_state_pop();
	gs_texrender_end(f->tr_full);

	gs_texture_t *tex_full = gs_texrender_get_texture(f->tr_full);
	if (!tex_full) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* Passes 2 a 6 : demi-resolution (ping-pong entre tr_a et tr_b) */
	gs_texture_t *t;
	if (!draw_pass(f, f->tr_a, hw, hh, tex_full, "Thin", &texel, &texel_full, &zero) ||
	    !(t = gs_texrender_get_texture(f->tr_a)))
		goto fail;
	if (!draw_pass(f, f->tr_b, hw, hh, t, "Bridge", &texel, &texel_full, &zero) ||
	    !(t = gs_texrender_get_texture(f->tr_b)))
		goto fail;
	if (!draw_pass(f, f->tr_a, hw, hh, t, "Blur", &texel, &texel_full, &blur_h) ||
	    !(t = gs_texrender_get_texture(f->tr_a)))
		goto fail;
	if (!draw_pass(f, f->tr_b, hw, hh, t, "Blur", &texel, &texel_full, &blur_v) ||
	    !(t = gs_texrender_get_texture(f->tr_b)))
		goto fail;
	if (!draw_pass(f, f->tr_a, hw, hh, t, "Ridge", &texel, &texel_full, &zero) ||
	    !(t = gs_texrender_get_texture(f->tr_a)))
		goto fail;

	/* Passe 7 : Final (pleine resolution, a l'ecran) */
	apply_params(f, &texel, &texel_full, &zero);
	gs_effect_set_texture(f->p_image, tex_full);
	gs_effect_set_texture(f->p_mask, t);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Final"))
		gs_draw_sprite(tex_full, 0, w, h);
	gs_blend_state_pop();
	return;

fail:
	obs_source_skip_video_filter(f->source);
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
	blog(LOG_INFO, "[outline-smooth] v10 charge");
	return true;
}
