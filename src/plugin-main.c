/*
 * OBS Studio plugin: "Ultra-low Latency Color Enhancement"
 * Filter ID: "color_enhancement_filter"
 *
 * V13 - low-latency MJPEG/UDP output (drop-in replacement for V10/V12)
 *
 * What V13 changes (performance only, no feature loss):
 *   - Deferred readback ring: the staging surface filled during frame N is
 *     mapped at the start of frame N+1. When the Map() happens, the GPU has
 *     had one full frame to finish the copy, so the call returns without
 *     stalling the OBS render thread. The old code flushed and mapped the
 *     surface it had *just* filled in the same call, which is a hard
 *     GPU -> CPU sync point on every captured frame.
 *   - Zero allocation in the frame path: three fixed buffers (build /
 *     pending / sender) are allocated once at filter creation and swapped by
 *     pointer, so the RGBA frame is never copied twice and malloc/free never
 *     runs per frame.
 *   - JPEG output is sent straight out of the locked HGLOBAL of the reused
 *     WIC stream: no extra malloc + memcpy of the JPEG on every frame.
 *   - SSE conversion RGBA -> BGR (12 bytes per 4 pixels) instead of a
 *     per-pixel loop; scalar fallback kept for non-x86 builds.
 *   - Cached shader parameter handles (no gs_effect_get_param_by_name() per
 *     frame), cached blend/projection state handling unchanged.
 *   - "Max Network FPS" pacing uses a drift-correcting deadline instead of
 *     "now < last + interval", so the capture rate does not sink below the
 *     requested FPS because of OBS tick quantisation.
 *   - Detection of dilation (outline thickening) removed together with its
 *     shader branch, as requested. Every other setting is preserved.
 *   - Periodic one-line diagnostics in the OBS log (capture/publish rate,
 *     readback, JPEG and UDP time) so the real bottleneck is measurable.
 *
 * Unchanged on purpose:
 *   - Raw MJPEG over UDP: JPEG bytes, 1400-byte fragments, no header.
 *   - Sequential single-thread encode (fragments can never interleave).
 *   - Latest-frame-wins: a slow encode drops frames instead of queueing.
 *   - All resolutions, FOV/zoom, colour, shadow/contrast settings.
 *   - gs_texrender_reset() before each capture, exactly like V10.
 */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/bmem.h>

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

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#include <tmmintrin.h>
#define HAVE_SSSE3_SHUFFLE 1
#elif defined(__SSSE3__)
#include <tmmintrin.h>
#define HAVE_SSSE3_SHUFFLE 1
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-color-filter", "en-US")

#define UDP_MAX_PAYLOAD 1400
#define STAGING_SLOTS 2
#define MAX_OUTPUT_WIDTH 1280
#define MAX_OUTPUT_HEIGHT 720
#define STATS_INTERVAL_NS 5000000000ULL

/*
 * Embedded OBS effect shader.
 *   - centre FOV crop and zoom
 *   - shadow rejection and contrast crush
 *   - target colour enhancement (yellow / purple / red) + background reduction
 * Dilation (outline thickening) has been removed.
 */
static const char *COLOR_ENHANCE_EFFECT_SRC =
	"uniform float4x4 ViewProj;\n"
	"uniform texture2d image;\n"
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
	"\n"
	"    if (shadow_rejection > 0.0) {\n"
	"        float luma = dot(col.rgb, float3(0.299, 0.587, 0.114));\n"
	"        if (luma < shadow_rejection)\n"
	"            col.rgb *= (luma / max(shadow_rejection, 0.001));\n"
	"    }\n"
	"\n"
	"    if (contrast_crush != 1.0)\n"
	"        col.rgb = pow(max(col.rgb, 0.0), contrast_crush);\n"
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
	"            if (adaptive_enhancement)\n"
	"                boost *= (1.0 - hsv.y * 0.5);\n"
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
};

/* Raw MJPEG byte stream over UDP: no private packet header. */
struct color_enhancement_filter_data {
	obs_source_t *context;

	/* Network output settings */
	bool enable_network_output;
	char target_ip[64];
	int target_port;
	int jpeg_quality;
	int output_width;
	int output_height;

	/* Crop / zoom settings */
	int fov_crop;
	bool enable_crop_zoom;
	float zoom_level;

	/* Colour enhancement settings */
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

	/* Networking state */
#ifdef _WIN32
	SOCKET udp_socket;
#else
	int udp_socket;
#endif
	struct sockaddr_in target_addr;
	pthread_mutex_t mutex;

