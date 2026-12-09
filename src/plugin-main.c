/*
 * obs-valorant-outline-smooth
 * OBS Studio video filter : outline propre, continu, epaisseur uniforme
 * uniquement sur la sortie stream/enregistrement (pas d'impact sur le jeu).
 */

#include <obs-module.h>
#include <obs.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <stdio.h>

/* Forward declarations des types graphiques OBS */
struct gs_effect;
struct gs_texture;
struct gs_render_target;
struct gs_eparam;
struct vec4 { float x, y, z, w; };
typedef struct gs_effect gs_effect_t;
typedef struct gs_texture gs_texture_t;
typedef struct gs_render_target gs_render_target_t;
typedef struct gs_eparam gs_eparam_t;

/* Declarations des fonctions graphiques avec signatures OBS reelles */
gs_effect_t *gs_effect_create(const char *vertex, const char *pixel, const char *name);
void gs_effect_destroy(gs_effect_t *effect);
gs_eparam_t *gs_effect_get_param_by_name(gs_effect_t *effect, const char *name);
void gs_effect_set_texture(gs_eparam_t *param, gs_texture_t *texture);
void gs_effect_set_vec4(gs_eparam_t *param, const struct vec4 *val);
void gs_effect_set_float(gs_eparam_t *param, float val);
void gs_effect_draw(gs_effect_t *effect, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
gs_render_target_t *gs_render_target_create(uint32_t w, uint32_t h, int format, int zformat);
void gs_render_target_destroy(gs_render_target_t *rt);
uint32_t gs_render_target_get_width(gs_render_target_t *rt);
uint32_t gs_render_target_get_height(gs_render_target_t *rt);
gs_texture_t *gs_render_target_get_texture(gs_render_target_t *rt);
void gs_render_target_set(gs_render_target_t *rt);

#define GS_RGBA 1
#define GS_ZS_NONE 0

#define PASS_DETECT   0
#define PASS_CLOSE    1
#define PASS_OUTLINE  2
#define PASS_COMPOSITE 3
#define NUM_PASSES    4

struct outline_filter {
	obs_source_t *source;
	gs_effect_t *effect[NUM_PASSES];
	gs_render_target_t *rt_mask;
	gs_render_target_t *rt_closed;
	gs_render_target_t *rt_outline;
	gs_render_target_t *rt_source;
	gs_texture_t *source_tex;
	uint32_t contour_color;
	float    tolerance;
	float    confidence;
	float    link_distance;
	float    link_strength;
	float    thickness;
	float    smoothing;
	bool     show_mask;
};

static void filter_update(void *data, obs_data_t *settings);

static const char *vertex_shader =
"cbuffer PerFrame : register(b0) { float4x4 view_proj; }\n"
"struct VS_IN { float3 pos : POSITION; float2 tex : TEXCOORD0; };\n"
"struct VS_OUT { float4 pos : SV_POSITION; float2 tex : TEXCOORD0; };\n"
"VS_OUT main(VS_IN input) {\n"
"    VS_OUT output;\n"
"    output.pos = mul(float4(input.pos, 1.0f), view_proj);\n"
"    output.tex = input.tex;\n"
"    return output;\n"
"}\n";

static const char *pixel_shader_detect =
"Texture2D sourceTex : register(t0); SamplerState sourceSampler : register(s0);\n"
"cbuffer Params : register(b1) { float4 contourColor; float tolerance; float confidence; float pad; }\n"
"struct PS_OUT { float4 color : SV_Target; };\n"
"float color_dist(float4 a, float4 b) { float dr=a.r-b.r; float dg=a.g-b.g; float db=a.b-b.b; return sqrt(dr*dr+dg*dg+db*db); }\n"
"PS_OUT main(float2 tex : TEXCOORD0) : SV_Target {\n"
"    float4 center = sourceTex.Sample(sourceSampler, tex);\n"
"    float d = color_dist(center, contourColor);\n"
"    bool color_match = (d <= tolerance);\n"
"    float matches = 0.0f;\n"
"    float offsets[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};\n"
"    for (int i = 0; i < 8; i++) {\n"
"        float4 p = sourceTex.Sample(sourceSampler, tex + float2(offsets[i][0], offsets[i][1]));\n"
"        if (color_dist(p, contourColor) <= tolerance) matches += 1.0f;\n"
"    }\n"
"    bool is_thin = (matches <= (6.0f * confidence));\n"
"    PS_OUT out;\n"
"    if (color_match && is_thin)\n"
"        out.color = float4(1.0, 1.0, 1.0, 1.0);\n"
"    else\n"
"        out.color = center;\n"
"    return out;\n"
"}\n";


static const char *pixel_shader_close =
"Texture2D maskTex : register(t0); SamplerState maskSampler : register(s0);\n"
"cbuffer Params : register(b1) { float link_distance; float link_strength; float pad1; float pad2; }\n"
"struct PS_OUT { float4 color : SV_Target; };\n"
"PS_OUT main(float2 tex : TEXCOORD0) : SV_Target {\n"
"    float4 center = maskTex.Sample(maskSampler, tex);\n"
"    float val = center.r;\n"
"    float offsets[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};\n"
"    float link = 0.0f;\n"
"    for (int i = 0; i < 4; i++) {\n"
"        float2 dir = float2(offsets[i][0], offsets[i][1]);\n"
"        float4 a = maskTex.Sample(maskSampler, tex + dir * link_distance);\n"
"        float4 b = maskTex.Sample(maskSampler, tex - dir * link_distance);\n"
"        if (a.r > 0.5f && b.r > 0.5f) link = max(link, link_strength);\n"
"    }\n"
"    PS_OUT out;\n"
"    out.color = float4(max(val, link), max(val, link), max(val, link), 1.0);\n"
"    return out;\n"
"}\n";

static const char *pixel_shader_outline =
"Texture2D maskTex : register(t0); SamplerState maskSampler : register(s0);\n"
"cbuffer Params : register(b1) { float thickness; float smoothing; float pad1; float pad2; }\n"
"struct PS_OUT { float4 color : SV_Target; };\n"
"PS_OUT main(float2 tex : TEXCOORD0) : SV_Target {\n"
"    float4 center = maskTex.Sample(maskSampler, tex);\n"
"    float val = center.r;\n"
"    float min_edge = 1.0;\n"
"    float offsets[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};\n"
"    for (int i = 0; i < 8; i++) {\n"
"        float4 p = maskTex.Sample(maskSampler, tex + float2(offsets[i][0], offsets[i][1]));\n"
"        min_edge = min(min_edge, p.r);\n"
"    }\n"
"    float edge = val * (1.0f - min_edge);\n"
"    edge = smoothstep(0.0f, smoothing, edge);\n"
"    float outline = smoothstep(0.5f - thickness * 0.1f, 0.5f + thickness * 0.1f, val);\n"
"    outline = outline * edge;\n"
"    PS_OUT out;\n"
"    out.color = float4(outline, outline, outline, 1.0);\n"
"    return out;\n"
"}\n";

static const char *pixel_shader_composite =
"Texture2D sourceTex : register(t0); Texture2D outlineTex : register(t1);\n"
"SamplerState sourceSampler : register(s0); SamplerState outlineSampler : register(s1);\n"
"cbuffer Params : register(b1) { float4 contourColor; float thickness; float pad1; float pad2; }\n"
"struct PS_OUT { float4 color : SV_Target; };\n"
"PS_OUT main(float2 tex : TEXCOORD0) : SV_Target {\n"
"    float4 src = sourceTex.Sample(sourceSampler, tex);\n"
"    float4 otl = outlineTex.Sample(outlineSampler, tex);\n"
"    PS_OUT out;\n"
"    if (otl.r > 0.01f) {\n"
"        out.color.rgb = lerp(src.rgb, contourColor.rgb, otl.r);\n"
"        out.color.a = src.a;\n"
"    } else {\n"
"        out.color = src;\n"
"    }\n"
"    return out;\n"
"}\n";

static const char *effect_names[NUM_PASSES] = {
	"detect", "close", "outline", "composite"
};

static const char *pixel_shaders[NUM_PASSES] = {
	pixel_shader_detect,
	pixel_shader_close,
	pixel_shader_outline,
	pixel_shader_composite
};

static obs_properties_t *filter_properties(obs_properties_t *props, void *data)
{
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, "contour_color", "Couleur du contour");
	obs_properties_add_float_slider(p, "tolerance", "Tolerance detection", 0.0f, 255.0f, 1.0f);
	obs_properties_add_float_slider(p, "confidence", "Confiance (rejette smokes)", 0.0f, 1.0f, 0.05f);
	obs_properties_add_float_slider(p, "link_distance", "Distance liaison", 0.0f, 30.0f, 0.5f);
	obs_properties_add_float_slider(p, "link_strength", "Force liaison", 0.0f, 1.0f, 0.05f);
	obs_properties_add_float_slider(p, "thickness", "Epaisseur", 0.0f, 5.0f, 0.1f);
	obs_properties_add_float_slider(p, "smoothing", "Lissage", 0.0f, 1.0f, 0.05f);
	obs_properties_add_bool(p, "show_mask", "Afficher le masque (N&B)");
	return p;
}

