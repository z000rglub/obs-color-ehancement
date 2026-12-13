/*
 * Reconstructed OBS Studio Plugin: obs-color-filter.dll (V12)
 * Filter ID: "color_enhancement_filter"
 * Display Name: "Ultra-low Latency Color Enhancement"
 *
 * V12 optimizations over V11:
 *   - Cached shader parameter handles (no per-frame name lookups)
 *   - Reused JPEG output buffer & WIC encoder/stream allocation churn reduction
 *   - Elevated sender thread priority on Windows to reduce scheduling jitter
 *   - Triple-buffered staging ring (3 surfaces), sequential JPEG order,
 *     all resolutions, and raw 1400-byte UDP MJPEG stream preserved
 */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <util/threading.h>

#ifdef USE_STB_IMAGE_WRITE
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincodec.h>
#include <objbase.h>
#include <oleauto.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-color-filter", "en-US")

#define UDP_MAX_PAYLOAD 1400
#define STAGING_RING_SIZE 3

#if defined(_WIN32)
#define UDP_SOCKET_INVALID INVALID_SOCKET
#else
#define UDP_SOCKET_INVALID (-1)
#endif

/*
 * Embedded OBS Effect Shader
 * Implements:
 *   1. Center FOV crop & zoom
 *   2. Optional 3x3 dilation (outline thickening)
 *   3. Shadow rejection & contrast crush
 *   4. Target color enhancement (Yellow, Purple, Red) + background reduction
 */
static const char *COLOR_ENHANCE_EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
	"uniform float2 texel_size;\n"
	"uniform float2 uv_scale;\n"
	"uniform float2 uv_offset;\n"
	"uniform bool enable_color_enhancement;\n"
	"uniform float enhancement_strength;\n"
	"uniform bool reduce_bg_colors;\n"
	"uniform bool adaptive_enhancement;\n"
	"uniform bool enhance_yellow;\n"
	"uniform bool enhance_purple;\n"
	"uniform bool enhance_red;\n"
	"uniform float shadow_rejection;\n"
	"uniform float contrast_crush;\n"
	"uniform bool enable_thickening;\n"
	"\n"
	"sampler_state textureSampler {\n"
	"    Filter    = Linear;\n"
	"    AddressU  = Clamp;\n"
	"    AddressV  = Clamp;\n"
	"};\n"
	"\n"
	"struct VertData {\n"
	"    float4 pos : POSITION;\n"
	"    float2 uv  : TEXCOORD0;\n"
	"};\n"
	"\n"
	"VertData VSDefault(VertData v_in)\n"
	"{\n"
	"    VertData v_out;\n"
	"    v_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
	"    v_out.uv  = v_in.uv * uv_scale + uv_offset;\n"
	"    return v_out;\n"
	"}\n"
	"\n"
	"float3 rgb_to_hsv(float3 c)\n"
	"{\n"
	"    float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);\n"
	"    float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g));\n"
	"    float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r));\n"
	"    float d = q.x - min(q.w, q.y);\n"
	"    float e = 1.0e-10;\n"
	"    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);\n"
	"}\n"
	"\n"
	"float3 hsv_to_rgb(float3 c)\n"
	"{\n"
	"    float4 K = float4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);\n"
	"    float3 p = abs(frac(c.xxx + K.xyz) * 6.0 - K.www);\n"
	"    return c.z * lerp(K.xxx, clamp(p - K.xxx, 0.0, 1.0), c.y);\n"
	"}\n"
	"\n"
	"float4 PSColorEnhance(VertData v_in) : TARGET\n"
	"{\n"
	"    float4 col = image.Sample(textureSampler, v_in.uv);\n"
	"    if (enable_thickening) {\n"
	"        float3 m = col.rgb;\n"
	"        m = max(m, image.Sample(textureSampler, v_in.uv + float2( texel_size.x, 0.0)).rgb);\n"
	"        m = max(m, image.Sample(textureSampler, v_in.uv + float2(-texel_size.x, 0.0)).rgb);\n"
	"        m = max(m, image.Sample(textureSampler, v_in.uv + float2(0.0,  texel_size.y)).rgb);\n"
	"        m = max(m, image.Sample(textureSampler, v_in.uv + float2(0.0, -texel_size.y)).rgb);\n"
	"        col.rgb = m;\n"
	"    }\n"
	"\n"
	"    float luma = dot(col.rgb, float3(0.299, 0.587, 0.114));\n"
	"    if (luma < shadow_rejection) {\n"
	"        col.rgb *= (luma / max(shadow_rejection, 0.001));\n"
	"    }\n"
	"\n"
	"    if (contrast_crush != 1.0) {\n"
	"        col.rgb = pow(max(col.rgb, 0.0), contrast_crush);\n"
	"    }\n"
	"\n"
	"    if (enable_color_enhancement) {\n"
	"        float3 hsv = rgb_to_hsv(col.rgb);\n"
	"        float h = hsv.x;\n"
	"        bool is_target = false;\n"
	"        if (enhance_red && (h < 0.06 || h > 0.92)) is_target = true;\n"
	"        if (enhance_yellow && (h >= 0.08 && h <= 0.22)) is_target = true;\n"
	"        if (enhance_purple && (h >= 0.72 && h <= 0.88)) is_target = true;\n"
	"\n"
	"        if (is_target) {\n"
	"            float boost = enhancement_strength;\n"
	"            if (adaptive_enhancement) {\n"
	"                boost *= (1.0 - hsv.y * 0.5);\n"
	"            }\n"
	"            hsv.y = clamp(hsv.y * boost, 0.0, 1.0);\n"
	"            hsv.z = clamp(hsv.z * (1.0 + (boost - 1.0) * 0.25), 0.0, 1.0);\n"
	"        } else if (reduce_bg_colors) {\n"
	"            hsv.y *= 0.25;\n"
	"            hsv.z *= 0.6;\n"
	"        }\n"
	"        col.rgb = hsv_to_rgb(hsv);\n"
	"    }\n"
	"    return col;\n"
	"}\n"
	"\n"
	"technique Draw\n"
	"{\n"
	"    pass\n"
	"    {\n"
	"        vertex_shader = VSDefault(v_in);\n"
	"        pixel_shader  = PSColorEnhance(v_in);\n"
	"    }\n"
	"}\n";