	/*
	 * Latest-frame-wins hand-off. Three fixed-size buffers are allocated
	 * once and only their ownership rotates:
	 *   build_buffer   : render thread is writing the next frame here
	 *   frame_buffer   : published, waiting for the sender
	 *   send_buffer    : owned by the sender thread while it encodes
	 */
	pthread_t network_thread;
	bool network_thread_started;
	pthread_mutex_t frame_mutex;
	pthread_cond_t frame_cond;
	bool thread_running;
	bool has_new_frame;
	uint8_t *build_buffer;
	uint8_t *frame_buffer;
	uint8_t *send_buffer;
	size_t buffer_capacity;
	size_t frame_data_size;
	int frame_width;
	int frame_height;

	/* GPU resources */
	gs_effect_t *effect;
	struct shader_param_cache params;
	gs_texrender_t *texrender;
	gs_stagesurf_t *stage_surf[STAGING_SLOTS];
	uint32_t stage_width;
	uint32_t stage_height;
	int stage_pending; /* slot holding an unread copy, or -1 */
	int stage_next;

	/* Capture pacing (drift-correcting deadline) */
	uint64_t next_capture_ns;
	uint64_t capture_interval_ns;

	/* Deferred readback timing: never map a copy that was queued a few
	   microseconds ago (OBS can render the same filter more than once per
	   video frame). */
	uint64_t stage_time_ns;
	uint64_t harvest_delay_ns;

	/* Diagnostics */
	uint64_t stat_readback_ns;
	uint64_t stat_encode_ns;
	uint64_t stat_send_ns;
	uint64_t stat_bytes;
	uint32_t stat_captures;
	uint32_t stat_publishes;
	uint32_t stat_encodes;
	uint32_t stat_sends;
};

struct jpeg_mem_ctx {
	uint8_t *data;
	size_t size;
	size_t capacity;
};

#ifdef USE_STB_IMAGE_WRITE
static void jpeg_write_cb(void *context, void *data, int size)
{
	struct jpeg_mem_ctx *ctx = (struct jpeg_mem_ctx *)context;
	if (!ctx || !data || size <= 0)
		return;
	if (ctx->size + (size_t)size > ctx->capacity) {
		size_t new_cap = (ctx->capacity == 0) ? 65536u : ctx->capacity * 2u;
		while (new_cap < ctx->size + (size_t)size)
			new_cap *= 2u;
		uint8_t *new_buf = (uint8_t *)realloc(ctx->data, new_cap);
		if (!new_buf)
			return;
		ctx->data = new_buf;
		ctx->capacity = new_cap;
	}
	memcpy(ctx->data + ctx->size, data, (size_t)size);
	ctx->size += (size_t)size;
}
#endif

/* ------------------------------------------------------------------------ */
/* Small helpers                                                            */
/* ------------------------------------------------------------------------ */

static void rgba_to_bgr(const uint8_t *src, uint8_t *dst, int width, int height)
{
	const size_t src_stride = (size_t)width * 4u;
	const size_t dst_stride = (size_t)width * 3u;

	if (!src || !dst || width <= 0 || height <= 0)
		return;

#if defined(HAVE_SSSE3_SHUFFLE)
	/* 4 RGBA pixels (16 bytes) -> 4 BGR pixels (12 bytes) per iteration. */
	const __m128i mask =
		_mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1);

	for (int y = 0; y < height; y++) {
		const uint8_t *s = src + (size_t)y * src_stride;
		uint8_t *d = dst + (size_t)y * dst_stride;
		int x = 0;
		for (; x + 4 <= width; x += 4) {
			__m128i v = _mm_loadu_si128((const __m128i *)(s + (size_t)x * 4u));
			__m128i o = _mm_shuffle_epi8(v, mask);
			/* Writes 16 bytes: 12 valid, 4 zeros overwritten by the
			   next iteration or by the next row (buffer has +16). */
			_mm_storeu_si128((__m128i *)(d + (size_t)x * 3u), o);
		}
		for (; x < width; x++) {
			d[x * 3 + 0] = s[x * 4 + 2];
			d[x * 3 + 1] = s[x * 4 + 1];
			d[x * 3 + 2] = s[x * 4 + 0];
		}
	}
#else
	for (int y = 0; y < height; y++) {
		const uint8_t *s = src + (size_t)y * src_stride;
		uint8_t *d = dst + (size_t)y * dst_stride;
		for (int x = 0; x < width; x++) {
			d[x * 3 + 0] = s[x * 4 + 2];
			d[x * 3 + 1] = s[x * 4 + 1];
			d[x * 3 + 2] = s[x * 4 + 0];
		}
	}