static void filter_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "contour_color", 0xFF00FF);
	obs_data_set_default_double(settings, "tolerance", 40.0);
	obs_data_set_default_double(settings, "confidence", 0.60);
	obs_data_set_default_double(settings, "link_distance", 10.0);
	obs_data_set_default_double(settings, "link_strength", 0.75);
	obs_data_set_default_double(settings, "thickness", 0.35);
	obs_data_set_default_double(settings, "smoothing", 0.5);
	obs_data_set_default_bool(settings, "show_mask", false);
}

static void *filter_create(obs_data_t *settings, obs_source_t *source)
{
	struct outline_filter *filter = bzalloc(sizeof(struct outline_filter));
	filter->source = source;
	filter_update(filter, settings);
	return filter;
}

static void filter_destroy(void *data)
{
	struct outline_filter *filter = data;
	if (!filter) return;
	for (int i = 0; i < NUM_PASSES; i++) {
		if (filter->effect[i]) gs_effect_destroy(filter->effect[i]);
	}
	if (filter->rt_mask) gs_render_target_destroy(filter->rt_mask);
	if (filter->rt_closed) gs_render_target_destroy(filter->rt_closed);
	if (filter->rt_outline) gs_render_target_destroy(filter->rt_outline);
	if (filter->rt_source) gs_render_target_destroy(filter->rt_source);
	bfree(filter);
}