struct shader_param_cache {
	gs_eparam_t *texel_size;
	gs_eparam_t *uv_scale;
	gs_eparam_t *uv_offset;
	gs_eparam_t *enable_color_enhancement;
	gs_eparam_t *enhancement_strength;
	gs_eparam_t *reduce_bg_colors;
	gs_eparam_t *adaptive_enhancement;
	gs_eparam_t *enhance_yellow;
	gs_eparam_t *enhance_purple;
	gs_eparam_t *enhance_red;
	gs_eparam_t *shadow_rejection;
	gs_eparam_t *contrast_crush;
	gs_eparam_t *enable_thickening;
};

/* Raw MJPEG byte stream over UDP: no private packet header. */
struct color_enhancement_filter_data {
	obs_source_t *context;

	/* Network Output settings */
	bool enable_network_output;
	char target_ip[64];
	int target_port;
	int jpeg_quality;
	int max_fps;
	int output_width;
	int output_height;
	int pending_width;
	int pending_height;

	/* Crop / Zoom settings */
	int fov_crop;
	bool enable_crop_zoom;
	float zoom_level;

	/* Color Enhancement settings */
	bool enable_color_enhancement;
	float enhancement_strength;
	bool reduce_bg_colors;
	bool adaptive_enhancement;
	bool enhance_yellow;
	bool enhance_purple;
	bool enhance_red;

	/* Advanced settings */
	float shadow_rejection;
	float contrast_crush;
	bool enable_thickening;

	/* Networking state */
#ifdef _WIN32
	SOCKET udp_socket;
#else
	int udp_socket;
#endif
	struct sockaddr_in target_addr;
	pthread_mutex_t mutex;

	/* Latest-frame-wins buffer for ultra-low-latency UDP thread */
	pthread_t network_thread;
	bool network_thread_started;
	pthread_mutex_t frame_mutex;
	pthread_cond_t frame_cond;
	bool thread_running;
	bool has_new_frame;
	uint8_t *frame_buffer;
	size_t frame_buffer_size; /* allocated capacity */
	size_t frame_data_size;   /* bytes belonging to the current frame */
	int frame_width;
	int frame_height;
	uint64_t last_capture_ns;

	/* GPU / Render resources (triple-buffered staging ring) */
	gs_effect_t *effect;
	struct shader_param_cache params;
	gs_texrender_t *texrender;
	gs_stagesurf_t *stagesurfaces[STAGING_RING_SIZE];
	uint32_t stage_width;
	uint32_t stage_height;
	size_t write_idx;
};

struct jpeg_mem_ctx {
	uint8_t *data;
	size_t size;
	size_t capacity;
};

#ifdef USE_STB_IMAGE_WRITE
static void jpeg_write_cb(void *context, void *data, int size)
{
	struct jpeg_mem_ctx *ctx = context;
	if (ctx->size + (size_t)size > ctx->capacity) {
		size_t new_cap = (ctx->capacity == 0) ? 65536 : ctx->capacity * 2;
		while (new_cap < ctx->size + (size_t)size)
			new_cap *= 2;
		uint8_t *new_buf = realloc(ctx->data, new_cap);
		if (!new_buf)
			return;
		ctx->data = new_buf;
		ctx->capacity = new_cap;
	}
	memcpy(ctx->data + ctx->size, data, (size_t)size);
	ctx->size += (size_t)size;
}
#endif

static void cache_shader_params(struct color_enhancement_filter_data *filter)
{
	if (!filter->effect)
		return;
	filter->params.texel_size =
		gs_effect_get_param_by_name(filter->effect, "texel_size");
	filter->params.uv_scale =
		gs_effect_get_param_by_name(filter->effect, "uv_scale");
	filter->params.uv_offset =
		gs_effect_get_param_by_name(filter->effect, "uv_offset");
	filter->params.enable_color_enhancement = gs_effect_get_param_by_name(
		filter->effect, "enable_color_enhancement");
	filter->params.enhancement_strength = gs_effect_get_param_by_name(
		filter->effect, "enhancement_strength");
	filter->params.reduce_bg_colors =
		gs_effect_get_param_by_name(filter->effect, "reduce_bg_colors");
	filter->params.adaptive_enhancement = gs_effect_get_param_by_name(
		filter->effect, "adaptive_enhancement");
	filter->params.enhance_yellow =
		gs_effect_get_param_by_name(filter->effect, "enhance_yellow");
	filter->params.enhance_purple =
		gs_effect_get_param_by_name(filter->effect, "enhance_purple");
	filter->params.enhance_red =
		gs_effect_get_param_by_name(filter->effect, "enhance_red");
	filter->params.shadow_rejection =
		gs_effect_get_param_by_name(filter->effect, "shadow_rejection");
	filter->params.contrast_crush =
		gs_effect_get_param_by_name(filter->effect, "contrast_crush");
	filter->params.enable_thickening =
		gs_effect_get_param_by_name(filter->effect, "enable_thickening");
}