#endif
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
	} else if (strcmp(res, "384x216") == 0) {
		*width = 384;
		*height = 216;
	} else if (strcmp(res, "480x270") == 0) {
		*width = 480;
		*height = 270;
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

/* ------------------------------------------------------------------------ */
/* UDP transport (identical wire format to V10)                             */
/* ------------------------------------------------------------------------ */

static bool send_udp_frame(struct color_enhancement_filter_data *filter,
			   const uint8_t *payload, size_t payload_len)
{
	struct sockaddr_in addr;
	int port;

	pthread_mutex_lock(&filter->mutex);
	addr = filter->target_addr;
	port = filter->target_port;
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
	 * Raw MJPEG over UDP: the JPEG byte stream is sent unchanged, split
	 * only to stay below a conservative Ethernet MTU. The receiver
	 * concatenates payload bytes and parses JPEG SOI/EOI.
	 * No frame IDs, no chunk numbers, no lengths: same as V10.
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
				  (const struct sockaddr *)&addr,
				  (int)sizeof(addr));
		if (sent == SOCKET_ERROR || sent != (int)chunk_len) {
			blog(LOG_DEBUG,
			     "[color-filter] MJPEG UDP frame aborted at byte %llu/%llu (WSA %d)",
			     (unsigned long long)offset,
			     (unsigned long long)payload_len, WSAGetLastError());
			return false;
		}
#else
		ssize_t sent = sendto(filter->udp_socket, payload + offset,
				      chunk_len, 0,
				      (const struct sockaddr *)&addr,
				      sizeof(addr));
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
/*
 * Encode one RGBA frame into the reusable memory stream. The stream keeps
 * its HGLOBAL allocation between frames, so growing it once is enough.
 * Returns true when the stream holds a complete JPEG (SOI..EOI).
 */
static bool wic_encode_jpeg(IWICImagingFactory *factory, IStream *stream,
			    const uint8_t *rgba, int width, int height,
			    int quality, uint8_t **bgr_buffer,
			    size_t *bgr_capacity)
{
	IWICBitmapEncoder *encoder = NULL;
	IWICBitmapFrameEncode *frame = NULL;
	IPropertyBag2 *props = NULL;
	bool ok = false;

	if (!factory || !stream || !rgba || !bgr_buffer || !bgr_capacity ||
	    width <= 0 || height <= 0)
		return false;

	if (quality < 1)
		quality = 1;
	if (quality > 100)
		quality = 100;

	ULARGE_INTEGER empty;
	empty.QuadPart = 0;
	LARGE_INTEGER start;
	start.QuadPart = 0;
	if (FAILED(stream->lpVtbl->SetSize(stream, empty)) ||
	    FAILED(stream->lpVtbl->Seek(stream, start, STREAM_SEEK_SET, NULL)))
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
		VARIANT var;
		opt.pstrName = (LPOLESTR)L"ImageQuality";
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
	/* SetPixelFormat is in/out: only feed BGR if BGR was negotiated. */
	if (!IsEqualGUID(&fmt, &GUID_WICPixelFormat24bppBGR))
		goto cleanup;

	if ((size_t)width > SIZE_MAX / 3 ||
	    (size_t)height > SIZE_MAX / ((size_t)width * 3))
		goto cleanup;

	const UINT stride = (UINT)width * 3u;
	const size_t bgr_size = (size_t)stride * (size_t)height;
	if (bgr_size > UINT_MAX)
		goto cleanup;

	/* +16 bytes: the SSE shuffle stores 16 bytes per 12 useful bytes. */
	if (bgr_size + 16u > *bgr_capacity) {
		uint8_t *grown = (uint8_t *)brealloc(*bgr_buffer, bgr_size + 16u);
		if (!grown)
			goto cleanup;
		*bgr_buffer = grown;
		*bgr_capacity = bgr_size + 16u;
	}

	rgba_to_bgr(rgba, *bgr_buffer, width, height);

	if (FAILED(frame->lpVtbl->WritePixels(frame, (UINT)height, stride,
					     (UINT)bgr_size, *bgr_buffer)))
		goto cleanup;
	if (FAILED(frame->lpVtbl->Commit(frame)))
		goto cleanup;
	if (FAILED(encoder->lpVtbl->Commit(encoder)))
		goto cleanup;

	ok = true;

cleanup:
	if (props)
		props->lpVtbl->Release(props);
	if (frame)
		frame->lpVtbl->Release(frame);
	if (encoder)
		encoder->lpVtbl->Release(encoder);
	return ok;
}

/* Send the JPEG currently stored in the stream, without copying it. */
static bool wic_send_stream(struct color_enhancement_filter_data *filter,
			    IStream *stream)
{
	STATSTG stat = {0};
	HGLOBAL hmem = NULL;
	void *ptr = NULL;
	const uint8_t *jpeg = NULL;
	size_t size = 0;
	bool ok = false;

	if (!stream)
		return false;
	if (FAILED(stream->lpVtbl->Stat(stream, &stat, STATFLAG_NONAME)))
		return false;
	if (stat.cbSize.QuadPart < 4 ||
	    stat.cbSize.QuadPart > (ULONGLONG)SIZE_MAX)
		return false;

	if (FAILED(GetHGlobalFromStream(stream, &hmem)) || !hmem)
		return false;

	ptr = GlobalLock(hmem);
	if (!ptr)
		return false;

	jpeg = (const uint8_t *)ptr;
	size = (size_t)stat.cbSize.QuadPart;
	if (jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[size - 2] == 0xFF &&
	    jpeg[size - 1] == 0xD9) {
		uint64_t t0 = os_gettime_ns();
		ok = send_udp_frame(filter, jpeg, size);
		filter->stat_send_ns += os_gettime_ns() - t0;
		filter->stat_bytes += size;
		if (ok)
			filter->stat_sends++;
	}

	GlobalUnlock(hmem);
	return ok;
}
#endif

/* ------------------------------------------------------------------------ */
/* Latest-frame-wins sender thread (single, sequential: no fragment mixing)  */
/* ------------------------------------------------------------------------ */

static void *network_sender_thread(void *arg)
{
	struct color_enhancement_filter_data *filter =
		(struct color_enhancement_filter_data *)arg;

#ifdef _WIN32
	uint8_t *bgr_buffer = NULL;
	size_t bgr_capacity = 0;
	IWICImagingFactory *wic_factory = NULL;
	IStream *wic_stream = NULL;
	HRESULT com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	bool com_initialized = SUCCEEDED(com_hr);
	if (com_initialized) {
		if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL,
					    CLSCTX_INPROC_SERVER,
					    &IID_IWICImagingFactory,
					    (void **)&wic_factory)))
			wic_factory = NULL;
		if (wic_factory &&
		    FAILED(CreateStreamOnHGlobal(NULL, TRUE, &wic_stream)))
			wic_stream = NULL;
	}
	if (!wic_factory || !wic_stream)
		blog(LOG_ERROR,
		     "[color-filter] WIC initialisation failed: MJPEG output disabled");