static void filter_update(void *data, obs_data_t *settings)
{
	struct outline_filter *filter = data;
	if (!filter) return;
	filter->contour_color = (uint32_t)obs_data_get_double(settings, "contour_color");
	filter->tolerance = (float)obs_data_get_double(settings, "tolerance");
	filter->confidence = (float)obs_data_get_double(settings, "confidence");
	filter->link_distance = (float)obs_data_get_double(settings, "link_distance");
	filter->link_strength = (float)obs_data_get_double(settings, "link_strength");
	filter->thickness = (float)obs_data_get_double(settings, "thickness");
	filter->smoothing = (float)obs_data_get_double(settings, "smoothing");
	filter->show_mask = obs_data_get_bool(settings, "show_mask");
	for (int i = 0; i < NUM_PASSES; i++) {
		if (filter->effect[i]) gs_effect_destroy(filter->effect[i]);
		filter->effect[i] = NULL;
	}
	for (int i = 0; i < NUM_PASSES; i++) {
		char name[32];
		snprintf(name, sizeof(name), "outline_pass_%d", i);
		gs_effect_t *eff = gs_effect_create(vertex_shader, pixel_shaders[i], name);
		if (!eff) blog(LOG_WARNING, "[outline-smooth] echec creation effet %d", i);
		filter->effect[i] = eff;
	}
	if (filter->rt_mask) gs_render_target_destroy(filter->rt_mask);
	if (filter->rt_closed) gs_render_target_destroy(filter->rt_closed);
	if (filter->rt_outline) gs_render_target_destroy(filter->rt_outline);
	if (filter->rt_source) gs_render_target_destroy(filter->rt_source);
	obs_source_t *parent = obs_filter_get_parent(filter->source);
	uint32_t w = parent ? obs_source_get_width(parent) : 1920;
	uint32_t h = parent ? obs_source_get_height(parent) : 1080;
	if (w == 0 || h == 0) { w = 1920; h = 1080; }
	filter->rt_mask = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
	filter->rt_closed = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
	filter->rt_outline = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
	filter->rt_source = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
}