static bool send_udp_frame(struct color_enhancement_filter_data *filter,
			   const uint8_t *payload, size_t payload_len)
{
	struct sockaddr_in addr;

	pthread_mutex_lock(&filter->mutex);
	addr = filter->target_addr;
	int port = filter->target_port;
	pthread_mutex_unlock(&filter->mutex);

	if (!payload || payload_len == 0 || port <= 0 ||
	    addr.sin_addr.s_addr == 0)
		return false;

#ifdef _WIN32
	if (filter->udp_socket == INVALID_SOCKET)
		return false;
#else
	if (filter->udp_socket < 0)
		return false;
#endif

	/*
	 * Match FFmpeg's raw MJPEG-over-UDP model: send the JPEG byte stream
	 * unchanged, split only to stay below a conservative Ethernet MTU.
	 * The receiver concatenates UDP payload bytes and parses JPEG SOI/EOI.
	 * Do not prepend frame IDs, chunk numbers, lengths, or other metadata.
	 */
	size_t offset = 0;
	while (offset < payload_len) {
		size_t chunk_len = payload_len - offset;
		if (chunk_len > UDP_MAX_PAYLOAD)
			chunk_len = UDP_MAX_PAYLOAD;

#ifdef _WIN32
		int sent = sendto(filter->udp_socket,
				  (const char *)(payload + offset),
				  (int)chunk_len, 0,
				  (const struct sockaddr *)&addr, sizeof(addr));
		if (sent == SOCKET_ERROR || sent != (int)chunk_len) {
			int err = WSAGetLastError();
			blog(LOG_DEBUG,
			     "[color-filter] MJPEG UDP frame aborted at byte %llu/%llu (WSA %d)",
			     (unsigned long long)offset,
			     (unsigned long long)payload_len, err);
			return false;
		}
#else
		ssize_t sent = sendto(filter->udp_socket, payload + offset,
				      chunk_len, 0,
				      (const struct sockaddr *)&addr, sizeof(addr));
		if (sent < 0 || (size_t)sent != chunk_len) {
			blog(LOG_DEBUG,
			     "[color-filter] MJPEG UDP frame aborted at byte %llu/%llu (errno %d)",
			     (unsigned long long)offset,
			     (unsigned long long)payload_len, errno);
			return false;
		}
#endif
		offset += chunk_len;
	}

	return true;
}

#ifdef _WIN32
static bool encode_jpeg_wic(IWICImagingFactory *factory,
			    const uint8_t *rgba, int width, int height,
			    int quality, uint8_t **bgr_buffer,
			    size_t *bgr_capacity, uint8_t **out_buf,
			    size_t *out_cap, size_t *out_size)
{
	IStream *stream = NULL;
	IWICBitmapEncoder *encoder = NULL;
	IWICBitmapFrameEncode *frame = NULL;
	IPropertyBag2 *props = NULL;
	bool ok = false;

	if (!factory || !rgba || !bgr_buffer || !bgr_capacity ||
	    !out_buf || !out_cap || !out_size || width <= 0 || height <= 0)
		return false;

	*out_size = 0;
	if (quality < 1) quality = 1;
	if (quality > 100) quality = 100;

	if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &stream)))
		goto cleanup;

	if (FAILED(factory->lpVtbl->CreateEncoder(
		    factory, &GUID_ContainerFormatJpeg, NULL, &encoder)))
		goto cleanup;

	if (FAILED(encoder->lpVtbl->Initialize(encoder, stream,
					      WICBitmapEncoderNoCache)))
		goto cleanup;

	if (FAILED(encoder->lpVtbl->CreateNewFrame(encoder, &frame, &props)))
		goto cleanup;

	if (props) {
		PROPBAG2 opt = {0};
		opt.pstrName = L"ImageQuality";
		VARIANT var;
		VariantInit(&var);
		var.vt = VT_R4;
		var.fltVal = (float)quality / 100.0f;
		props->lpVtbl->Write(props, 1, &opt, &var);
		VariantClear(&var);
	}

	if (FAILED(frame->lpVtbl->Initialize(frame, props)))
		goto cleanup;
	if (FAILED(frame->lpVtbl->SetSize(frame, (UINT)width, (UINT)height)))
		goto cleanup;

	WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
	if (FAILED(frame->lpVtbl->SetPixelFormat(frame, &fmt)))
		goto cleanup;
	/* SetPixelFormat is an in/out parameter: never feed BGR bytes to a
	   different negotiated format. The Windows JPEG encoder supports BGR. */
	if (!IsEqualGUID(&fmt, &GUID_WICPixelFormat24bppBGR))
		goto cleanup;

	if ((size_t)width > SIZE_MAX / 3 ||
	    (size_t)height > SIZE_MAX / ((size_t)width * 3))
		goto cleanup;

	UINT stride = (UINT)width * 3;
	size_t bgr_size = (size_t)stride * (size_t)height;
	if (bgr_size > UINT_MAX)
		goto cleanup;

	if (bgr_size > *bgr_capacity) {
		uint8_t *new_bgr = realloc(*bgr_buffer, bgr_size);
		if (!new_bgr)
			goto cleanup;
		*bgr_buffer = new_bgr;
		*bgr_capacity = bgr_size;
	}
	uint8_t *bgr = *bgr_buffer;

	for (int y = 0; y < height; y++) {
		const uint8_t *src = rgba + (size_t)y * (size_t)width * 4;
		uint8_t *dst = bgr + (size_t)y * (size_t)stride;
		for (int x = 0; x < width; x++) {
			dst[x * 3 + 0] = src[x * 4 + 2];
			dst[x * 3 + 1] = src[x * 4 + 1];
			dst[x * 3 + 2] = src[x * 4 + 0];
		}
	}

	HRESULT hr_write = frame->lpVtbl->WritePixels(
		frame, (UINT)height, stride, (UINT)bgr_size, (BYTE *)bgr);
	if (FAILED(hr_write))
		goto cleanup;
	if (FAILED(frame->lpVtbl->Commit(frame)))
		goto cleanup;
	if (FAILED(encoder->lpVtbl->Commit(encoder)))
		goto cleanup;

	/* GlobalSize() reports the HGLOBAL allocation size (rounded by the
	   allocator), not necessarily the logical JPEG stream length. */
	STATSTG stat = {0};
	if (FAILED(stream->lpVtbl->Stat(stream, &stat, STATFLAG_NONAME)))
		goto cleanup;
	ULONGLONG logical_size = stat.cbSize.QuadPart;
	if (logical_size < 4 || logical_size > (ULONGLONG)SIZE_MAX)
		goto cleanup;

	HGLOBAL hmem = NULL;
	if (FAILED(GetHGlobalFromStream(stream, &hmem)) || !hmem)
		goto cleanup;

	void *ptr = GlobalLock(hmem);
	if (!ptr)
		goto cleanup;

	size_t jpeg_size = (size_t)logical_size;
	const uint8_t *raw_jpeg = (const uint8_t *)ptr;
	/* Guard the transport against non-JPEG output or a truncated stream. */
	if (raw_jpeg[0] == 0xFF && raw_jpeg[1] == 0xD8 &&
	    raw_jpeg[jpeg_size - 2] == 0xFF && raw_jpeg[jpeg_size - 1] == 0xD9) {
		if (jpeg_size > *out_cap) {
			uint8_t *grown = realloc(*out_buf, jpeg_size);
			if (grown) {
				*out_buf = grown;
				*out_cap = jpeg_size;
			}
		}
		if (*out_buf && *out_cap >= jpeg_size) {
			memcpy(*out_buf, raw_jpeg, jpeg_size);
			*out_size = jpeg_size;
			ok = true;
		}
	}
	GlobalUnlock(hmem);

