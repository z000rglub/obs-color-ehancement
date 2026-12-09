#include <obs.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <math.h>

struct outline_data {
    obs_source_t *source;
    obs_weak_source_t *weak_source;
    
    float target_r, target_g, target_b;
    float tolerance;
    float confidence;
    float link_dist;
    float thickness;
    float smoothness;
    bool mask_mode;
};

static const char *outline_name = "Valorant Outline Smooth";

static void outline_update(void *data, obs_data_t *settings)
{
    struct outline_data *filter = data;
    filter->target_r = (float)obs_data_get_double(settings, "target_r");
    filter->target_g = (float)obs_data_get_double(settings, "target_g");
    filter->target_b = (float)obs_data_get_double(settings, "target_b");
    filter->tolerance = (float)obs_data_get_double(settings, "tolerance");
    filter->confidence = (float)obs_data_get_double(settings, "confidence");
    filter->link_dist = (float)obs_data_get_double(settings, "link_dist");
    filter->thickness = (float)obs_data_get_double(settings, "thickness");
    filter->smoothness = (float)obs_data_get_double(settings, "smoothness");
    filter->mask_mode = obs_data_get_bool(settings, "mask_mode");
}

static obs_properties_t *outline_properties(void *data)
{
    obs_properties_t *ppts = obs_properties_create();
    struct outline_data *filter = (struct outline_data *)data;
    
    obs_properties_add_color(ppts, "target_rgb", "Couleur de contour ennemi");
    
    obs_properties_add_float_slider(ppts, "tolerance", "Tolérance", 0.01f, 0.8f, 0.01f);
    obs_properties_add_float_slider(ppts, "confidence", "Confiance (rejet smokes)", 0.1f, 1.0f, 0.01f);
    obs_properties_add_float_slider(ppts, "link_dist", "Distance liaison trous", 1.0f, 24.0f, 1.0f);
    obs_properties_add_float_slider(ppts, "thickness", "Épaisseur finale", 0.0f, 1.0f, 0.01f);
    obs_properties_add_float_slider(ppts, "smoothness", "Lissage forme", 0.0f, 1.0f, 0.01f);
    obs_properties_add_bool(ppts, "mask_mode", "Afficher le masque (debug)");
    
    return ppts;
}

static void *outline_create(obs_data_t *settings, obs_source_t *source)
{
    struct outline_data *filter = bzalloc(sizeof(struct outline_data));
    filter->source = source;
    outline_update(filter, settings);
    return filter;
}

static void outline_destroy(void *data)
{
    struct outline_data *filter = data;
    if (filter) bfree(filter);
}

static void outline_video_tick(void *data, float seconds)
{
    UNUSED_PARAMETER(seconds);
    struct outline_data *filter = data;
    filter->weak_source = obs_source_get_weak_source(filter->source);
}

static void outline_video_render(void *data, gs_effect_t *effect)
{
    struct outline_data *filter = data;
    if (!filter || !effect) return;

    // Matrice projection standard OBS
    const struct obs_video_info *ovi = obs_get_video_info();
    gs_viewport_t viewport;
    gs_get_viewport(&viewport);
    gs_set_viewport(0, 0, ovi->base_width, ovi->base_height);

    // Effet chargé depuis shader.hlsl
    static gs_eproxy_t *proxy = NULL;
    static gs_effect_t *eff = NULL;
    if (!eff) {
        eff = obs_get_base_effect(OBS_EFFECT_DEFAULT);
        proxy = gs_effect_addref(gs_effect_get_proxy(effect));
    } else {
        effect = eff;
    }

    uint32_t width = ovi->base_width;
    uint32_t height = ovi->base_height;

    // --- PASS UNIQUE STABLE ---
    gs_blend_state_push();
    gs_enable_blending(false);
    gs_reset_blend_state_custom_weights(nullptr, nullptr, nullptr, 1, 1, 1, 1, 1);

    // Application EXPLICITE de TOUS les paramètres AVANT chaque draw (corrigé bug D3D11)
    gs_effect_set_texvar(effect, "mainTex", obs_source_get_texture(filter->source));
    gs_effect_set_vec3(effect, "targetColor", (const vec3*)(&(float[3]){filter->target_r, filter->target_g, filter->target_b}));
    gs_effect_set_float(effect, "tolerance", filter->tolerance);
    gs_effect_set_float(effect, "confidence", filter->confidence);
    gs_effect_set_float(effect, "linkDist", filter->link_dist);
    gs_effect_set_float(effect, "thickness", filter->thickness);
    gs_effect_set_float(effect, "smoothness", filter->smoothness);
    gs_effect_set_int(effect, "maskMode", filter->mask_mode ? 1 : 0);

    while (gs_effect_loop(effect, "DrawOutline")) {
        gs_draw_sprite(obs_source_get_texture(filter->source), 0, width, height);
    }

    gs_blend_state_pop();
    gs_set_viewport(viewport.x, viewport.y, viewport.w, viewport.h);
}

static const char *outline_getname(void *unused)
{
    UNUSED_PARAMETER(unused);
    return outline_name;
}

void obs_module_load(void)
{
    info("Outline Filter V10 loaded");
}

struct obs_source_info outline_filter = {
    .id = "outline_smooth_filter",
    .type = OBS_SOURCE_TYPE_FILTER,
    .output_flags = OBS_SOURCE_VIDEO,
    .get_name = outline_getname,
    .create = outline_create,
    .destroy = outline_destroy,
    .update = outline_update,
    .video_tick = outline_video_tick,
    .video_render = outline_video_render,
    .get_defaults = outline_update,
    .get_properties = outline_properties,
};

OBSDLL_EXPORT void obs_module_set_core_version(uint32_t ver)
{
    UNUSED_PARAMETER(ver);
}