static void filter_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct outline_filter *filter = data;
	if (!filter) return;

	obs_source_t *parent = obs_filter_get_parent(filter->source);
	if (!parent || obs_source_removed(parent)) return;

	uint32_t w = obs_source_get_width(parent);
	uint32_t h = obs_source_get_height(parent);
	if (!w || !h) return;

	if (filter->rt_mask && (gs_render_target_get_width(filter->rt_mask) != w ||
		gs_render_target_get_height(filter->rt_mask) != h)) {
		gs_render_target_destroy(filter->rt_mask);
		gs_render_target_destroy(filter->rt_closed);
		gs_render_target_destroy(filter->rt_outline);
		gs_render_target_destroy(filter->rt_source);
		filter->rt_mask = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
		filter->rt_closed = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
		filter->rt_outline = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
		filter->rt_source = gs_render_target_create(w, h, GS_RGBA, GS_ZS_NONE);
	}

	/* Copie la source parent dans rt_source */
	gs_render_target_set(filter->rt_source);
	obs_source_video_render(parent);
	gs_render_target_set(NULL);
	filter->source_tex = gs_render_target_get_texture(filter->rt_source);

	/* Couleur du contour en vec4 */
	struct vec4 cc;
	cc.x = (float)((filter->contour_color >> 16) & 0xFF) / 255.0f;
	cc.y = (float)((filter->contour_color >> 8) & 0xFF) / 255.0f;
	cc.z = (float)(filter->contour_color & 0xFF) / 255.0f;
	cc.w = 1.0f;

	/* --- Passe 1 : Detection --- */
	gs_effect_t *eff = filter->effect[PASS_DETECT];
	if (eff) {
		gs_eparam_t *p = gs_effect_get_param_by_name(eff, "sourceTex");
		gs_effect_set_texture(p, filter->source_tex);
		p = gs_effect_get_param_by_name(eff, "contourColor");
		gs_effect_set_vec4(p, &cc);
		p = gs_effect_get_param_by_name(eff, "tolerance");
		gs_effect_set_float(p, filter->tolerance);
		p = gs_effect_get_param_by_name(eff, "confidence");
		gs_effect_set_float(p, filter->confidence);
		gs_render_target_set(filter->rt_mask);
		gs_effect_draw(eff, 0, 0, w, h);
		gs_render_target_set(NULL);
	}

	/* --- Passe 2 : Fermeture des trous --- */
	eff = filter->effect[PASS_CLOSE];
	if (eff) {
		gs_eparam_t *p = gs_effect_get_param_by_name(eff, "maskTex");
		gs_effect_set_texture(p, gs_render_target_get_texture(filter->rt_mask));
		p = gs_effect_get_param_by_name(eff, "link_distance");
		gs_effect_set_float(p, filter->link_distance);
		p = gs_effect_get_param_by_name(eff, "link_strength");
		gs_effect_set_float(p, filter->link_strength);
		gs_render_target_set(filter->rt_closed);
		gs_effect_draw(eff, 0, 0, w, h);
		gs_render_target_set(NULL);
	}

	/* --- Passe 3 : Contour uniforme --- */
	eff = filter->effect[PASS_OUTLINE];
	if (eff) {
		gs_eparam_t *p = gs_effect_get_param_by_name(eff, "maskTex");
		gs_effect_set_texture(p, gs_render_target_get_texture(filter->rt_closed));
		p = gs_effect_get_param_by_name(eff, "thickness");
		gs_effect_set_float(p, filter->thickness);
		p = gs_effect_get_param_by_name(eff, "smoothing");
		gs_effect_set_float(p, filter->smoothing);
		gs_render_target_set(filter->rt_outline);
		gs_effect_draw(eff, 0, 0, w, h);
		gs_render_target_set(NULL);
	}

	/* --- Passe 4 : Composite sur l'original --- */
	eff = filter->effect[PASS_COMPOSITE];
	if (eff) {
		gs_eparam_t *p = gs_effect_get_param_by_name(eff, "sourceTex");
		gs_effect_set_texture(p, filter->source_tex);
		p = gs_effect_get_param_by_name(eff, "outlineTex");
		gs_effect_set_texture(p, gs_render_target_get_texture(filter->rt_outline));
		p = gs_effect_get_param_by_name(eff, "contourColor");
		gs_effect_set_vec4(p, &cc);
		p = gs_effect_get_param_by_name(eff, "thickness");
		gs_effect_set_float(p, filter->thickness);
		gs_effect_draw(eff, 0, 0, w, h);
	}
}

static const char *filter_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Valorant Outline Smooth";
}

static struct obs_source_info filter_info = {
	.id = "obs_outline_smooth",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = filter_get_name,
	.create = filter_create,
	.destroy = filter_destroy,
	.update = filter_update,
	.video_render = filter_render,
	.get_properties = filter_properties,
	.get_defaults = filter_defaults,
};

bool obs_module_load(void)
{
	obs_register_source(&filter_info);
	blog(LOG_INFO, "[outline-smooth] v10 charge");
	return true;
}
