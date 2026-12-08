
#include <obs-module.h>
#include <graphics/vec4.h>
#include <graphics/vec2.h>
#include <math.h>
#include <stdint.h>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("you")

const char *obs_module_name(void)
{
	return "Valorant Outline Smooth";
}

const char *obs_module_description(void)
{
	return "Lisse et relie le contour des personnages";
}

/* ============================================================
 * SHADER
 * ============================================================ */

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

	"float match_color(float3 c)\n"
	"{\n"
	"    float d = distance(c, target_color.rgb);\n"
	"    return 1.0 - smoothstep(tolerance * 0.6, tolerance, d);\n"
	"}\n"

	"float4 PSDetect(VertData v_in) : TARGET\n"
	"{\n"
	"    float4 o = image.Sample(textureSampler, v_in.uv);\n"
	"    return float4(o.rgb, match_color(o.rgb));\n"
	"}\n"

	"float4 PSThin(VertData v_in) : TARGET\n"
	"{\n"
	"    float m = image.Sample(textureSampler, v_in.uv).a;\n"
	"    float dens = m;\n"

	"    for (int k = 0; k < 8; k++) {\n"
	"        float ang = (float)k * 0.78539816;\n"
	"        float2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"        dens += image.Sample(textureSampler, v_in.uv + d * 2.0).a;\n"
	"        dens += image.Sample(textureSampler, v_in.uv + d * 4.0).a;\n"
	"        dens += image.Sample(textureSampler, v_in.uv + d * 6.0).a;\n"
	"    }\n"

	"    dens /= 25.0;\n"
	"    float rej = smoothstep(fill_lo, fill_lo + 0.2, dens);\n"
	"    float t = saturate(m * 2.0) * (1.0 - rej);\n"
	"    return float4(t, t, t, t);\n"
	"}\n"

	"float4 PSBridge(VertData v_in) : TARGET\n"
	"{\n"
	"    float t0 = image.Sample(textureSampler, v_in.uv).a;\n"
	"    float best = 0.0;\n"
	"    float bang = 0.0;\n"
	"    float cnt = 0.0;\n"

	"    for (int k = 0; k < 6; k++) {\n"
	"        float ang = (float)k * 0.52359878;\n"
	"        float2 dir = float2(cos(ang), sin(ang)) * texel * gap_step;\n"
	"        float a = 0.0;\n"
	"        float b = 0.0;\n"

	"        for (int i = 1; i <= 6; i++) {\n"
	"            float fi = (float)i;\n"
	"            a = max(a, image.Sample(textureSampler, v_in.uv + dir * fi).a);\n"
	"            b = max(b, image.Sample(textureSampler, v_in.uv - dir * fi).a);\n"
	"        }\n"

	"        float bk = min(a, b);\n"
	"        cnt += bk;\n"

	"        if (bk > best) {\n"
	"            best = bk;\n"
	"            bang = ang;\n"
	"        }\n"
	"    }\n"

	"    float br = best * (1.0 - smoothstep(1.2, 2.2, cnt));\n"
	"    float2 pd = float2(-sin(bang), cos(bang)) * texel;\n"
	"    float perp = 0.0;\n"

	"    perp = max(perp, image.Sample(textureSampler, v_in.uv + pd * 1.5).a);\n"
	"    perp = max(perp, image.Sample(textureSampler, v_in.uv - pd * 1.5).a);\n"
	"    perp = max(perp, image.Sample(textureSampler, v_in.uv + pd * 3.0).a);\n"
	"    perp = max(perp, image.Sample(textureSampler, v_in.uv - pd * 3.0).a);\n"

	"    br *= (1.0 - smoothstep(0.2, 0.6, perp));\n"
	"    float m = max(t0, br * bridge);\n"
	"    return float4(m, m, m, m);\n"
	"}\n"

	"float4 PSFinal(VertData v_in) : TARGET\n"
	"{\n"
	"    float4 c = image.Sample(textureSampler, v_in.uv);\n"
	"    float cov = 0.0;\n"

	"    for (int y = -1; y <= 1; y++) {\n"
	"        for (int x = -1; x <= 1; x++) {\n"
	"            float2 o = float2((float)x, (float)y);\n"
	"            float g = 1.0 - 0.4 * length(o);\n"
	"            float m = mask_tex.Sample(textureSampler, v_in.uv + o * texel * smooth_r).a;\n"
	"            cov = max(cov, g * m);\n"
	"        }\n"
	"    }\n"

	"    float lo = thr - soft;\n"
	"    float hi = min(thr + soft, 1.0);\n"
	"    float a = smoothstep(lo, hi, cov);\n"

	"    if (debug > 0.5)\n"
	"        return float4(a, a, a, 1.0);\n"

	"    return float4(lerp(c.rgb, out_color.rgb, a * strength), 1.0);\n"
	"}\n"

	"technique Detect {\n"
	"    pass {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSDetect(v_in);\n"
	"    }\n"
	"}\n"

	"technique Thin {\n"
	"    pass {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSThin(v_in);\n"
	"    }\n"
	"}\n"

	"technique Bridge {\n"
	"    pass {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSBridge(v_in);\n"
	"    }\n"
	"}\n"

	"technique Final {\n"
	"    pass {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader = PSFinal(v_in);\n"
	"    }\n"
	"}\n";