#endif

	uint64_t next_stats_ns = os_gettime_ns() + STATS_INTERVAL_NS;

	for (;;) {
		pthread_mutex_lock(&filter->frame_mutex);
		while (!filter->has_new_frame && filter->thread_running)
			pthread_cond_wait(&filter->frame_cond,
					  &filter->frame_mutex);
		if (!filter->thread_running) {
			pthread_mutex_unlock(&filter->frame_mutex);
			break;
		}

		/* Take the newest frame; the render thread keeps building into
		   its own buffer, so it never waits for us. */
		uint8_t *swap = filter->send_buffer;
		filter->send_buffer = filter->frame_buffer;
		filter->frame_buffer = swap;
		filter->has_new_frame = false;

		const size_t size = filter->frame_data_size;
		const int w = filter->frame_width;
		const int h = filter->frame_height;
		const int quality = filter->jpeg_quality;
		pthread_mutex_unlock(&filter->frame_mutex);

		if (size == 0 || w <= 0 || h <= 0 || !filter->send_buffer)
			continue;

#ifdef _WIN32
		uint64_t t0 = os_gettime_ns();
		bool encoded = wic_encode_jpeg(wic_factory, wic_stream,
					       filter->send_buffer, w, h,
					       quality, &bgr_buffer,
					       &bgr_capacity);
		uint64_t t1 = os_gettime_ns();
		if (encoded) {
			filter->stat_encodes++;
			filter->stat_encode_ns += t1 - t0;
			wic_send_stream(filter, wic_stream);
		}
#elif defined(USE_STB_IMAGE_WRITE)
		uint64_t t0 = os_gettime_ns();
		struct jpeg_mem_ctx jpeg = {0};
		if (stbi_write_jpg_to_func(jpeg_write_cb, &jpeg, w, h, 4,
					   filter->send_buffer, quality) &&
		    jpeg.size > 0) {
			uint64_t t1 = os_gettime_ns();
			filter->stat_encodes++;
			filter->stat_encode_ns += t1 - t0;
			if (send_udp_frame(filter, jpeg.data, jpeg.size)) {
				filter->stat_bytes += jpeg.size;
				filter->stat_sends++;
			}
		}
		free(jpeg.data);
#else
		UNUSED_PARAMETER(size);
		UNUSED_PARAMETER(w);
		UNUSED_PARAMETER(h);
		UNUSED_PARAMETER(quality);
#endif

		/* One log line every 5 s: shows where the time actually goes. */
		uint64_t now = os_gettime_ns();
		if (now >= next_stats_ns) {
			const uint32_t caps = filter->stat_captures;
			const uint32_t pubs = filter->stat_publishes;
			const uint32_t encs = filter->stat_encodes;
			const uint32_t sends = filter->stat_sends;
			const double secs =
				(double)STATS_INTERVAL_NS / 1000000000.0;
			const double rb_ms =
				pubs ? (double)filter->stat_readback_ns /
					       (double)pubs / 1000000.0
				     : 0.0;
			const double enc_ms =
				encs ? (double)filter->stat_encode_ns /
					       (double)encs / 1000000.0
				     : 0.0;
			const double snd_ms =
				sends ? (double)filter->stat_send_ns /
						(double)sends / 1000000.0
				      : 0.0;
			const double kb =
				sends ? (double)filter->stat_bytes /
						(double)sends / 1024.0
				      : 0.0;

			blog(LOG_INFO,
			     "[color-filter] V13 cap %.1f/s | publish %.1f/s | readback %.2f ms | jpeg %.2f ms | udp %.2f ms | %.0f KB",
			     (double)caps / secs, (double)pubs / secs, rb_ms,
			     enc_ms, snd_ms, kb);

			filter->stat_captures = 0;
			filter->stat_publishes = 0;
			filter->stat_encodes = 0;
			filter->stat_sends = 0;
			filter->stat_readback_ns = 0;
			filter->stat_encode_ns = 0;
			filter->stat_send_ns = 0;
			filter->stat_bytes = 0;
			next_stats_ns = now + STATS_INTERVAL_NS;
		}
	}