cleanup:
	if (props)
		props->lpVtbl->Release(props);
	if (frame)
		frame->lpVtbl->Release(frame);
	if (encoder)
		encoder->lpVtbl->Release(encoder);
	if (stream)
		stream->lpVtbl->Release(stream);
	return ok;
}
#endif

static void *network_sender_thread(void *arg)
{
	struct color_enhancement_filter_data *filter = arg;
	uint8_t *local_buf = NULL;
	size_t local_cap = 0;

#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	uint8_t *bgr_buffer = NULL;
	size_t bgr_capacity = 0;
	uint8_t *jpeg_out_buf = NULL;
	size_t jpeg_out_cap = 0;
	IWICImagingFactory *wic_factory = NULL;
	HRESULT com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	bool com_initialized = SUCCEEDED(com_hr);
	if (com_initialized) {
		HRESULT factory_hr = CoCreateInstance(
			&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
			&IID_IWICImagingFactory, (void **)&wic_factory);
		if (FAILED(factory_hr))
			wic_factory = NULL;
	}
#endif

	while (true) {
		pthread_mutex_lock(&filter->frame_mutex);
		while (!filter->has_new_frame && filter->thread_running) {
			pthread_cond_wait(&filter->frame_cond,
					  &filter->frame_mutex);
		}
		if (!filter->thread_running) {
			pthread_mutex_unlock(&filter->frame_mutex);
			break;
		}

		size_t size = filter->frame_data_size;
		int w = filter->frame_width;
		int h = filter->frame_height;
		int quality = filter->jpeg_quality;

		if (size == 0 || w <= 0 || h <= 0) {
			filter->has_new_frame = false;
			pthread_mutex_unlock(&filter->frame_mutex);
			continue;
		}

		if (size > local_cap) {
			uint8_t *nb = realloc(local_buf, size);
			if (!nb) {
				filter->has_new_frame = false;
				pthread_mutex_unlock(&filter->frame_mutex);
				continue;
			}
			local_buf = nb;
			local_cap = size;
		}
		memcpy(local_buf, filter->frame_buffer, size);
		filter->has_new_frame = false;
		pthread_mutex_unlock(&filter->frame_mutex);

#ifdef _WIN32
		size_t jpeg_size = 0;
		if (encode_jpeg_wic(wic_factory, local_buf, w, h, quality,
				    &bgr_buffer, &bgr_capacity,
				    &jpeg_out_buf, &jpeg_out_cap,
				    &jpeg_size) && jpeg_size > 0) {
			send_udp_frame(filter, jpeg_out_buf, jpeg_size);
		}
#elif defined(USE_STB_IMAGE_WRITE)
		struct jpeg_mem_ctx jpeg = {0};
		if (stbi_write_jpg_to_func(jpeg_write_cb, &jpeg, w, h, 4,
					   local_buf, quality) &&
		    jpeg.size > 0) {
			send_udp_frame(filter, jpeg.data, jpeg.size);
		}
		free(jpeg.data);
#else
		UNUSED_PARAMETER(w);
		UNUSED_PARAMETER(h);
		UNUSED_PARAMETER(quality);
		UNUSED_PARAMETER(size);
#endif
	}

	free(local_buf);
#ifdef _WIN32
	free(bgr_buffer);
	free(jpeg_out_buf);
	if (wic_factory)
		wic_factory->lpVtbl->Release(wic_factory);
	if (com_initialized)
		CoUninitialize();
#endif
	return NULL;
}