/* ============================================================
 * FILTER STRUCTURE
 * ============================================================ */

struct outline_filter {
	obs_source_t *source;

	gs_effect_t *effect;

	gs_texrender_t *tr_full;
	gs_texrender_t *tr_thin;
	gs_texrender_t *tr_bridge;

	gs_eparam_t *p_image;
	gs_eparam_t *p_mask;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_target;
	gs_eparam_t *p_out;
	gs_eparam_t *p_tol;

	gs_eparam_t *p_fill_lo;
	gs_eparam_t *p_gap_step;
	gs_eparam_t *p_bridge;
	gs_eparam_t *p_smooth_r;

	gs_eparam_t *p_thr;
	gs_eparam_t *p_soft;
	gs_eparam_t *p_strength;
	gs_eparam_t *p_debug;

	struct vec4 target_color;
	struct vec4 out_color;

	float tolerance;
	float trust;
	float gap;
	float bridge;
	float smooth_r;
	float thr;
	float soft;
	float strength;

	bool debug;
};

/* ============================================================
 * HELPERS
 * ============================================================ */

static float lerpf(float a, float b, float t)
{
	return a + (b - a) * t;
}

static const char *of_get_name(void *unused)
{
	(void)unused;
	return "Valorant Outline Smooth";
}

/* Vérifie que tous les paramètres du shader existent. */

static bool check_effect_params(struct outline_filter *f)
{
#define CHECK_PARAM(p) \
	if (!f->p) { \
		blog(LOG_ERROR, "[outline-smooth] Missing shader parameter: " #p); \
		return false; \
	}

	CHECK_PARAM(p_image);
	CHECK_PARAM(p_mask);
	CHECK_PARAM(p_texel);
	CHECK_PARAM(p_target);
	CHECK_PARAM(p_out);
	CHECK_PARAM(p_tol);
	CHECK_PARAM(p_fill_lo);
	CHECK_PARAM(p_gap_step);
	CHECK_PARAM(p_bridge);
	CHECK_PARAM(p_smooth_r);
	CHECK_PARAM(p_thr);
	CHECK_PARAM(p_soft);
	CHECK_PARAM(p_strength);
	CHECK_PARAM(p_debug);

#undef CHECK_PARAM

	return true;
}

/*
 * IMPORTANT :
 * Tous les paramètres numériques sont initialisés avant chaque
 * technique, car leurs valeurs peuvent être réinitialisées
 * après l'exécution d'une technique OBS.
 */

static void set_shader_params(
	struct outline_filter *f,
	const struct vec2 *texel,
	float fill_lo,
	float gap_step)
{
	gs_effect_set_vec2(f->p_texel, texel);

	gs_effect_set_vec4(f->p_target, &f->target_color);
	gs_effect_set_vec4(f->p_out, &f->out_color);

	gs_effect_set_float(f->p_tol, f->tolerance);

	gs_effect_set_float(f->p_fill_lo, fill_lo);
	gs_effect_set_float(f->p_gap_step, gap_step);

	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_smooth_r, f->smooth_r);

	gs_effect_set_float(f->p_thr, f->thr);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);

	gs_effect_set_float(
		f->p_debug,
		f->debug ? 1.0f : 0.0f);
}