#ifdef _WIN32
	free(bgr_buffer);
	if (wic_stream)
		wic_stream->lpVtbl->Release(wic_stream);
	if (wic_factory)
		wic_factory->lpVtbl->Release(wic_factory);
	if (com_initialized)
		CoUninitialize();
#endif
	return NULL;
}

/* ------------------------------------------------------------------------ */
/* GPU staging ring with deferred readback                                  */
/* ------------------------------------------------------------------------ */

static void destroy_staging(struct color_enhancement_filter_data *filter)
{
	for (size_t i = 0; i < STAGING_SLOTS; i++) {
		if (filter->stage_surf[i]) {
			gs_stagesurface_destroy(filter->stage_surf[i]);
			filter->stage_surf[i] = NULL;
		}
	}
	filter->stage_width = 0;
	filter->stage_height = 0;
	filter->stage_pending = -1;
	filter->stage_next = 0;
	filter->stage_time_ns = 0;
}

static bool ensure_staging(struct color_enhancement_filter_data *filter,
			   uint32_t width, uint32_t height)
{
	if (filter->stage_width == width && filter->stage_height == height &&
	    filter->stage_surf[0])
		return true;

	destroy_staging(filter);

	for (size_t i = 0; i < STAGING_SLOTS; i++) {
		filter->stage_surf[i] =
			gs_stagesurface_create(width, height, GS_RGBA);
		if (!filter->stage_surf[i]) {
			destroy_staging(filter);
			blog(LOG_ERROR,
			     "[color-filter] staging surface creation failed (%ux%u)",
			     width, height);
			return false;
		}
	}

	filter->stage_width = width;
	filter->stage_height = height;
	filter->stage_pending = -1;
	filter->stage_next = 0;
	return true;
}

