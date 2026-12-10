/*
 * Valorant Outline Smooth v11 - filtre video OBS (GPU)
 *
 * Calibre sur de VRAIES images Valorant : le contour ennemi est un trait
 * d'environ 1 pixel, souvent SOMBRE (violet fonce), interrompu par endroits.
 *
 *  Detect  (pleine res) : detection par TEINTE (independante de la luminosite)
 *  Pool    (demi res)   : reduction x2 (moyenne + maximum)
 *  Trust   (demi res)   : repere les zones PLEINES (smokes, bulles)
 *  RejDil  (demi res)   : etend la zone rejetee (bord flou des smokes)
 *  Grad/JBox (demi res) : orientation de chaque trait
 *  Bridge  (demi res)   : relie les interruptions, uniquement entre morceaux
 *                         ALIGNES (jamais entre deux traits paralleles)
 *  BlurH/BlurV (pleine) : lissage spatial de la forme (aucune memoire
 *                         temporelle : aucun retard, aucune traine)
 *  Ridge   (pleine res) : ligne centrale -> epaisseur uniforme
 *  Final   (pleine res) : epaisseur reglable, bords doux, dessin
 *
 * IMPORTANT (cause du "plus de video" des v3/v4) : libobs EFFACE tous les
 * parametres du shader a la fin de chaque passe. apply_params() les
 * re-applique donc avant CHAQUE passe.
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
	"uniform float lum_min;\n"
	"uniform float fill_lo;\n"
	"uniform float gap_step;\n"
	"uniform float bridge;\n"
	"uniform float gain;\n"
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
	"/* 1 - Detection par TEINTE (independante de la luminosite) : retrouve aussi\n"
	" * les parties sombres du contour. Image d'origine dans rgb, masque dans a. */\n"
	"float4 PSDetect(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 o = image.Sample(textureSampler, v_in.uv);\n"
	"\tfloat mx = max(o.r, max(o.g, o.b)) + 0.0001;\n"
	"\tfloat3 n = o.rgb / mx;\n"
	"\tfloat tmx = max(target_color.r, max(target_color.g, target_color.b)) + 0.0001;\n"
	"\tfloat3 tn = target_color.rgb / tmx;\n"
	"\tfloat d = distance(n, tn);\n"
	"\tfloat m = (1.0 - smoothstep(tolerance * 0.5, tolerance, d)) * smoothstep(lum_min, lum_min + 0.18, mx);\n"
	"\treturn float4(o.rgb, m);\n"
	"}\n"
	"\n"
	"/* 2 - Reduction x2 : moyenne (r) et maximum (g) de 2x2 pixels */\n"
	"float4 PSPool(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat2 o = texel_full * 0.5;\n"
	"\tfloat a0 = image.Sample(textureSampler, v_in.uv + float2(-o.x, -o.y)).a;\n"
	"\tfloat a1 = image.Sample(textureSampler, v_in.uv + float2(o.x, -o.y)).a;\n"
	"\tfloat a2 = image.Sample(textureSampler, v_in.uv + float2(-o.x, o.y)).a;\n"
	"\tfloat a3 = image.Sample(textureSampler, v_in.uv + float2(o.x, o.y)).a;\n"
	"\tfloat avg = (a0 + a1 + a2 + a3) * 0.25;\n"
	"\tfloat mxv = max(max(a0, a1), max(a2, a3));\n"
	"\treturn float4(avg, mxv, 0.0, 0.0);\n"
	"}\n"
	"\n"
	"/* 3 - Zones PLEINES (smokes, bulles) : densite locale elevee */\n"
	"float4 PSTrust(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat dens = image.Sample(textureSampler, v_in.uv).r;\n"
	"\tfloat d68 = 0.0;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 2.0).r;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 4.0).r;\n"
	"\t\tdens += image.Sample(textureSampler, v_in.uv + d * 6.0).r;\n"
	"\t\tfloat ang2 = ang + 0.2;\n"
	"\t\tfloat2 d2 = float2(cos(ang2), sin(ang2)) * texel;\n"
	"\t\td68 += image.Sample(textureSampler, v_in.uv + d2 * 7.0).r;\n"
	"\t}\n"
	"\tdens = max(dens / 25.0, 1.5 * (d68 / 8.0));\n"
	"\tfloat rej = smoothstep(fill_lo, fill_lo + 0.2, dens);\n"
	"\treturn float4(rej, 0.0, 0.0, 0.0);\n"
	"}\n"
	"\n"
	"/* 4 - Etend la zone rejetee (bord flou des smokes) et applique le rejet */\n"
	"float4 PSRejDil(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat rej = mask_tex.Sample(textureSampler, v_in.uv).r;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel;\n"
	"\t\trej = max(rej, mask_tex.Sample(textureSampler, v_in.uv + d * 3.0).r);\n"
	"\t\trej = max(rej, mask_tex.Sample(textureSampler, v_in.uv + d * 6.0).r);\n"
	"\t}\n"
	"\tfloat mxv = image.Sample(textureSampler, v_in.uv).g;\n"
	"\tfloat t = mxv * (1.0 - rej);\n"
	"\treturn float4(t, rej, 0.0, 0.0);\n"
	"}\n"
	"\n"
	"/* 5 - Gradient du trait (pour connaitre son orientation) */\n"
	"float4 PSGrad(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat t = image.Sample(textureSampler, v_in.uv).r;\n"
	"\tfloat gx = (image.Sample(textureSampler, v_in.uv + float2(texel.x, 0.0)).r -\n"
	"\t\t    image.Sample(textureSampler, v_in.uv - float2(texel.x, 0.0)).r) * 0.5;\n"
	"\tfloat gy = (image.Sample(textureSampler, v_in.uv + float2(0.0, texel.y)).r -\n"
	"\t\t    image.Sample(textureSampler, v_in.uv - float2(0.0, texel.y)).r) * 0.5;\n"
	"\treturn float4(gx * gx, gy * gy, gx * gy, t);\n"
	"}\n"
	"\n"
	"/* 6 - Lissage 3x3 du tenseur d'orientation */\n"
	"float4 PSJBox(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat3 acc = float3(0.0, 0.0, 0.0);\n"
	"\tfor (int y = -1; y <= 1; y++) {\n"
	"\t\tfor (int x = -1; x <= 1; x++) {\n"
	"\t\t\tfloat2 o = float2((float)x, (float)y) * texel;\n"
	"\t\t\tacc += image.Sample(textureSampler, v_in.uv + o).rgb;\n"
	"\t\t}\n"
	"\t}\n"
	"\tfloat t = image.Sample(textureSampler, v_in.uv).a;\n"
	"\treturn float4(acc / 9.0, t);\n"
	"}\n"
	"\n"
	"float align_w(float3 j, float c2a, float s2a)\n"
	"{\n"
	"\tfloat tr = j.x + j.y + 0.000001;\n"
	"\tfloat c2 = -(j.x - j.y) / tr;\n"
	"\tfloat s2 = -2.0 * j.z / tr;\n"
	"\tfloat al = 0.5 * (1.0 + c2 * c2a + s2 * s2a);\n"
	"\treturn smoothstep(0.72, 0.92, al);\n"
	"}\n"
	"\n"
	"/* 7 - Liaison des interruptions : uniquement entre morceaux ALIGNES\n"
	" * (dans le prolongement l'un de l'autre), jamais entre deux traits paralleles */\n"
	"float4 PSBridge(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat best = 0.0;\n"
	"\tfor (int k = 0; k < 6; k++) {\n"
	"\t\tfloat ang = (float)k * 0.52359878;\n"
	"\t\tfloat2 dir = float2(cos(ang), sin(ang)) * texel * gap_step;\n"
	"\t\tfloat c2a = cos(2.0 * ang);\n"
	"\t\tfloat s2a = sin(2.0 * ang);\n"
	"\t\tfloat a = 0.0;\n"
	"\t\tfloat b = 0.0;\n"
	"\t\tfor (int i = 1; i <= 6; i++) {\n"
	"\t\t\tfloat fi = (float)i;\n"
	"\t\t\tfloat4 p = image.Sample(textureSampler, v_in.uv + dir * fi);\n"
	"\t\t\tfloat4 q = image.Sample(textureSampler, v_in.uv - dir * fi);\n"
	"\t\t\ta = max(a, p.a * align_w(p.rgb, c2a, s2a));\n"
	"\t\t\tb = max(b, q.a * align_w(q.rgb, c2a, s2a));\n"
	"\t\t}\n"
	"\t\tbest = max(best, min(a, b));\n"
	"\t}\n"
	"\tfloat rej = mask_tex.Sample(textureSampler, v_in.uv).g;\n"
	"\treturn float4(best * bridge, rej, 0.0, 0.0);\n"
	"}\n"
	"\n"
	"/* 8 et 9 - Flou gaussien separable (pleine res). La premiere passe\n"
	" * recompose le masque : trait detecte (hors zones rejetees) + liaisons. */\n"
	"float4 PSBlurH(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat acc = 0.0;\n"
	"\tfloat wsum = 0.0;\n"
	"\tfor (int k = -4; k <= 4; k++) {\n"
	"\t\tfloat fk = (float)k;\n"
	"\t\tfloat2 uv2 = v_in.uv + blur_dir * fk;\n"
	"\t\tfloat m0 = image.Sample(textureSampler, uv2).a;\n"
	"\t\tfloat4 bb = mask_tex.Sample(textureSampler, uv2);\n"
	"\t\tfloat m = max(m0 * (1.0 - bb.g), bb.r);\n"
	"\t\tfloat w = exp(-(fk * fk) / 5.12);\n"
	"\t\tacc += w * m;\n"
	"\t\twsum += w;\n"
	"\t}\n"
	"\tfloat b = acc / wsum;\n"
	"\treturn float4(b, b, b, b);\n"
	"}\n"
	"\n"
	"float4 PSBlurV(VertData v_in) : TARGET\n"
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
	"/* 10 - Ligne centrale du trait : epaisseur independante du trait d'origine */\n"
	"float4 PSRidge(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat b = min(image.Sample(textureSampler, v_in.uv).a * gain, 1.5);\n"
	"\tfloat bmax = b;\n"
	"\tfor (int k = 0; k < 8; k++) {\n"
	"\t\tfloat ang = (float)k * 0.78539816;\n"
	"\t\tfloat2 d = float2(cos(ang), sin(ang)) * texel_full;\n"
	"\t\tbmax = max(bmax, min(image.Sample(textureSampler, v_in.uv + d * rho * 0.5).a * gain, 1.5));\n"
	"\t\tbmax = max(bmax, min(image.Sample(textureSampler, v_in.uv + d * rho).a * gain, 1.5));\n"
	"\t}\n"
	"\tfloat r = saturate((b / (bmax + 0.0001) - q0) / (1.0 - q0));\n"
	"\tr = r * smoothstep(0.12, 0.30, bmax);\n"
	"\treturn float4(r, r, r, r);\n"
	"}\n"
	"\n"
	"/* 11 - Epaisseur reglable, bords doux, dessin sur l'image d'origine */\n"
	"float4 PSFinal(VertData v_in) : TARGET\n"
	"{\n"
	"\tfloat4 c = image.Sample(textureSampler, v_in.uv);\n"
	"\tfloat lo = cut - soft;\n"
	"\tfloat hi = cut + soft;\n"
	"\tfloat best = smoothstep(lo, hi, mask_tex.Sample(textureSampler, v_in.uv).a);\n"
	"\tfloat aa = 0.6;\n"
	"\tfloat reach = half_w + aa;\n"
	"\tfor (int k = 0; k < 12; k++) {\n"
	"\t\tfloat ang = (float)k * 0.52359878;\n"
	"\t\tfloat2 dir = float2(cos(ang), sin(ang)) * texel_full;\n"
	"\t\tfor (int j = 1; j <= 3; j++) {\n"
	"\t\t\tfloat rad = reach * (float)j / 3.0;\n"
	"\t\t\tfloat q = mask_tex.Sample(textureSampler, v_in.uv + dir * rad).a;\n"
	"\t\t\tfloat e = saturate((half_w + aa - rad) / aa);\n"
	"\t\t\tbest = max(best, smoothstep(lo, hi, q) * e);\n"
	"\t\t}\n"
	"\t}\n"
	"\tif (debug > 0.5)\n"
	"\t\treturn float4(best, best, best, 1.0);\n"
	"\treturn float4(lerp(c.rgb, out_color.rgb, best * strength), 1.0);\n"
	"}\n"
	"\n"
	"technique Detect { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSDetect(v_in); } }\n"
	"technique Pool { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSPool(v_in); } }\n"
	"technique Trust { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSTrust(v_in); } }\n"
	"technique RejDil { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSRejDil(v_in); } }\n"
	"technique Grad { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSGrad(v_in); } }\n"
	"technique JBox { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSJBox(v_in); } }\n"
	"technique Bridge { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBridge(v_in); } }\n"
	"technique BlurH { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBlurH(v_in); } }\n"
	"technique BlurV { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBlurV(v_in); } }\n"
	"technique Ridge { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSRidge(v_in); } }\n"
	"technique Final { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSFinal(v_in); } }\n";

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_texrender_t *tr_full; /* pleine res 8 bits : image + masque brut */
	gs_texrender_t *tr_h1, *tr_h2, *tr_h3; /* demi res 16F */
	gs_texrender_t *tr_f1, *tr_f2;         /* pleine res 16F */

	gs_eparam_t *p_image, *p_mask;
	gs_eparam_t *p_texel, *p_texel_full, *p_blur_dir;
	gs_eparam_t *p_target, *p_out;
	gs_eparam_t *p_tol, *p_lum, *p_fill_lo, *p_gap_step, *p_bridge;
	gs_eparam_t *p_gain, *p_rho, *p_q0, *p_cut, *p_half_w, *p_soft, *p_strength, *p_debug;

	/* reglages utilisateur */
	struct vec4 target_color;
	struct vec4 out_color;
	float tolerance, lum_min, trust, gap, bridge, sigma, continuity, finesse, extra, soft, strength;
	bool debug;

	/* valeurs derivees (calculees dans of_update) */
	float fill_lo, gap_step, blur_step, gain, rho, q0, cut, half_w;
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
	f->lum_min = clampf((float)obs_data_get_double(s, "lum_min"), 0.0f, 0.6f);
	f->trust = clampf((float)obs_data_get_double(s, "trust"), 0.0f, 1.0f);
	f->gap = clampf((float)obs_data_get_double(s, "gap"), 0.0f, 40.0f);
	f->bridge = clampf((float)obs_data_get_double(s, "bridge"), 0.0f, 1.0f);
	f->sigma = clampf((float)obs_data_get_double(s, "sigma"), 0.3f, 4.0f);
	f->continuity = clampf((float)obs_data_get_double(s, "continuity"), 0.0f, 1.0f);
	f->finesse = clampf((float)obs_data_get_double(s, "finesse"), 0.0f, 1.0f);
	f->extra = clampf((float)obs_data_get_double(s, "extra"), 0.0f, 12.0f);
	f->soft = clampf((float)obs_data_get_double(s, "soft"), 0.01f, 0.5f);
	f->strength = clampf((float)obs_data_get_double(s, "strength"), 0.0f, 1.0f);
	f->debug = obs_data_get_bool(s, "debug");

	/* derives */
	f->fill_lo = lerpf(0.70f, 0.40f, f->trust);
	f->gap_step = f->gap / 12.0f; /* demi-res, 6 pas par cote */
	f->blur_step = f->sigma / 1.6f;
	f->gain = f->sigma * 2.5f > 1.0f ? f->sigma * 2.5f : 1.0f;
	f->rho = 1.5f * f->sigma + 1.0f;
	f->q0 = lerpf(0.80f, 0.35f, f->continuity);
	f->cut = lerpf(0.25f, 0.75f, f->finesse);
	f->half_w = f->extra * 0.5f;
	if (f->gap < 0.5f)
		f->bridge = 0.0f;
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
		f->p_lum = P("lum_min");
		f->p_fill_lo = P("fill_lo");
		f->p_gap_step = P("gap_step");
		f->p_bridge = P("bridge");
		f->p_gain = P("gain");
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
	f->tr_h1 = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_h2 = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_h3 = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_f1 = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_f2 = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	obs_leave_graphics();

	of_update(f, settings);
	return f;
}