/* ============================================================
 * UPDATE
 * ============================================================ */

static void of_update(void *data, obs_data_t *s)
{
	struct outline_filter *f = data;

	vec4_from_rgba(
		&f->target_color,
		(uint32_t)obs_data_get_int(s, "color") |
			0xFF000000u);

	vec4_from_rgba(
		&f->out_color,
		(uint32_t)obs_data_get_int(s, "out_color") |
			0xFF000000u);

	f->tolerance =
		(float)obs_data_get_double(s, "tolerance");

	f->trust =
		(float)obs_data_get_double(s, "trust");

	f->gap =
		(float)obs_data_get_double(s, "gap");

	f->bridge =
		(float)obs_data_get_double(s, "bridge");

	f->smooth_r =
		(float)obs_data_get_double(s, "smooth_r");

	float thickness =
		(float)obs_data_get_double(s, "thickness");

	f->thr = lerpf(0.95f, 0.35f, thickness);

	f->soft =
		(float)obs_data_get_double(s, "soft");

	f->strength =
		(float)obs_data_get_double(s, "strength");

	f->debug =
		obs_data_get_bool(s, "debug");
}

/* ============================================================
 * CREATE
 * ============================================================ */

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
		blog(LOG_ERROR,
		     "[outline-smooth] Shader error: %s",
		     err ? err : "unknown");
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

		if (!check_effect_params(f)) {
			gs_effect_destroy(f->effect);
			f->effect = NULL;
		}
	}

	bfree(err);

	f->tr_full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_thin = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_bridge = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

	if (!f->tr_full || !f->tr_thin || !f->tr_bridge) {
		blog(LOG_ERROR,
		     "[outline-smooth] Texture allocation failed");
	}

	obs_leave_graphics();

	of_update(f, settings);

	return f;
}

/* ============================================================
 * DESTROY
 * ============================================================ */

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

/* ============================================================
 * DEFAULT SETTINGS
 * ============================================================ */

static void of_defaults(obs_data_t *s)
{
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

/* ============================================================
 * PROPERTIES
 * ============================================================ */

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
		"Confiance (rejette smokes/utilitaires)",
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
		"Epaisseur (0 = tres fin)",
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
		"Afficher le masque (reglage)");

	return p;
}

/* ============================================================
 * DRAW PASS
 * ============================================================ */

static bool draw_pass(
	struct outline_filter *f,
	gs_texrender_t *dst,
	uint32_t dw,
	uint32_t dh,
	gs_texture_t *src,
	const char *tech)
{
	if (!dst || !src)
		return false;

	gs_texrender_reset(dst);

	if (!gs_texrender_begin(dst, dw, dh))
		return false;

	struct vec4 clear;
	vec4_zero(&clear);

	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);

	gs_ortho(
		0.0f, (float)dw,
		0.0f, (float)dh,
		-100.0f, 100.0f);

	gs_blend_state_push();

	gs_blend_function(
		GS_BLEND_ONE,
		GS_BLEND_ZERO);

	/* Image source de cette passe. */
	gs_effect_set_texture(f->p_image, src);

	/*
	 * Toutes les valeurs nécessaires doivent être définies
	 * par l'appelant immédiatement avant cette fonction.
	 */

	while (gs_effect_loop(f->effect, tech)) {
		gs_draw_sprite(src, 0, dw, dh);
	}

	gs_blend_state_pop();

	gs_texrender_end(dst);

	return true;
}

/* ============================================================
 * MAIN RENDER
 * ============================================================ */