static void publish_rgba_frame(struct color_enhancement_filter_data *filter,
			       const uint8_t *mapped, uint32_t linesize,
			       uint32_t width, uint32_t height)
{
	const size_t row_bytes = (size_t)width * 4u;
	const size_t needed = row_bytes * (size_t)height;

	if (!mapped || !filter->build_buffer ||
	    needed > filter->buffer_capacity)
		return;

	/* Compact into our own buffer so line padding never reaches the
	   encoder, then hand ownership to the sender by pointer swap. */
	for (uint32_t y = 0; y < height; y++) {
		memcpy(filter->build_buffer + (size_t)y * row_bytes,
		       mapped + (size_t)y * (size_t)linesize, row_bytes);
	}

	pthread_mutex_lock(&filter->frame_mutex);
	uint8_t *tmp = filter->build_buffer;
	filter->build_buffer = filter->frame_buffer;
	filter->frame_buffer = tmp;
	filter->frame_data_size = needed;
	filter->frame_width = (int)width;
	filter->frame_height = (int)height;
	filter->has_new_frame = true;
	pthread_cond_signal(&filter->frame_cond);
	pthread_mutex_unlock(&filter->frame_mutex);

	filter->stat_publishes++;
}

/*
 * Map the surface filled during the previous render call. The GPU has had a
 * full frame to finish the staging copy, so this does not block the render
 * thread the way an immediate flush+map does.
 */
static void harvest_pending_frame(struct color_enhancement_filter_data *filter)
{
	const int idx = filter->stage_pending;
	if (idx < 0 || idx >= STAGING_SLOTS)
		return;

	/* Give the GPU at least half a capture interval before mapping, so a
	   second render pass of the same video frame cannot turn the deferred
	   readback back into an immediate one. */
	if (filter->stage_time_ns &&
	    os_gettime_ns() - filter->stage_time_ns < filter->harvest_delay_ns)
		return;

	gs_stagesurf_t *surf = filter->stage_surf[idx];
	const uint32_t width = filter->stage_width;
	const uint32_t height = filter->stage_height;
	filter->stage_pending = -1;

	if (!surf || !width || !height)
		return;

	uint64_t t0 = os_gettime_ns();
	uint8_t *mapped = NULL;
	uint32_t linesize = 0;

	if (gs_stagesurface_map(surf, &mapped, &linesize) && mapped) {
		publish_rgba_frame(filter, mapped, linesize, width, height);
		gs_stagesurface_unmap(surf);
	}

	filter->stat_readback_ns += os_gettime_ns() - t0;
}

/* ------------------------------------------------------------------------ */
/* OBS callbacks                                                            */
/* ------------------------------------------------------------------------ */

static const char *color_filter_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Ultra-low Latency Color Enhancement";
}

static void cache_shader_params(struct color_enhancement_filter_data *filter)
{
	if (!filter->effect)
		return;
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
}

static void color_filter_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "jpeg_quality", 70);
	obs_data_set_default_int(settings, "max_fps", 360);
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
	obs_property_list_add_string(res_list, "384x216 (16:9) - light",
				     "384x216");
	obs_property_list_add_string(res_list, "480x270 (16:9) - light",
				     "480x270");
	obs_property_list_add_string(res_list, "512x512 (1:1)", "512x512");
	obs_property_list_add_string(
		res_list, "512x288 (16:9) - Balanced * High Bandwidth",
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
	obs_properties_add_text(
		net_group, "v13_tip",
		"V13: set OBS video FPS >= target. 60-65 JPEG quality and a light "
		"resolution keep 360 FPS reachable while gaming.",
		OBS_TEXT_INFO);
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
	obs_properties_add_group(props, "advanced_group", "Advanced",
				 OBS_GROUP_NORMAL, adv_group);

	return props;
}