static void destroy_tr(gs_texrender_t *t)
{
	if (t)
		gs_texrender_destroy(t);
}

static void of_destroy(void *data)
{
	struct outline_filter *f = data;
	obs_enter_graphics();
	if (f->effect)
		gs_effect_destroy(f->effect);
	destroy_tr(f->tr_full);
	destroy_tr(f->tr_h1);
	destroy_tr(f->tr_h2);
	destroy_tr(f->tr_h3);
	destroy_tr(f->tr_f1);
	destroy_tr(f->tr_f2);
	obs_leave_graphics();
	bfree(f);
}

static void of_defaults(obs_data_t *s)
{
	/* violet (0xAABBGGRR) : R=200 G=60 B=255 */
	obs_data_set_default_int(s, "color", 0xFFFF3CC8);
	obs_data_set_default_int(s, "out_color", 0xFFFF3CC8);
	obs_data_set_default_double(s, "tolerance", 0.35);
	obs_data_set_default_double(s, "lum_min", 0.10);
	obs_data_set_default_double(s, "trust", 0.75);
	obs_data_set_default_double(s, "gap", 14.0);
	obs_data_set_default_double(s, "bridge", 1.0);
	obs_data_set_default_double(s, "sigma", 0.70);
	obs_data_set_default_double(s, "continuity", 0.70);
	obs_data_set_default_double(s, "finesse", 0.55);
	obs_data_set_default_double(s, "extra", 0.0);
	obs_data_set_default_double(s, "soft", 0.12);
	obs_data_set_default_double(s, "strength", 1.0);
	obs_data_set_default_bool(s, "debug", false);
}