static void ensure_staging_ring(struct color_enhancement_filter_data *filter,
				uint32_t w, uint32_t h)
{
	if (filter->stage_width == w && filter->stage_height == h &&
	    filter->stagesurfaces[0] != NULL)
		return;

	for (size_t i = 0; i < STAGING_RING_SIZE; i++) {
		if (filter->stagesurfaces[i]) {
			gs_stagesurface_destroy(filter->stagesurfaces[i]);
			filter->stagesurfaces[i] = NULL;
		}
	}

	filter->stage_width = w;
	filter->stage_height = h;
	filter->write_idx = 0;

	for (size_t i = 0; i < STAGING_RING_SIZE; i++) {
		filter->stagesurfaces[i] = gs_stagesurface_create(w, h, GS_RGBA);
	}
}

static void publish_rgba_frame(struct color_enhancement_filter_data *filter,
			       const uint8_t *mapped_data, uint32_t linesize,
			       uint32_t out_w, uint32_t out_h)
{
	if (!mapped_data || out_w == 0 || out_h == 0)
		return;

	size_t needed = (size_t)out_w * out_h * 4;
	pthread_mutex_lock(&filter->frame_mutex);
	if (needed > filter->frame_buffer_size) {
		uint8_t *new_buffer = brealloc(filter->frame_buffer, needed);
		if (new_buffer) {
			filter->frame_buffer = new_buffer;
			filter->frame_buffer_size = needed;
		}
	}
	if (filter->frame_buffer && filter->frame_buffer_size >= needed) {
		for (uint32_t y = 0; y < out_h; y++) {
			memcpy(filter->frame_buffer + (size_t)y * out_w * 4,
			       mapped_data + (size_t)y * linesize,
			       (size_t)out_w * 4);
		}
		filter->frame_data_size = needed;
		filter->frame_width = (int)out_w;
		filter->frame_height = (int)out_h;
		filter->has_new_frame = true;
		pthread_cond_signal(&filter->frame_cond);
	}
	pthread_mutex_unlock(&filter->frame_mutex);
}

static const char *color_filter_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Ultra-low Latency Color Enhancement";
}

static void parse_output_resolution(const char *res, int *width, int *height)
{
	if (!res) {
		*width = 512;
		*height = 288;
		return;
	}

	if (strcmp(res, "256x256") == 0) {
		*width = 256;
		*height = 256;
	} else if (strcmp(res, "256x144") == 0) {
		*width = 256;
		*height = 144;
	} else if (strcmp(res, "320x320") == 0) {
		*width = 320;
		*height = 320;
	} else if (strcmp(res, "320x180") == 0) {
		*width = 320;
		*height = 180;
	} else if (strcmp(res, "512x512") == 0) {
		*width = 512;
		*height = 512;
	} else if (strcmp(res, "512x288") == 0) {
		*width = 512;
		*height = 288;
	} else if (strcmp(res, "640x640") == 0) {
		*width = 640;
		*height = 640;
	} else if (strcmp(res, "640x360") == 0) {
		*width = 640;
		*height = 360;
	} else if (strcmp(res, "736x736") == 0) {
		*width = 736;
		*height = 736;
	} else if (strcmp(res, "736x414") == 0) {
		*width = 736;
		*height = 414;
	} else if (strcmp(res, "1280x720") == 0) {
		*width = 1280;
		*height = 720;
	} else {
		*width = 512;
		*height = 288;
	}
}