static void color_filter_update(void *data, obs_data_t *settings)
{
	struct color_enhancement_filter_data *filter =
		(struct color_enhancement_filter_data *)data;

	const char *ip = obs_data_get_string(settings, "target_ip");
	if (ip)
		snprintf(filter->target_ip, sizeof(filter->target_ip), "%s", ip);
	else
		filter->target_ip[0] = '\0';

	const int port = (int)obs_data_get_int(settings, "target_port");

	pthread_mutex_lock(&filter->frame_mutex);
	filter->jpeg_quality = (int)obs_data_get_int(settings, "jpeg_quality");
	pthread_mutex_unlock(&filter->frame_mutex);

	int max_fps = (int)obs_data_get_int(settings, "max_fps");
	if (max_fps < 1)
		max_fps = 1;
	else if (max_fps > 360)
		max_fps = 360;
	filter->capture_interval_ns =
		(max_fps > 0) ? (1000000000ULL / (uint64_t)max_fps) : 0;
	filter->harvest_delay_ns = filter->capture_interval_ns / 2u;
	filter->next_capture_ns = 0;

	const int fov = (int)obs_data_get_int(settings, "fov_crop");
	filter->fov_crop = (fov > 1) ? fov : 1;

	filter->enable_network_output =
		obs_data_get_bool(settings, "enable_network_output");
	filter->enable_crop_zoom =
		obs_data_get_bool(settings, "enable_crop_zoom");

	const float zoom = (float)obs_data_get_double(settings, "zoom_level");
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
	    obs_data_has_default_value(settings, "shadow_rejection"))
		filter->shadow_rejection =
			(float)obs_data_get_double(settings, "shadow_rejection");
	else
		filter->shadow_rejection = 0.15f;

	if (obs_data_has_user_value(settings, "contrast_crush") ||
	    obs_data_has_default_value(settings, "contrast_crush"))
		filter->contrast_crush =
			(float)obs_data_get_double(settings, "contrast_crush");
	else
		filter->contrast_crush = 1.0f;

	const char *res = obs_data_get_string(settings, "output_resolution");
	int w = 512;
	int h = 288;
	parse_output_resolution(res, &w, &h);

	pthread_mutex_lock(&filter->mutex);
	filter->target_port = port;
	filter->output_width = w;
	filter->output_height = h;

	if (filter->target_ip[0] != '\0' && port > 0 && port <= 65535) {
		memset(&filter->target_addr, 0, sizeof(filter->target_addr));
		filter->target_addr.sin_family = AF_INET;
		filter->target_addr.sin_port = htons((uint16_t)port);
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
		(struct color_enhancement_filter_data *)bzalloc(
			sizeof(struct color_enhancement_filter_data));
	filter->context = context;

	filter->jpeg_quality = 70;
	filter->fov_crop = 800;
	filter->output_width = 512;
	filter->output_height = 288;
	filter->zoom_level = 1.0f;
	filter->enhancement_strength = 1.0f;
	filter->shadow_rejection = 0.15f;
	filter->contrast_crush = 1.0f;
	filter->stage_pending = -1;
	filter->stage_next = 0;
	filter->capture_interval_ns = 1000000000ULL / 360ULL;

	pthread_mutex_init(&filter->mutex, NULL);
	pthread_mutex_init(&filter->frame_mutex, NULL);
	pthread_cond_init(&filter->frame_cond, NULL);

	/* One allocation for the whole session: no malloc in the frame path. */
	filter->buffer_capacity =
		(size_t)MAX_OUTPUT_WIDTH * (size_t)MAX_OUTPUT_HEIGHT * 4u;
	filter->build_buffer = (uint8_t *)bmalloc(filter->buffer_capacity);
	filter->frame_buffer = (uint8_t *)bmalloc(filter->buffer_capacity);
	filter->send_buffer = (uint8_t *)bmalloc(filter->buffer_capacity);
	if (!filter->build_buffer || !filter->frame_buffer ||
	    !filter->send_buffer) {
		blog(LOG_ERROR,
		     "[color-filter] frame buffer allocation failed");
		filter->buffer_capacity = 0;
	}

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
			   (const char *)&sndbuf, (int)sizeof(sndbuf));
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
	if (pthread_create(&filter->network_thread, NULL,
			   network_sender_thread, filter) == 0) {
		filter->network_thread_started = true;
	} else {
		filter->thread_running = false;
		blog(LOG_ERROR,
		     "[color-filter] failed to start UDP sender thread");
	}

	color_filter_update(filter, settings);
	return filter;
}

static void color_filter_destroy(void *data)
{
	struct color_enhancement_filter_data *filter =
		(struct color_enhancement_filter_data *)data;
	if (!filter)
		return;

	pthread_mutex_lock(&filter->frame_mutex);
	filter->thread_running = false;
	pthread_cond_signal(&filter->frame_cond);
	pthread_mutex_unlock(&filter->frame_mutex);
	if (filter->network_thread_started)
		pthread_join(filter->network_thread, NULL);

#ifdef _WIN32
	if (filter->udp_socket != INVALID_SOCKET)
		closesocket(filter->udp_socket);
	WSACleanup();
#else
	if (filter->udp_socket >= 0)
		close(filter->udp_socket);
#endif

	obs_enter_graphics();
	destroy_staging(filter);
	if (filter->texrender)
		gs_texrender_destroy(filter->texrender);
	if (filter->effect)
		gs_effect_destroy(filter->effect);
	obs_leave_graphics();

	bfree(filter->build_buffer);
	bfree(filter->frame_buffer);
	bfree(filter->send_buffer);
	pthread_cond_destroy(&filter->frame_cond);
	pthread_mutex_destroy(&filter->frame_mutex);
	pthread_mutex_destroy(&filter->mutex);
	bfree(filter);
}