static obs_properties_t *of_properties(void *data)
{
	(void)data;
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "color", "Couleur du contour dans le jeu");
	obs_properties_add_float_slider(p, "tolerance", "1 - Tolérance de teinte", 0.02, 1.0, 0.005);
	obs_properties_add_float_slider(p, "lum_min", "2 - Luminosité minimale détectée", 0.0, 0.6, 0.005);
	obs_properties_add_float_slider(p, "trust", "3 - Confiance (haut = rejette smokes/utilitaires)", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "gap", "4 - Distance de liaison (px, 0 = off)", 0.0, 40.0, 0.5);
	obs_properties_add_float_slider(p, "bridge", "5 - Force de liaison", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "sigma", "6 - Lissage de la forme (px)", 0.3, 4.0, 0.01);
	obs_properties_add_float_slider(p, "continuity", "7 - Continuité du trait", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "finesse", "8 - Finesse du trait (haut = plus fin)", 0.0, 1.0, 0.005);
	obs_properties_add_float_slider(p, "extra", "9 - Épaisseur ajoutée (px)", 0.0, 12.0, 0.1);
	obs_properties_add_float_slider(p, "soft", "10 - Douceur des bords", 0.01, 0.5, 0.005);
	obs_properties_add_float_slider(p, "strength", "11 - Force globale", 0.0, 1.0, 0.005);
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
	gs_effect_set_float(f->p_tol, f->tolerance);
	gs_effect_set_float(f->p_lum, f->lum_min);
	gs_effect_set_float(f->p_fill_lo, f->fill_lo);
	gs_effect_set_float(f->p_gap_step, f->gap_step);
	gs_effect_set_float(f->p_bridge, f->bridge);
	gs_effect_set_float(f->p_gain, f->gain);
	gs_effect_set_float(f->p_rho, f->rho);
	gs_effect_set_float(f->p_q0, f->q0);
	gs_effect_set_float(f->p_cut, f->cut);
	gs_effect_set_float(f->p_half_w, f->half_w);
	gs_effect_set_float(f->p_soft, f->soft);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_debug, f->debug ? 1.0f : 0.0f);
}