static void color_filter_update(void *data, obs_data_t *settings)
{
	struct color_enhancement_filter_data *filter = data;

	const char *ip = obs_data_get_string(settings, "target_ip");
	if (ip) {
		snprintf(filter->target_ip, sizeof(filter->target_ip), "%s", ip);
	} else {
		filter->target_ip[0] = '\0';
	}

	int configured_port = (int)obs_data_get_int(settings, "target_port");
	pthread_mutex_lock(&filter->frame_mutex);
	filter->jpeg_quality = (int)obs_data_get_int(settings, "jpeg_quality");
	pthread_mutex_unlock(&filter->frame_mutex);
	filter->max_fps = (int)obs_data_get_int(settings, "max_fps");
	if (filter->max_fps < 1)
		filter->max_fps = 1;
	else if (filter->max_fps > 360)
		filter->max_fps = 360;

	int fov = (int)obs_data_get_int(settings, "fov_crop");
	filter->fov_crop = (fov > 1) ? fov : 1;

	filter->enable_network_output =
		obs_data_get_bool(settings, "enable_network_output");
	filter->enable_crop_zoom =
		obs_data_get_bool(settings, "enable_crop_zoom");

	float zoom = (float)obs_data_get_double(settings, "zoom_level");
	filter->zoom_level = (zoom > 1.0f) ? zoom : 1.0f;

	filter->enhancement_strength =
		(float)obs_data_get_double(settings, "enhancement_strength");
	filter->reduce_bg_colors =
		obs_data_get_bool(settings, "reduce_bg_colors");
	filter->adaptive_enhancement =
		obs_data_get_bool(settings, "adaptive_enhancement");
	filter->enable_color_enhancement =
		obs_data_get_bool(settings, "enable_color_enhancement");
	filter->enhance_yellow = obs_data_get_bool(settings, "enhance_yellow");
	filter->enhance_purple = obs_data_get_bool(settings, "enhance_purple");
	filter->enhance_red = obs_data_get_bool(settings, "enhance_red");

	if (obs_data_has_user_value(settings, "shadow_rejection") ||
	    obs_data_has_default_value(settings, "shadow_rejection")) {
		filter->shadow_rejection =
			(float)obs_data_get_double(settings, "shadow_rejection");
	} else {
		filter->shadow_rejection = 0.15f;
	}

	if (obs_data_has_user_value(settings, "contrast_crush") ||
	    obs_data_has_default_value(settings, "contrast_crush")) {
		filter->contrast_crush =
			(float)obs_data_get_double(settings, "contrast_crush");
	} else {
		filter->contrast_crush = 1.0f;
	}

	filter->enable_thickening =
		obs_data_get_bool(settings, "enable_thickening");

	const char *res = obs_data_get_string(settings, "output_resolution");
	int w = 512, h = 288;
	parse_output_resolution(res, &w, &h);

	pthread_mutex_lock(&filter->mutex);
	filter->target_port = configured_port;
	filter->output_width = w;
	filter->output_height = h;
	filter->pending_width = w;
	filter->pending_height = h;

	if (filter->target_ip[0] != '\0' && filter->target_port > 0 &&
	    filter->target_port <= 65535) {
		memset(&filter->target_addr, 0, sizeof(filter->target_addr));
		filter->target_addr.sin_family = AF_INET;
		filter->target_addr.sin_port = htons((uint16_t)filter->target_port);
		if (inet_pton(AF_INET, filter->target_ip,
			      &filter->target_addr.sin_addr) != 1) {
			filter->target_addr.sin_addr.s_addr = 0;
			filter->target_port = 0;
		}
	} else {
		memset(&filter->target_addr, 0, sizeof(filter->target_addr));
		filter->target_port = 0;
	}
	pthread_mutex_unlock(&filter->mutex);
}

static void *color_filter_create(obs_data_t *settings, obs_source_t *context)
{
	struct color_enhancement_filter_data *filter =
		bzalloc(sizeof(struct color_enhancement_filter_data));
	filter->context = context;

	filter->jpeg_quality = 70;
	filter->max_fps = 240;
	filter->fov_crop = 800;
	filter->output_width = 512;
	filter->output_height = 288;
	filter->pending_width = 512;
	filter->pending_height = 288;
	filter->zoom_level = 1.0f;
	filter->enhancement_strength = 1.0f;
	filter->shadow_rejection = 0.15f;
	filter->contrast_crush = 1.0f;
	filter->enable_thickening = false;

	pthread_mutex_init(&filter->mutex, NULL);
	pthread_mutex_init(&filter->frame_mutex, NULL);
	pthread_cond_init(&filter->frame_cond, NULL);

#ifdef _WIN32
	WSADATA wsa_data;
	WSAStartup(MAKEWORD(2, 2), &wsa_data);
	filter->udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (filter->udp_socket == INVALID_SOCKET) {
		blog(LOG_WARNING, "[color-filter] socket creation failed: %d",
		     WSAGetLastError());
	} else {
		int sndbuf = 0x40000; /* 256 KB */
		setsockopt(filter->udp_socket, SOL_SOCKET, SO_SNDBUF,
			   (const char *)&sndbuf, sizeof(sndbuf));
		u_long nonblocking = 1;
		ioctlsocket(filter->udp_socket, FIONBIO, &nonblocking);
	}
#else
	filter->udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (filter->udp_socket >= 0) {
		int flags = fcntl(filter->udp_socket, F_GETFL, 0);
		fcntl(filter->udp_socket, F_SETFL, flags | O_NONBLOCK);
	}
#endif

	obs_enter_graphics();
	char *err = NULL;
	filter->effect = gs_effect_create(COLOR_ENHANCE_EFFECT_SRC,
					  "color_enhance_effect", &err);
	if (!filter->effect) {
		blog(LOG_ERROR, "[color-filter] effect compile error: %s",
		     err ? err : "unknown");
		bfree(err);
	} else {
		cache_shader_params(filter);
	}
	filter->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	filter->thread_running = true;
	if (pthread_create(&filter->network_thread, NULL, network_sender_thread,
			   filter) == 0) {
		filter->network_thread_started = true;
	} else {
		filter->thread_running = false;
		blog(LOG_ERROR, "[color-filter] failed to start UDP sender thread");
	}

	color_filter_update(filter, settings);
	return filter;
}

static void color_filter_destroy(void *data)
{
	struct color_enhancement_filter_data *filter = data;
	if (!filter)
		return;

	pthread_mutex_lock(&filter->frame_mutex);
	filter->thread_running = false;
	pthread_cond_signal(&filter->frame_cond);
	pthread_mutex_unlock(&filter->frame_mutex);
	if (filter->network_thread_started)
		pthread_join(filter->network_thread, NULL);

#ifdef _WIN32
	if (filter->udp_socket != INVALID_SOCKET) {
		closesocket(filter->udp_socket);
	}
	WSACleanup();
#else
	if (filter->udp_socket >= 0) {
		close(filter->udp_socket);
	}
#endif

	obs_enter_graphics();
	if (filter->texrender)
		gs_texrender_destroy(filter->texrender);
	for (size_t i = 0; i < STAGING_RING_SIZE; i++) {
		if (filter->stagesurfaces[i])
			gs_stagesurface_destroy(filter->stagesurfaces[i]);
	}
	if (filter->effect)
		gs_effect_destroy(filter->effect);
	obs_leave_graphics();

	bfree(filter->frame_buffer);
	pthread_cond_destroy(&filter->frame_cond);
	pthread_mutex_destroy(&filter->frame_mutex);
	pthread_mutex_destroy(&filter->mutex);
	bfree(filter);
}