static void color_filter_video_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(seconds);
}

static void set_effect_params(struct color_enhancement_filter_data *filter,
			      uint32_t src_w, uint32_t src_h)
{
	struct vec2 uv_scale = {1.0f, 1.0f};
	struct vec2 uv_offset = {0.0f, 0.0f};

	if (src_w > 0 && src_h > 0 && filter->fov_crop > 0) {
		const float crop_w = (float)filter->fov_crop;
		const float crop_h = (float)filter->fov_crop;
		if (crop_w < (float)src_w)
			uv_scale.x = crop_w / (float)src_w;
		if (crop_h < (float)src_h)
			uv_scale.y = crop_h / (float)src_h;
	}

	if (filter->enable_crop_zoom && filter->zoom_level > 1.0f) {
		const float inv_z = 1.0f / filter->zoom_level;
		uv_scale.x *= inv_z;
		uv_scale.y *= inv_z;
	}

	uv_offset.x = (1.0f - uv_scale.x) * 0.5f;
	uv_offset.y = (1.0f - uv_scale.y) * 0.5f;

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
}

static void color_filter_video_render(void *data, gs_effect_t *effect)
{
	struct color_enhancement_filter_data *filter =
		(struct color_enhancement_filter_data *)data;
	UNUSED_PARAMETER(effect);

	obs_source_t *target = obs_filter_get_target(filter->context);
	const uint32_t src_w = target ? obs_source_get_base_width(target) : 0;
	const uint32_t src_h = target ? obs_source_get_base_height(target) : 0;

	if (!filter->effect) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	/* Deferred readback: map last frame's copy before queueing any new
	   GPU work, so the copy is already finished and does not stall.
	   Done before the filter pass so it cannot interfere with libobs'
	   internal begin/end state. */
	if (filter->enable_network_output)
		harvest_pending_frame(filter);

	if (!obs_source_process_filter_begin(filter->context, GS_RGBA,
					     OBS_ALLOW_DIRECT_RENDERING))
		return;

	set_effect_params(filter, src_w, src_h);

	/* Draw the filtered source to the screen/stream as before. */
	obs_source_process_filter_end(filter->context, filter->effect, 0, 0);

	if (!filter->enable_network_output || !filter->texrender)
		return;
	if (src_w == 0 || src_h == 0)
		return;

	pthread_mutex_lock(&filter->mutex);
	const uint32_t out_w = (uint32_t)filter->output_width;
	const uint32_t out_h = (uint32_t)filter->output_height;
	pthread_mutex_unlock(&filter->mutex);
	if (out_w == 0 || out_h == 0 ||
	    out_w > (uint32_t)MAX_OUTPUT_WIDTH ||
	    out_h > (uint32_t)MAX_OUTPUT_HEIGHT)
		return;

	/* Drift-correcting pacing: keeps the requested rate instead of slowly
	   losing time to OBS tick quantisation. */
	const uint64_t now = os_gettime_ns();
	if (filter->capture_interval_ns > 0) {
		if (filter->next_capture_ns == 0)
			filter->next_capture_ns = now;
		if (now < filter->next_capture_ns)
			return;
		filter->next_capture_ns += filter->capture_interval_ns;
		if (filter->next_capture_ns <= now)
			filter->next_capture_ns = now + filter->capture_interval_ns;
	}

	if (!ensure_staging(filter, out_w, out_h))
		return;

	gs_texrender_reset(filter->texrender);
	gs_blend_state_push();
	gs_reset_blend_state();
	gs_matrix_push();
	gs_projection_push();

	if (gs_texrender_begin(filter->texrender, out_w, out_h)) {
		struct vec4 clear_color = {0};
		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
		gs_ortho(0.0f, (float)src_w, 0.0f, (float)src_h, -100.0f,
			 100.0f);
		obs_source_video_render(target);
		gs_texrender_end(filter->texrender);

		gs_texture_t *tex = gs_texrender_get_texture(filter->texrender);
		const int slot = filter->stage_next;
		gs_stagesurf_t *surf = filter->stage_surf[slot];
		if (tex && surf) {
			/* No flush/map here: read back on the next render call. */
			gs_stage_texture(surf, tex);
			filter->stage_pending = slot;
			filter->stage_time_ns = os_gettime_ns();
			filter->stage_next =
				(slot + 1) % STAGING_SLOTS;
			filter->stat_captures++;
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