struct dims {
	uint32_t w, h, hw, hh;
	struct vec2 texel, texel_full, zero;
};

/* Rend `tech` dans `dst` (dw x dh) en lisant `src` (et `src2` si non nul). */
static bool draw_pass(struct outline_filter *f, gs_texrender_t *dst, uint32_t dw, uint32_t dh, gs_texture_t *src,
		      gs_texture_t *src2, const char *tech, const struct dims *d, const struct vec2 *blur_dir)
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
	apply_params(f, &d->texel, &d->texel_full, blur_dir);
	gs_effect_set_texture(f->p_image, src);
	if (src2)
		gs_effect_set_texture(f->p_mask, src2);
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

	if (!f->effect || !f->tr_full || !f->tr_h1 || !f->tr_h2 || !f->tr_h3 || !f->tr_f1 || !f->tr_f2 ||
	    !f->p_image || !f->p_mask) {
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

	struct dims d;
	d.w = w;
	d.h = h;
	d.hw = w / 2 > 0 ? w / 2 : 1;
	d.hh = h / 2 > 0 ? h / 2 : 1;
	vec2_set(&d.texel, 1.0f / (float)d.hw, 1.0f / (float)d.hh);
	vec2_set(&d.texel_full, 1.0f / (float)w, 1.0f / (float)h);
	vec2_zero(&d.zero);
	struct vec2 blur_h, blur_v;
	vec2_set(&blur_h, f->blur_step / (float)w, 0.0f);
	vec2_set(&blur_v, 0.0f, f->blur_step / (float)h);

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
	apply_params(f, &d.texel, &d.texel_full, &d.zero);
	obs_source_process_filter_tech_end(f->source, f->effect, w, h, "Detect");
	gs_blend_state_pop();
	gs_texrender_end(f->tr_full);

	gs_texture_t *full = gs_texrender_get_texture(f->tr_full);
	if (!full)
		goto fail;

	gs_texture_t *t1, *t2, *t3, *tf1, *tf2;

	/* Demi-resolution */
	if (!draw_pass(f, f->tr_h1, d.hw, d.hh, full, NULL, "Pool", &d, &d.zero) ||
	    !(t1 = gs_texrender_get_texture(f->tr_h1)))
		goto fail;
	if (!draw_pass(f, f->tr_h2, d.hw, d.hh, t1, NULL, "Trust", &d, &d.zero) ||
	    !(t2 = gs_texrender_get_texture(f->tr_h2)))
		goto fail;
	if (!draw_pass(f, f->tr_h3, d.hw, d.hh, t1, t2, "RejDil", &d, &d.zero) ||
	    !(t3 = gs_texrender_get_texture(f->tr_h3)))
		goto fail;
	if (!draw_pass(f, f->tr_h2, d.hw, d.hh, t3, NULL, "Grad", &d, &d.zero) ||
	    !(t2 = gs_texrender_get_texture(f->tr_h2)))
		goto fail;
	if (!draw_pass(f, f->tr_h1, d.hw, d.hh, t2, NULL, "JBox", &d, &d.zero) ||
	    !(t1 = gs_texrender_get_texture(f->tr_h1)))
		goto fail;
	if (!draw_pass(f, f->tr_h2, d.hw, d.hh, t1, t3, "Bridge", &d, &d.zero) ||
	    !(t2 = gs_texrender_get_texture(f->tr_h2)))
		goto fail;

	/* Pleine resolution */
	if (!draw_pass(f, f->tr_f1, w, h, full, t2, "BlurH", &d, &blur_h) ||
	    !(tf1 = gs_texrender_get_texture(f->tr_f1)))
		goto fail;
	if (!draw_pass(f, f->tr_f2, w, h, tf1, NULL, "BlurV", &d, &blur_v) ||
	    !(tf2 = gs_texrender_get_texture(f->tr_f2)))
		goto fail;
	if (!draw_pass(f, f->tr_f1, w, h, tf2, NULL, "Ridge", &d, &d.zero) ||
	    !(tf1 = gs_texrender_get_texture(f->tr_f1)))
		goto fail;

	/* Passe finale (a l'ecran) */
	apply_params(f, &d.texel, &d.texel_full, &d.zero);
	gs_effect_set_texture(f->p_image, full);
	gs_effect_set_texture(f->p_mask, tf1);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Final"))
		gs_draw_sprite(full, 0, w, h);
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
	blog(LOG_INFO, "[outline-smooth] v11 charge");
	return true;
}