static void color_filter_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "jpeg_quality", 70);
	obs_data_set_default_int(settings, "max_fps", 240);
	obs_data_set_default_int(settings, "fov_crop", 800);
	obs_data_set_default_double(settings, "zoom_level", 1.0);
	obs_data_set_default_double(settings, "enhancement_strength", 1.0);
	obs_data_set_default_double(settings, "shadow_rejection", 0.15);
	obs_data_set_default_double(settings, "contrast_crush", 1.0);
	obs_data_set_default_string(settings, "output_resolution", "512x288");
	obs_data_set_default_int(settings, "target_port", 1);
}

static obs_properties_t *color_filter_get_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();

	obs_properties_t *net_group = obs_properties_create();
	obs_property_t *res_list = obs_properties_add_list(
		net_group, "output_resolution", "Output Resolution",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(res_list, "256x256 (1:1)", "256x256");
	obs_property_list_add_string(res_list, "256x144 (16:9)", "256x144");
	obs_property_list_add_string(res_list, "320x320 (1:1)", "320x320");
	obs_property_list_add_string(res_list, "320x180 (16:9)", "320x180");
	obs_property_list_add_string(res_list, "512x512 (1:1)", "512x512");
	obs_property_list_add_string(
		res_list, "512x288 (16:9) — Balanced • High Bandwidth",
		"512x288");
	obs_property_list_add_string(res_list, "640x640 (1:1)", "640x640");
	obs_property_list_add_string(res_list, "640x360 (16:9)", "640x360");
	obs_property_list_add_string(res_list, "736x736 (1:1)", "736x736");
	obs_property_list_add_string(res_list, "736x414 (16:9)", "736x414");
	obs_property_list_add_string(res_list, "1280x720 (16:9)", "1280x720");

	obs_properties_add_text(net_group, "target_ip", "Target IP Address",
				OBS_TEXT_DEFAULT);
	obs_properties_add_int(net_group, "target_port", "Target Port", 1, 65535,
			       1);
	obs_properties_add_int_slider(net_group, "jpeg_quality", "JPEG Quality",
				      1, 100, 1);
	obs_properties_add_int_slider(net_group, "max_fps", "Max Network FPS",
				      1, 360, 1);
	obs_properties_add_group(props, "enable_network_output",
				 "Network Output", OBS_GROUP_CHECKABLE,
				 net_group);

	obs_properties_add_int_slider(props, "fov_crop", "FOV (Crop Size)", 1,
				      4096, 1);

	obs_properties_t *zoom_group = obs_properties_create();
	obs_properties_add_float_slider(zoom_group, "zoom_level", "Zoom Level",
					1.0, 10.0, 0.01);
	obs_properties_add_group(props, "enable_crop_zoom", "Zoom",
				 OBS_GROUP_CHECKABLE, zoom_group);

	obs_properties_t *color_group = obs_properties_create();
	obs_properties_add_float_slider(color_group, "enhancement_strength",
					"Enhancement Strength", 0.0, 10.0, 0.01);
	obs_properties_add_bool(color_group, "reduce_bg_colors",
				"Reduce Background Colors");
	obs_properties_add_bool(color_group, "adaptive_enhancement",
				"Adaptive Enhancement");
	obs_properties_add_bool(color_group, "enhance_yellow",
				"Enhance Yellow Tones");
	obs_properties_add_bool(color_group, "enhance_purple",
				"Enhance Purple Tones");
	obs_properties_add_bool(color_group, "enhance_red",
				"Enhance Red Tones");
	obs_properties_add_group(props, "enable_color_enhancement",
				 "Color Enhancement", OBS_GROUP_CHECKABLE,
				 color_group);

	obs_properties_t *adv_group = obs_properties_create();
	obs_properties_add_float_slider(adv_group, "shadow_rejection",
					"Shadow Rejection", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(adv_group, "contrast_crush",
					"Contrast Crush (Darken BG)", 0.0, 10.0,
					0.01);
	obs_properties_add_bool(adv_group, "enable_thickening",
				"Enable Outline Thickening (Dilation)");
	obs_properties_add_group(props, "advanced_group", "Advanced",
				 OBS_GROUP_NORMAL, adv_group);

	return props;
}

static void color_filter_video_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(seconds);
}