static void of_render(void *data, gs_effect_t *unused)
{
	(void)unused;

	struct outline_filter *f = data;

	if (!f->effect ||
	    !f->tr_full ||
	    !f->tr_thin ||
	    !f->tr_bridge) {

		obs_source_skip_video_filter(f->source);
		return;
	}

	obs_source_t *target =
		obs_filter_get_target(f->source);

	if (!target) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	uint32_t w =
		obs_source_get_base_width(target);

	uint32_t h =
		obs_source_get_base_height(target);

	if (!w || !h) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	uint32_t hw = w / 2 > 0 ? w / 2 : 1;
	uint32_t hh = h / 2 > 0 ? h / 2 : 1;

	/* Les texels sont différents selon la résolution. */

	struct vec2 texel_full;
	struct vec2 texel_half;

	vec2_set(
		&texel_full,
		1.0f / (float)w,
		1.0f / (float)h);

	vec2_set(
		&texel_half,
		1.0f / (float)hw,
		1.0f / (float)hh);

	float tol_eff =
		f->tolerance * lerpf(1.0f, 0.65f, f->trust);

	float fill_lo =
		lerpf(0.50f, 0.30f, f->trust);

	float gap_step =
		f->gap / 12.0f;

	/* ========================================================
	 * PASS 1 : DETECT
	 * ======================================================== */

	if (!obs_source_process_filter_begin(
		    f->source,
		    GS_RGBA,
		    OBS_NO_DIRECT_RENDERING)) {
		return;
	}

	/* Valeurs de la passe Detect. */

	f->tolerance = tol_eff;

	set_shader_params(
		f,
		&texel_full,
		fill_lo,
		gap_step);

	gs_texrender_reset(f->tr_full);

	if (!gs_texrender_begin(f->tr_full, w, h)) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	struct vec4 clear;
	vec4_zero(&clear);

	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);

	gs_ortho(
		0.0f, (float)w,
		0.0f, (float)h,
		-100.0f, 100.0f);

	gs_blend_state_push();

	gs_blend_function(
		GS_BLEND_ONE,
		GS_BLEND_ZERO);

	obs_source_process_filter_tech_end(
		f->source,
		f->effect,
		w,
		h,
		"Detect");

	gs_blend_state_pop();

	gs_texrender_end(f->tr_full);

	gs_texture_t *tex_full =
		gs_texrender_get_texture(f->tr_full);

	if (!tex_full) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* ========================================================
	 * PASS 2 : THIN
	 * ======================================================== */

	set_shader_params(
		f,
		&texel_half,
		fill_lo,
		gap_step);

	if (!draw_pass(
		    f,
		    f->tr_thin,
		    hw,
		    hh,
		    tex_full,
		    "Thin")) {

		obs_source_skip_video_filter(f->source);
		return;
	}

	gs_texture_t *tex_thin =
		gs_texrender_get_texture(f->tr_thin);

	if (!tex_thin) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* ========================================================
	 * PASS 3 : BRIDGE
	 * ======================================================== */

	set_shader_params(
		f,
		&texel_half,
		fill_lo,
		gap_step);

	if (!draw_pass(
		    f,
		    f->tr_bridge,
		    hw,
		    hh,
		    tex_thin,
		    "Bridge")) {

		obs_source_skip_video_filter(f->source);
		return;
	}

	gs_texture_t *tex_bridge =
		gs_texrender_get_texture(f->tr_bridge);

	if (!tex_bridge) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	/* ========================================================
	 * PASS 4 : FINAL
	 * ======================================================== */

	gs_effect_set_texture(
		f->p_image,
		tex_full);

	gs_effect_set_texture(
		f->p_mask,
		tex_bridge);

	set_shader_params(
		f,
		&texel_full,
		fill_lo,
		gap_step);

	gs_blend_state_push();

	gs_blend_function(
		GS_BLEND_ONE,
		GS_BLEND_INVSRCALPHA);

	while (gs_effect_loop(f->effect, "Final")) {
		gs_draw_sprite(tex_full, 0, w, h);
	}

	gs_blend_state_pop();
}

/* ============================================================
 * OBS REGISTRATION
 * ============================================================ */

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

	blog(
		LOG_INFO,
		"[outline-smooth] v5 loaded");

	return true;
}