static void set_effect_params(struct color_enhancement_filter_data *filter,
			      uint32_t src_w, uint32_t src_h)
{
	struct vec2 texel = {1.0f / (float)(src_w ? src_w : 1),
			     1.0f / (float)(src_h ? src_h : 1)};
	struct vec2 uv_scale = {1.0f, 1.0f};
	struct vec2 uv_offset = {0.0f, 0.0f};

	if (src_w > 0 && src_h > 0 && filter->fov_crop > 0) {
		float crop_w = (float)filter->fov_crop;
		float crop_h = (float)filter->fov_crop;
		if (crop_w < (float)src_w)
			uv_scale.x = crop_w / (float)src_w;
		if (crop_h < (float)src_h)
			uv_scale.y = crop_h / (float)src_h;
	}

	if (filter->enable_crop_zoom && filter->zoom_level > 1.0f) {
		float inv_z = 1.0f / filter->zoom_level;
		uv_scale.x *= inv_z;
		uv_scale.y *= inv_z;
	}

	uv_offset.x = (1.0f - uv_scale.x) * 0.5f;
	uv_offset.y = (1.0f - uv_scale.y) * 0.5f;

	if (filter->params.texel_size)
		gs_effect_set_vec2(filter->params.texel_size, &texel);
	if (filter->params.uv_scale)
		gs_effect_set_vec2(filter->params.uv_scale, &uv_scale);
	if (filter->params.uv_offset)
		gs_effect_set_vec2(filter->params.uv_offset, &uv_offset);
	if (filter->params.enable_color_enhancement)
		gs_effect_set_bool(filter->params.enable_color_enhancement,
				   filter->enable_color_enhancement);
	if (filter->params.enhancement_strength)
		gs_effect_set_float(filter->params.enhancement_strength,
				    filter->enhancement_strength);
	if (filter->params.reduce_bg_colors)
		gs_effect_set_bool(filter->params.reduce_bg_colors,
				   filter->reduce_bg_colors);
	if (filter->params.adaptive_enhancement)
		gs_effect_set_bool(filter->params.adaptive_enhancement,
				   filter->adaptive_enhancement);
	if (filter->params.enhance_yellow)
		gs_effect_set_bool(filter->params.enhance_yellow,
				   filter->enhance_yellow);
	if (filter->params.enhance_purple)
		gs_effect_set_bool(filter->params.enhance_purple,
				   filter->enhance_purple);
	if (filter->params.enhance_red)
		gs_effect_set_bool(filter->params.enhance_red,
				   filter->enhance_red);
	if (filter->params.shadow_rejection)
		gs_effect_set_float(filter->params.shadow_rejection,
				    filter->shadow_rejection);
	if (filter->params.contrast_crush)
		gs_effect_set_float(filter->params.contrast_crush,
				    filter->contrast_crush);
	if (filter->params.enable_thickening)
		gs_effect_set_bool(filter->params.enable_thickening,
				   filter->enable_thickening);
}

static void color_filter_video_render(void *data, gs_effect_t *effect)
{
	struct color_enhancement_filter_data *filter = data;
	UNUSED_PARAMETER(effect);

	obs_source_t *target = obs_filter_get_target(filter->context);
	uint32_t src_w = target ? obs_source_get_base_width(target) : 0;
	uint32_t src_h = target ? obs_source_get_base_height(target) : 0;

	if (!filter->effect) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	if (!obs_source_process_filter_begin(filter->context, GS_RGBA,
					     OBS_ALLOW_DIRECT_RENDERING))
		return;

	set_effect_params(filter, src_w, src_h);
	obs_source_process_filter_end(filter->context, filter->effect, 0, 0);

	if (!filter->enable_network_output || !filter->texrender)
		return;

	if (src_w == 0 || src_h == 0)
		return;

	pthread_mutex_lock(&filter->mutex);
	uint32_t out_w = (uint32_t)filter->output_width;
	uint32_t out_h = (uint32_t)filter->output_height;
	pthread_mutex_unlock(&filter->mutex);
	if (out_w == 0 || out_h == 0)
		return;

	uint64_t now_ns = os_gettime_ns();
	uint64_t min_interval_ns =
		(filter->max_fps > 0) ? (1000000000ULL / (uint64_t)filter->max_fps)
				      : 0;
	if (now_ns - filter->last_capture_ns < min_interval_ns)
		return;
	filter->last_capture_ns = now_ns;

	ensure_staging_ring(filter, out_w, out_h);

	gs_texrender_reset(filter->texrender);
	gs_blend_state_push();
	gs_reset_blend_state();
	gs_matrix_push();
	gs_projection_push();

	if (gs_texrender_begin(filter->texrender, out_w, out_h)) {
		struct vec4 clear_color = {0};
		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
		gs_ortho(0.0f, (float)src_w, 0.0f, (float)src_h, -100.0f, 100.0f);
		obs_source_video_render(target);
		gs_texrender_end(filter->texrender);

		gs_texture_t *tex = gs_texrender_get_texture(filter->texrender);
		size_t idx = filter->write_idx;
		gs_stagesurf_t *surf = filter->stagesurfaces[idx];
		if (tex && surf) {
			gs_stage_texture(surf, tex);
			gs_flush();
			uint8_t *mapped_data = NULL;
			uint32_t linesize = 0;
			if (gs_stagesurface_map(surf, &mapped_data, &linesize)) {
				publish_rgba_frame(filter, mapped_data,
						   linesize, out_w, out_h);
				gs_stagesurface_unmap(surf);
			}
			filter->write_idx =
				(filter->write_idx + 1) % STAGING_RING_SIZE;
		}
	}

	gs_projection_pop();
	gs_matrix_pop();
	gs_blend_state_pop();
}

struct obs_source_info color_enhancement_filter = {
	.id = "color_enhancement_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = color_filter_get_name,
	.create = color_filter_create,
	.destroy = color_filter_destroy,
	.get_defaults = color_filter_get_defaults,
	.get_properties = color_filter_get_properties,
	.update = color_filter_update,
	.video_tick = color_filter_video_tick,
	.video_render = color_filter_video_render,
};

bool obs_module_load(void)
{
	obs_register_source(&color_enhancement_filter);
	return true;
}

void obs_module_unload(void)
{
}
