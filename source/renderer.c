#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include "config.h"
#include "../thirdparty/nob.h"
#include "../thirdparty/SDL2/SDL.h"
#include "../thirdparty/glad/glad.h"
#include "../thirdparty/libavformat/avformat.h"
#include "../thirdparty/libavcodec/avcodec.h"
#include "../thirdparty/libavcodec/bsf.h"
#include "../thirdparty/libswscale/swscale.h"
#include "../thirdparty/libavutil/imgutils.h"
#include "../thirdparty/libavutil/frame.h"
#include "../thirdparty/libavutil/hwcontext.h"
#include "../thirdparty/libswresample/swresample.h"
#include "../thirdparty/libavutil/opt.h"
#include "../thirdparty/libavutil/channel_layout.h"
#include "../thirdparty/libavutil/time.h"
#include "../thirdparty/libavfilter/avfilter.h"
#include "../thirdparty/libavfilter/buffersrc.h"
#include "../thirdparty/libavfilter/buffersink.h"
#include "../thirdparty/ass/ass.h"

#define VIDEO_PKT_QUEUE_CAP 128
#define AUDIO_PKT_QUEUE_CAP 256

typedef struct {
    AVPacket* pkts;
    int capacity;
    int size;
    int r;
    int w;
} PacketQueue;

typedef struct {
    GLuint y;
    GLuint u;
    GLuint v;
} YUVTextures;

typedef struct {
    const char* vert_src;
    const char* frag_src;
    const char* shader_name;
} Shader;

typedef struct {
    SDL_Window* window;
    SDL_GLContext gl_context;
    YUVTextures yuv_textures;
    GLuint subtitle_texture;
    GLuint overlay_shader_program;
    Shader* overlay_shader;
    GLuint overlay_framebuffer;
    GLuint overlay_texture;
    int width;
    int height;
    int video_ready;
    
    bool overlay_shader_apply_to_subs;
    bool overlay_shader_include_letterbox;

    AVFormatContext* fmt_ctx;
    AVCodecContext* video_ctx;
    int video_stream_index;
    struct SwsContext* sws_ctx;
    enum AVPixelFormat sws_src_pix_fmt;
    AVRational video_time_base;

    AVCodecContext* audio_ctx;
    int audio_stream_index;
    SwrContext* swr_ctx;
    AVBSFContext* spdif_bsf;
    int spdif_manual;
    SDL_AudioDeviceID audio_dev;
    SDL_AudioSpec audio_spec;
    AVFrame* audio_frame;
    uint8_t* audio_buf;
    int audio_buf_size;
    float audio_volume;
    AVRational audio_time_base;
    double audio_clock_base;
    double audio_clock_pts;
    double start_time;
    int start_time_set;
    int64_t audio_base_samples;
    int64_t audio_samples_written;
    int audio_clock_valid;
    double last_time;
    int os_passthrough;
    int passthrough_active;
    int passthrough_no_digital_device;
    int night_mode;
    float night_env;
    float night_gain;
    int ambient_glow;
    SDL_Color ambient_top[AMBIENT_ZONES];
    SDL_Color ambient_bottom[AMBIENT_ZONES];
    SDL_Color ambient_left[AMBIENT_ZONES];
    SDL_Color ambient_right[AMBIENT_ZONES];

    AVCodecContext* subtitle_ctx;
    int subtitle_stream_index;
    ASS_Library* ass_lib;
    ASS_Renderer* ass_renderer;
    ASS_Track* ass_track;
    int subtitle_texture_valid;

    double  playback_speed;
    double  current_time;
    Uint32  clock_start_ticks;
    Uint32  clock_pause_ticks;
    int64_t clock_pause_accum;
    int clock_paused;
    double clock_start_time;

    int seeking;

    AVFrame* frame;
    AVFrame* yuv_frame;
    uint8_t* yuv_buffer;

    int* audio_streams;
    char** audio_names;
    int audio_count;
    int current_audio;

    int* subtitle_streams;
    char** subtitle_names;
    int subtitle_count;
    int current_subtitle;

    PacketQueue video_pktq;
    PacketQueue audio_pktq;
    AVPacket pending_pkt;
    int pending_valid;

    double frame_history[32];
    int frame_history_size;
    int frame_history_pos;

    char subtitle_override_font[128];
    uint32_t subtitle_override_color_rgb;
    int subtitle_override_size;
    int subtitle_override_margin_bottom;
    int64_t subtitle_offset_ms;

    AVBufferRef* hw_device_ctx;
    enum AVPixelFormat hw_pix_fmt;
    enum AVHWDeviceType hw_device_type;
    char hw_device_name[32];
    char current_filename[512];
    int hw_bad_frame_count;
    int hw_disabled;
    int hw_backend_marked;

    AVFilterGraph* filter_graph;
    AVFilterContext* buffersrc_ctx;
    AVFilterContext* buffersink_ctx;
    AVFrame* filtered_frame;

    unsigned int ar_x, ar_y;
    int zoom_percent;
    int desired_win_w, desired_win_h;

    double audio_queue_target_sec;
    int    avsync_delay_cap_ms;
    Uint32 target_frame_ms;
} VideoRenderer;

static void pkt_queue_init(PacketQueue* q, int capacity) {
    q->pkts = (AVPacket*)calloc((size_t)capacity, sizeof(AVPacket));
    q->capacity = capacity;
    q->size = 0;
    q->r = 0;
    q->w = 0;
}

static void pkt_queue_clear(PacketQueue* q) {
    if (!q || !q->pkts) return;
    for (int i = 0; i < q->capacity; i++) {
        av_packet_unref(&q->pkts[i]);
    }
    q->size = 0;
    q->r = 0;
    q->w = 0;
}

static void pkt_queue_free(PacketQueue* q) {
    if (!q || !q->pkts) return;
    pkt_queue_clear(q);
    free(q->pkts);
    q->pkts = NULL;
    q->capacity = 0;
}

extern int hw_cache_has(const char* name);
extern void hw_cache_mark_success(const char* name);
void vr_select_audio_track(VideoRenderer* vr, int idx);

extern char flash_text[256];
extern Uint32 flash_until;
extern float flash_alpha;

static void vr_flash_major_error(const char* msg) {
    if (!msg || !msg[0]) return;
    snprintf(flash_text, sizeof(flash_text), "%s", msg);
    flash_until = SDL_GetTicks() + 1400;
    flash_alpha = 1.0f;
}

static int pkt_queue_is_full(PacketQueue* q) {
    return q && q->size >= q->capacity;
}

static int pkt_queue_is_empty(PacketQueue* q) {
    return !q || q->size == 0;
}

static int pkt_queue_push(PacketQueue* q, const AVPacket* pkt) {
    if (!q || !pkt || pkt_queue_is_full(q)) return 0;
    av_packet_ref(&q->pkts[q->w], pkt);
    q->w = (q->w + 1) % q->capacity;
    q->size++;
    return 1;
}

static int pkt_queue_pop(PacketQueue* q, AVPacket* out) {
    if (!q || !out || pkt_queue_is_empty(q)) return 0;
    av_packet_move_ref(out, &q->pkts[q->r]);
    q->r = (q->r + 1) % q->capacity;
    q->size--;
    return 1;
}

#ifdef _WIN32
#include <wtypes.h>
#include <mmdeviceapi.h>
static int amp_audio_device_supports_passthrough(void) {
    static const CLSID s_CLSID_MMDeviceEnumerator =
        {0xBCDE0395u,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
    static const IID s_IID_IMMDeviceEnumerator =
        {0xA95664D2u,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
    static const PROPERTYKEY s_PKEY_FormFactor = {
        {0x1DA5D803u,0xD492,0x4EDD,{0x8C,0x23,0xE0,0xC0,0xFF,0xEE,0x7F,0x0E}}, 0
    };
    IMMDeviceEnumerator* enumerator = NULL;
    IMMDevice* device = NULL;
    IPropertyStore* props = NULL;
    PROPVARIANT var;
    int result = 0;
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) goto done;

    hr = CoCreateInstance(&s_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &s_IID_IMMDeviceEnumerator, (void**)&enumerator);
    if (FAILED(hr)) goto done;
    hr = enumerator->lpVtbl->GetDefaultAudioEndpoint(enumerator, eRender, eMultimedia, &device);
    if (FAILED(hr)) goto done;
    hr = device->lpVtbl->OpenPropertyStore(device, STGM_READ, &props);
    if (FAILED(hr)) goto done;
    PropVariantInit(&var);
    hr = props->lpVtbl->GetValue(props, &s_PKEY_FormFactor, &var);
    if (SUCCEEDED(hr) && var.vt == VT_UI4) {
        result = (var.uintVal == 7 || var.uintVal == 8 || var.uintVal == 9);
    }
    PropVariantClear(&var);
done:
    if (props)      props->lpVtbl->Release(props);
    if (device)     device->lpVtbl->Release(device);
    if (enumerator) enumerator->lpVtbl->Release(enumerator);
    CoUninitialize();
    return result;
}
#else
static int amp_audio_device_supports_passthrough(void) { return 0; }
#endif

static int amp_iec61937_wrap(enum AVCodecID codec_id, const uint8_t *data, int size,
                             uint8_t *out_buf, int out_buf_size) {
    int frame_size, data_type;
    switch (codec_id) {
        case AV_CODEC_ID_AC3:   frame_size = 6144;  data_type = 1;  break;
        case AV_CODEC_ID_EAC3:  frame_size = 24576; data_type = 21; break;
        case AV_CODEC_ID_DTS:
            if      (size <= 512)  { frame_size = 2048;  data_type = 11; }
            else if (size <= 1024) { frame_size = 4096;  data_type = 12; }
            else                   { frame_size = 8192;  data_type = 13; }
            break;
        default: return 0;
    }
    if (out_buf_size < frame_size || size + 8 > frame_size) return 0;

    memset(out_buf, 0, frame_size);
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
    out_buf[0] = 0xF8; out_buf[1] = 0x72;
    out_buf[2] = 0x4E; out_buf[3] = 0x1F;
    out_buf[4] = (data_type >> 8) & 0xFF; out_buf[5] = data_type & 0xFF;
    unsigned int lb = (unsigned int)size * 8;
    out_buf[6] = (lb >> 8) & 0xFF;        out_buf[7] = lb & 0xFF;
    memcpy(out_buf + 8, data, size);
#else
    out_buf[0] = 0x72; out_buf[1] = 0xF8;
    out_buf[2] = 0x1F; out_buf[3] = 0x4E;
    out_buf[4] = data_type & 0xFF; out_buf[5] = (data_type >> 8) & 0xFF;
    unsigned int lb = (unsigned int)size * 8;
    out_buf[6] = lb & 0xFF;        out_buf[7] = (lb >> 8) & 0xFF;
    for (int i = 0; i < size - 1; i += 2) {
        out_buf[8 + i]     = data[i + 1];
        out_buf[8 + i + 1] = data[i];
    }
    if (size & 1) { out_buf[8 + size - 1] = data[size - 1]; out_buf[8 + size] = 0; }
#endif
    return frame_size;
}

int vr_audio_codec_supports_passthrough(enum AVCodecID codec_id) {
    switch (codec_id) {
        case AV_CODEC_ID_AC3:
        case AV_CODEC_ID_EAC3:
        case AV_CODEC_ID_DTS:
        case AV_CODEC_ID_TRUEHD:
            return 1;
        default:
            return 0;
    }
}

static int vr_audio_should_passthrough(VideoRenderer* vr) {
    if (!vr || !vr->audio_ctx) return 0;
    if (!vr->os_passthrough) return 0;
    return vr_audio_codec_supports_passthrough(vr->audio_ctx->codec_id);
}

static double vr_get_audio_queue_seconds(VideoRenderer* vr) {
    if (!vr || !vr->audio_dev || vr->audio_spec.freq <= 0) return 0.0;
    uint32_t queued = SDL_GetQueuedAudioSize(vr->audio_dev);
    int bytes_per_sample = (SDL_AUDIO_BITSIZE(vr->audio_spec.format) / 8) * (int)vr->audio_spec.channels;
    if (bytes_per_sample <= 0) return 0.0;
    int queued_samples = (int)(queued / bytes_per_sample);
    return (double)queued_samples / (double)vr->audio_spec.freq;
}

static double vr_get_audio_clock(VideoRenderer* vr) {
    if (!vr || !vr->audio_dev || !vr->audio_clock_valid) return 0.0;
    double queued_seconds = vr_get_audio_queue_seconds(vr);
    double queued_media = queued_seconds * vr->playback_speed;
    double t = vr->audio_clock_pts - queued_media;
    return t < 0.0 ? 0.0 : t;
}

double vr_get_master_time(VideoRenderer* vr) {
    if (!vr) return 0.0;
    Uint32 now_ticks = vr->clock_paused ? vr->clock_pause_ticks : SDL_GetTicks();
    int64_t elapsed   = (int64_t)now_ticks - (int64_t)vr->clock_start_ticks;
    int64_t active_ms = elapsed - (int64_t)vr->clock_pause_accum;
    if (active_ms < 0) active_ms = 0;
    double t = vr->clock_start_time + ((double)active_ms / 1000.0) * vr->playback_speed;
    return t < 0.0 ? 0.0 : t;
}

static void vr_free_track_lists(VideoRenderer* vr) {
    if (!vr) return;
    for (int i = 0; i < vr->audio_count; i++) free(vr->audio_names[i]);
    free(vr->audio_names);
    free(vr->audio_streams);
    vr->audio_names = NULL;
    vr->audio_streams = NULL;
    vr->audio_count = 0;
    vr->current_audio = -1;

    for (int i = 0; i < vr->subtitle_count; i++) free(vr->subtitle_names[i]);
    free(vr->subtitle_names);
    free(vr->subtitle_streams);
    vr->subtitle_names = NULL;
    vr->subtitle_streams = NULL;
    vr->subtitle_count = 0;
    vr->current_subtitle = -1;
}

static void vr_reset_stream(VideoRenderer* vr) {
    if (!vr) return;
    if (vr->subtitle_texture) {
        glDeleteTextures(1, &vr->subtitle_texture);
        vr->subtitle_texture = 0;
        vr->subtitle_texture_valid = 0;
    }
    if (vr->yuv_textures.y) {
        glDeleteTextures(1, &vr->yuv_textures.y);
        vr->yuv_textures.y = 0;
    }
    if (vr->yuv_textures.u) {
        glDeleteTextures(1, &vr->yuv_textures.u);
        vr->yuv_textures.u = 0;
    }
    if (vr->yuv_textures.v) {
        glDeleteTextures(1, &vr->yuv_textures.v);
        vr->yuv_textures.v = 0;
    }
    if (vr->frame) {
        av_frame_free(&vr->frame);
        vr->frame = NULL;
    }
    if (vr->yuv_frame) {
        av_frame_free(&vr->yuv_frame);
        vr->yuv_frame = NULL;
    }
    if (vr->yuv_buffer) {
        free(vr->yuv_buffer);
        vr->yuv_buffer = NULL;
    }
    if (vr->sws_ctx) {
        sws_freeContext(vr->sws_ctx);
        vr->sws_ctx = NULL;
        vr->sws_src_pix_fmt = AV_PIX_FMT_NONE;
    }
    if (vr->video_ctx) {
        avcodec_free_context(&vr->video_ctx);
        vr->video_ctx = NULL;
    }

    if (vr->audio_dev) {
        SDL_PauseAudioDevice(vr->audio_dev, 1);
        Uint32 drain_start = SDL_GetTicks();
        while (SDL_GetQueuedAudioSize(vr->audio_dev) > 0 && SDL_GetTicks() - drain_start < 200)
            SDL_Delay(5);
        SDL_ClearQueuedAudio(vr->audio_dev);
    }
    if (vr->audio_frame) {
        av_frame_free(&vr->audio_frame);
        vr->audio_frame = NULL;
    }
    if (vr->spdif_bsf) {
        av_bsf_free(&vr->spdif_bsf);
        vr->spdif_bsf = NULL;
    }
    if (vr->audio_buf) {
        free(vr->audio_buf);
        vr->audio_buf = NULL;
        vr->audio_buf_size = 0;
    }
    vr->audio_clock_base = 0.0;
    vr->audio_clock_pts = 0.0;
    vr->start_time = 0.0;
    vr->start_time_set = 0;
    vr->audio_base_samples = 0;
    vr->audio_samples_written = 0;
    vr->audio_clock_valid = 0;
    vr->passthrough_active = 0;
    vr->night_env = 0.0f;
    vr->night_gain = 1.0f;
    if (vr->swr_ctx) {
        swr_free(&vr->swr_ctx);
        vr->swr_ctx = NULL;
    }
    if (vr->audio_ctx) {
        avcodec_free_context(&vr->audio_ctx);
        vr->audio_ctx = NULL;
    }

    if (vr->subtitle_ctx) {
        avcodec_free_context(&vr->subtitle_ctx);
        vr->subtitle_ctx = NULL;
    }
    if (vr->ass_track) {
        ass_free_track(vr->ass_track);
        vr->ass_track = NULL;
    }
    if (vr->ass_renderer) {
        ass_renderer_done(vr->ass_renderer);
        vr->ass_renderer = NULL;
    }
    if (vr->ass_lib) {
        ass_library_done(vr->ass_lib);
        vr->ass_lib = NULL;
    }

    if (vr->hw_device_ctx) {
        av_buffer_unref(&vr->hw_device_ctx);
        vr->hw_device_ctx = NULL;
        vr->hw_pix_fmt = AV_PIX_FMT_NONE;
        vr->hw_device_type = AV_HWDEVICE_TYPE_NONE;
        vr->hw_device_name[0] = '\0';
    }

    if (vr->filtered_frame) {
        av_frame_free(&vr->filtered_frame);
        vr->filtered_frame = NULL;
    }
    if (vr->filter_graph) {
        avfilter_graph_free(&vr->filter_graph);
        vr->filter_graph = NULL;
        vr->buffersrc_ctx = NULL;
        vr->buffersink_ctx = NULL;
    }

    if (vr->pending_valid) {
        av_packet_unref(&vr->pending_pkt);
        vr->pending_valid = 0;
    }
    pkt_queue_clear(&vr->video_pktq);
    pkt_queue_clear(&vr->audio_pktq);

    if (vr->fmt_ctx) {
        avformat_close_input(&vr->fmt_ctx);
        vr->fmt_ctx = NULL;
    }

    vr_free_track_lists(vr);
    vr->video_stream_index = -1;
    vr->audio_stream_index = -1;
    vr->subtitle_stream_index = -1;
    vr->video_time_base = (AVRational){0, 1};
    vr->audio_time_base = (AVRational){0, 1};
    vr->width = 0;
    vr->height = 0;
    vr->video_ready = 0;
    vr->current_time = 0.0;
    vr->last_time = 0.0;
    vr->subtitle_offset_ms = 0;
    vr->zoom_percent = 100;
    vr->clock_start_ticks = SDL_GetTicks();
    vr->clock_pause_ticks = 0;
    vr->clock_pause_accum = 0;
    vr->clock_paused = 0;
    vr->clock_start_time = 0.0;
}

static char* vr_dup_stream_name(const AVStream* stream, const char* kind) {
    const AVDictionaryEntry* lang = av_dict_get(stream->metadata, "language", NULL, 0);
    const AVDictionaryEntry* title = av_dict_get(stream->metadata, "title", NULL, 0);
    const char* codec = avcodec_get_name(stream->codecpar->codec_id);
    char buf[256];
    if (title && title->value && title->value[0]) {
        snprintf(buf, sizeof(buf), "%s", title->value);
    } else if (lang && lang->value && lang->value[0]) {
        snprintf(buf, sizeof(buf), "%s (%s)", lang->value, codec);
    } else {
        snprintf(buf, sizeof(buf), "%s (%s)", kind, codec);
    }
    return strdup(buf);
}

static void vr_add_track(VideoRenderer* vr, int is_audio, int stream_index, const char* name) {
    if (is_audio) {
        int*   s = (int*)  realloc(vr->audio_streams, sizeof(int)   * (vr->audio_count + 1));
        if (!s) return;
        vr->audio_streams = s;
        char** n = (char**)realloc(vr->audio_names,   sizeof(char*) * (vr->audio_count + 1));
        if (!n) return;
        vr->audio_names = n;
        vr->audio_streams[vr->audio_count] = stream_index;
        vr->audio_names[vr->audio_count]   = strdup(name);
        vr->audio_count++;
    } else {
        int*   s = (int*)  realloc(vr->subtitle_streams, sizeof(int)   * (vr->subtitle_count + 1));
        if (!s) return;
        vr->subtitle_streams = s;
        char** n = (char**)realloc(vr->subtitle_names,   sizeof(char*) * (vr->subtitle_count + 1));
        if (!n) return;
        vr->subtitle_names = n;
        vr->subtitle_streams[vr->subtitle_count] = stream_index;
        vr->subtitle_names[vr->subtitle_count]   = strdup(name);
        vr->subtitle_count++;
    }
}

static int vr_subtitle_style_mode(VideoRenderer* vr) {
    if (!vr || vr->current_subtitle < 0 || vr->subtitle_stream_index < 0 || !vr->fmt_ctx) return 0;
    enum AVCodecID codec_id = vr->fmt_ctx->streams[vr->subtitle_stream_index]->codecpar->codec_id;
    if (codec_id == AV_CODEC_ID_ASS || codec_id == AV_CODEC_ID_SSA) return 2;
    return 1;
}

static void subtitle_build_override_tags(VideoRenderer* vr, char* out, size_t out_size, int include_position) {
    if (!vr || !out || out_size == 0) return;
    int y = vr->height - vr->subtitle_override_margin_bottom;
    if (y < 0) y = 0;
    unsigned r = (vr->subtitle_override_color_rgb >> 16) & 0xFF;
    unsigned g = (vr->subtitle_override_color_rgb >> 8) & 0xFF;
    unsigned b = vr->subtitle_override_color_rgb & 0xFF;

    if (include_position) {
        snprintf(out, out_size,
                 "{\\fn%s\\fs%d\\1c&H%02X%02X%02X&\\an2\\pos(%d,%d)}",
                 vr->subtitle_override_font,
                 vr->subtitle_override_size,
                 b, g, r,
                 vr->width / 2,
                 y);
    } else {
        snprintf(out, out_size,
                 "{\\fn%s\\fs%d\\1c&H%02X%02X%02X&}",
                 vr->subtitle_override_font,
                 vr->subtitle_override_size,
                 b, g, r);
    }
}

static void subtitle_inject_tags_into_dialogue(const char* ass_line, const char* tags, char* out, size_t out_size) {
    if (!ass_line || !tags || !out || out_size == 0) return;

    const char* dialogue = strstr(ass_line, "Dialogue:");
    if (!dialogue) {
        snprintf(out, out_size, "%s", ass_line);
        return;
    }

    const char* colon = strchr(dialogue, ':');
    if (!colon) {
        snprintf(out, out_size, "%s", ass_line);
        return;
    }

    const char* text_start = colon + 1;
    int commas = 0;
    while (*text_start && commas < 9) {
        if (*text_start == ',') commas++;
        text_start++;
    }

    if (commas < 9) {
        snprintf(out, out_size, "%s", ass_line);
        return;
    }

    const char* text_insert = text_start;
    while (*text_insert == ' ' || *text_insert == '\t') text_insert++;
    while (*text_insert == '{') {
        const char* close = strchr(text_insert, '}');
        if (!close) break;
        text_insert = close + 1;
        while (*text_insert == ' ' || *text_insert == '\t') text_insert++;
    }

    int head_len = (int)(text_insert - ass_line);
    snprintf(out, out_size, "%.*s%s%s", head_len, ass_line, tags, text_insert);
}

static void vr_queue_audio(VideoRenderer* vr, AVFrame* frame) {
    if (!vr || !vr->audio_dev || !vr->swr_ctx) return;
    int out_samples = (int)av_rescale_rnd(
        swr_get_delay(vr->swr_ctx, vr->audio_ctx->sample_rate) + frame->nb_samples,
        vr->audio_spec.freq, vr->audio_ctx->sample_rate, AV_ROUND_UP);

    int out_channels = 2;
    int out_linesize = 0;
    int out_buf_size = av_samples_get_buffer_size(&out_linesize, out_channels, out_samples, AV_SAMPLE_FMT_S16, 1);
    if (out_buf_size <= 0) return;

    if (out_buf_size > vr->audio_buf_size) {
        uint8_t* tmp = (uint8_t*)realloc(vr->audio_buf, out_buf_size);
        if (!tmp) return;
        vr->audio_buf = tmp;
        vr->audio_buf_size = out_buf_size;
    }

    uint8_t* out_planes[2] = { vr->audio_buf, NULL };
    int converted = swr_convert(vr->swr_ctx, out_planes, out_samples,
                                (const uint8_t**)frame->data, frame->nb_samples);
    if (converted <= 0) return;

    int bytes = av_samples_get_buffer_size(NULL, out_channels, converted, AV_SAMPLE_FMT_S16, 1);
    if (bytes <= 0) return;

    int16_t* samples = (int16_t*)vr->audio_buf;
    int sample_count = bytes / sizeof(int16_t);
    float gain = vr->audio_volume;
    for (int i = 0; i < sample_count; i++) {
        float s = (float)samples[i] / 32768.0f;

        if (vr->night_mode) {
            float abs_s = fabsf(s);
            const float env_attack = 0.25f;
            const float env_release = 0.003f;
            const float threshold = 0.20f;
            const float ratio = 6.0f;
            const float makeup = 1.45f;
            const float gain_smooth = 0.08f;

            if (abs_s > vr->night_env) {
                vr->night_env += (abs_s - vr->night_env) * env_attack;
            } else {
                vr->night_env += (abs_s - vr->night_env) * env_release;
            }

            {
                float target_gain = 1.0f;
                if (vr->night_env > threshold) {
                    float over = vr->night_env / threshold;
                    target_gain = powf(over, -(1.0f - 1.0f / ratio));
                }
                vr->night_gain += (target_gain - vr->night_gain) * gain_smooth;
                s *= vr->night_gain * makeup;
            }
        }

        s *= gain;
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        samples[i] = (int16_t)(s * 32767.0f);
    }

    SDL_QueueAudio(vr->audio_dev, vr->audio_buf, bytes);
    SDL_PauseAudioDevice(vr->audio_dev, 0);
    if (vr->audio_time_base.num != 0 && vr->audio_time_base.den != 0) {
        int64_t pts = frame->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE) {
            double pts_sec = pts * av_q2d(vr->audio_time_base);
            if (!vr->start_time_set) {
                vr->start_time = pts_sec;
                vr->start_time_set = 1;
            }
            pts_sec -= vr->start_time;
            if (!vr->audio_clock_valid) {
                vr->audio_clock_base = pts_sec;
                vr->audio_base_samples = vr->audio_samples_written;
                vr->audio_clock_valid = 1;
            }
            double delay_sec = 0.0;
            int64_t delay = swr_get_delay(vr->swr_ctx, vr->audio_ctx->sample_rate);
            if (delay > 0) delay_sec = (double)delay / (double)vr->audio_ctx->sample_rate;
            vr->audio_clock_pts = pts_sec + (double)converted / (double)vr->audio_spec.freq - delay_sec;
        }
    }
    vr->audio_samples_written += converted;
}

static void vr_queue_passthrough_packet(VideoRenderer* vr, const AVPacket* pkt) {
    if (!vr || !pkt || !vr->audio_dev) return;

    if (vr->spdif_bsf) {
        int send_ret = av_bsf_send_packet(vr->spdif_bsf, (AVPacket*)pkt);
        if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) return;

        AVPacket* out_pkt = av_packet_alloc();
        if (!out_pkt) return;
        while (av_bsf_receive_packet(vr->spdif_bsf, out_pkt) == 0) {
            if (out_pkt->size > 0) {
                SDL_QueueAudio(vr->audio_dev, out_pkt->data, (Uint32)out_pkt->size);
            }
            av_packet_unref(out_pkt);
        }
        av_packet_free(&out_pkt);
    } else if (vr->spdif_manual && pkt->size > 0) {
        int max_frame = 65536;
        uint8_t* frame = (uint8_t*)malloc(max_frame);
        if (frame) {
            int fsz = amp_iec61937_wrap(
                vr->audio_ctx ? vr->audio_ctx->codec_id : AV_CODEC_ID_NONE,
                pkt->data, pkt->size, frame, max_frame);
            if (fsz > 0)
                SDL_QueueAudio(vr->audio_dev, frame, (Uint32)fsz);
            free(frame);
        }
    } else if (pkt->size > 0) {
        SDL_QueueAudio(vr->audio_dev, pkt->data, (Uint32)pkt->size);
    }

    if (vr->audio_time_base.num != 0 && vr->audio_time_base.den != 0) {
        int64_t pts = pkt->pts;
        if (pts == AV_NOPTS_VALUE) pts = pkt->dts;
        if (pts != AV_NOPTS_VALUE) {
            double pts_sec = pts * av_q2d(vr->audio_time_base);
            if (!vr->start_time_set) {
                vr->start_time = pts_sec;
                vr->start_time_set = 1;
            }
            pts_sec -= vr->start_time;
            vr->audio_clock_pts = pts_sec;
            vr->audio_clock_valid = 1;
        }
    }
    SDL_PauseAudioDevice(vr->audio_dev, 0);
}

const char* subtitle_normalize_to_utf8(
    const char* text,
    char* outbuf,
    size_t outbuf_size,
    const char** detected_encoding
);

static void vr_process_subtitle(VideoRenderer* vr, const AVPacket* pkt) {
    if (!vr || !vr->subtitle_ctx || !vr->ass_track) return;

    AVSubtitle sub;
    memset(&sub, 0, sizeof(sub));
    int got = 0;
    int ret = avcodec_decode_subtitle2(vr->subtitle_ctx, &sub, &got, (AVPacket*)pkt);
    if (ret < 0 || !got) return;

    int64_t pts_ms = AV_NOPTS_VALUE;
    if (sub.pts != AV_NOPTS_VALUE) {
        pts_ms = sub.pts / 1000;
    } else if (pkt->pts != AV_NOPTS_VALUE) {
        AVRational tb = vr->fmt_ctx->streams[pkt->stream_index]->time_base;
        pts_ms = av_rescale_q(pkt->pts, tb, (AVRational){1, 1000});
    }

    if (pts_ms == AV_NOPTS_VALUE) {
        avsubtitle_free(&sub);
        return;
    }

    pts_ms -= (int64_t)(vr->start_time * 1000.0);
    if (pts_ms < 0) pts_ms = 0;

    int64_t start_ms = pts_ms + (int64_t)sub.start_display_time;
    if (start_ms < 0) start_ms = 0;

    int64_t duration_ms = (int64_t)sub.end_display_time - (int64_t)sub.start_display_time;
    if (duration_ms <= 0 && pkt->duration > 0) {
        AVRational tb = vr->fmt_ctx->streams[pkt->stream_index]->time_base;
        duration_ms = av_rescale_q(pkt->duration, tb, (AVRational){1, 1000});
    }
    if (duration_ms <= 0) duration_ms = 2000;

    int subtitle_mode = vr_subtitle_style_mode(vr);

    for (unsigned i = 0; i < sub.num_rects; i++) {
        AVSubtitleRect* r = sub.rects[i];
        if (r->ass && r->ass[0]) {
            if (subtitle_mode == 2) {
                ass_process_chunk(vr->ass_track, r->ass, (int)strlen(r->ass),
                                  start_ms, duration_ms);
            } else {
                char tags[320];
                subtitle_build_override_tags(vr, tags, sizeof(tags), 1);
                char overridden[8192];
                subtitle_inject_tags_into_dialogue(r->ass, tags, overridden, sizeof(overridden));
                ass_process_chunk(vr->ass_track, overridden, (int)strlen(overridden),
                                  start_ms, duration_ms);
            }
        } else if (r->text && r->text[0]) {
            char utf8_buf[2048];
            const char* encoding = "unknown";
            const char* text_utf8 = subtitle_normalize_to_utf8(r->text, utf8_buf, sizeof(utf8_buf), &encoding);
            char escaped[4096];
            const char* src = text_utf8;
            char* dst = escaped;
            while (*src && dst < escaped + sizeof(escaped) - 2) {
                if (*src == '{') { *dst++ = '\\'; *dst++ = '{'; }
                else *dst++ = *src;
                src++;
            }
            *dst = '\0';

            char tags[320];
            subtitle_build_override_tags(vr, tags, sizeof(tags), 1);

            char buf[8192];
            snprintf(buf, sizeof(buf),
                "0,0,Default,,0,0,0,,%s%s", tags, escaped);
            ass_process_chunk(vr->ass_track, buf, (int)strlen(buf),
                              start_ms, duration_ms);
        }
    }

    avsubtitle_free(&sub);
}

static struct {
    Shader* items;
    size_t count;
    size_t capacity;
} shaders = {0};

static int compare_shader_names(const void* a, const void* b) {
    return strcmp(*(const char**)a, *(const char**)b);
}

static bool find_shaders(void) {
    char exe_dir[512];
    get_exe_dir(exe_dir, sizeof(exe_dir));

    const char* shaders_path = nob_temp_sprintf(
        "%s" D_ASSETS "shaders/",
        exe_dir
    );

    Nob_File_Paths files = {0};
    if (!nob_read_entire_dir(shaders_path, &files))
        return false;

    struct {
        const char** items;
        size_t count;
        size_t capacity;
    } names = {0};

    for (size_t i = 0; i < files.count; i++) {
        const char* filename = files.items[i];
        size_t len = strlen(filename);

        if (len <= 3 || strcmp(filename + len - 3, ".fs") != 0)
            continue;

        char* name = malloc(len - 2);
        if (!name) continue;

        memcpy(name, filename, len - 3);
        name[len - 3] = '\0';

        const char* vert_path = nob_temp_sprintf(
            "%s%s.vs", shaders_path, name
        );

        if (!nob_file_exists(vert_path)) {
            free(name);
            continue;
        }

        nob_da_append(&names, name);
    }

    free(files.items);

    qsort(names.items, names.count, sizeof(*names.items), compare_shader_names);

    for (size_t i = 0; i < names.count && shaders.count < 10; i++) {
        const char* name = names.items[i];

        const char* vert_path = nob_temp_sprintf(
            "%s%s.vs", shaders_path, name
        );

        const char* frag_path = nob_temp_sprintf(
            "%s%s.fs", shaders_path, name
        );

        Nob_String_Builder vert = {0};
        Nob_String_Builder frag = {0};

        if (!nob_read_entire_file(vert_path, &vert) ||
            !nob_read_entire_file(frag_path, &frag)) {
            nob_sb_free(vert);
            nob_sb_free(frag);
            continue;
        }

        nob_sb_append_null(&vert);
        nob_sb_append_null(&frag);

        char* title = strdup(name);

        for (char* p = title; *p; p++) {
            if (*p == '-' || *p == '_')
                *p = ' ';
        }

        nob_da_append(&shaders, ((Shader) {
            .vert_src = vert.items,
            .frag_src = frag.items,
            .shader_name = title,
        }));
    }

    for (size_t i = 0; i < names.count; i++)
        free((void*)names.items[i]);

    free(names.items);

    return true;
}

static GLuint gl_compile_shader(const char* src, GLenum type) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, NULL);
    glCompileShader(shader);

    int success;
    char info[512];
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        glGetShaderInfoLog(shader, sizeof(info), NULL, info);
        fprintf(stderr, "Shader compilation failed (%s): %s\n",
                type == GL_VERTEX_SHADER ? "vertex" : "fragment", info);
    }
    return shader;
}

static GLuint gl_create_program(const char* vert_src, const char* frag_src) {
    GLuint vert = gl_compile_shader(vert_src, GL_VERTEX_SHADER);
    GLuint frag = gl_compile_shader(frag_src, GL_FRAGMENT_SHADER);

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vert);
    glAttachShader(prog, frag);
    glLinkProgram(prog);

    int success;
    char info[512];
    glGetProgramiv(prog, GL_LINK_STATUS, &success);
    if (!success) {
        glGetProgramInfoLog(prog, sizeof(info), NULL, info);
        fprintf(stderr, "Program linking failed: %s\n", info);
    }

    glDeleteShader(vert);
    glDeleteShader(frag);
    return prog;
}

static const char* gl_quad_vert_src = "#version 330 core\n"
    "layout(location = 0) in vec2 position;\n"
    "layout(location = 1) in vec2 texCoord;\n"
    "out vec2 TexCoord;\n"
    "void main() {\n"
    "    gl_Position = vec4(position, 0.0, 1.0);\n"
    "    TexCoord = texCoord;\n"
    "}\n";

static const char* gl_quad_frag_src = "#version 330 core\n"
    "in vec2 TexCoord;\n"
    "out vec4 FragColor;\n"
    "uniform sampler2D texture1;\n"
    "void main() {\n"
    "    FragColor = texture(texture1, TexCoord);\n"
    "}\n";

static const char* gl_yuv_frag_src = "#version 330 core\n"
    "in vec2 TexCoord;\n"
    "out vec4 FragColor;\n"
    "uniform sampler2D texture_y;\n"
    "uniform sampler2D texture_u;\n"
    "uniform sampler2D texture_v;\n"
    "void main() {\n"
    "    float y = texture(texture_y, TexCoord).r;\n"
    "    float u = texture(texture_u, TexCoord).r - 0.5;\n"
    "    float v = texture(texture_v, TexCoord).r - 0.5;\n"
    "    float r = y + 1.402 * v;\n"
    "    float g = y - 0.344136 * u - 0.714136 * v;\n"
    "    float b = y + 1.772 * u;\n"
    "    FragColor = vec4(r, g, b, 1.0);\n"
    "}\n";

static GLuint g_quad_shader = 0;
static GLuint g_yuv_shader = 0;
static GLuint g_quad_vao = 0;
static GLuint g_quad_vbo = 0;

static void gl_init_quad_renderer(void) {
    if (g_quad_shader != 0) return;

    g_quad_shader = gl_create_program(gl_quad_vert_src, gl_quad_frag_src);
    g_yuv_shader = gl_create_program(gl_quad_vert_src, gl_yuv_frag_src);

    glGenVertexArrays(1, &g_quad_vao);
    glGenBuffers(1, &g_quad_vbo);

    glBindVertexArray(g_quad_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
    glBufferData(GL_ARRAY_BUFFER, 16 * sizeof(float), NULL, GL_DYNAMIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
}

void gl_render_texture(GLuint texture, int x, int y, int w, int h, int screen_w, int screen_h) {
    if (g_quad_shader == 0) gl_init_quad_renderer();

    glUseProgram(g_quad_shader);
    glUniform1i(glGetUniformLocation(g_quad_shader, "texture1"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindVertexArray(g_quad_vao);

    float norm_x = (2.0f * x / screen_w) - 1.0f;
    float norm_y = 1.0f - (2.0f * y / screen_h);
    float norm_w = (2.0f * w / screen_w);
    float norm_h = (2.0f * h / screen_h);

    float quad_vertices[] = {
        norm_x,           norm_y,           0.0f, 0.0f,
        norm_x,           norm_y - norm_h,  0.0f, 1.0f,
        norm_x + norm_w,  norm_y,           1.0f, 0.0f,
        norm_x + norm_w,  norm_y - norm_h,  1.0f, 1.0f
    };

    glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad_vertices), quad_vertices);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void gl_render_yuv_texture(YUVTextures yuv, int x, int y, int w, int h, int screen_w, int screen_h) {
    if (g_yuv_shader == 0) gl_init_quad_renderer();

    glUseProgram(g_yuv_shader);
    glUniform1i(glGetUniformLocation(g_yuv_shader, "texture_y"), 0);
    glUniform1i(glGetUniformLocation(g_yuv_shader, "texture_u"), 1);
    glUniform1i(glGetUniformLocation(g_yuv_shader, "texture_v"), 2);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, yuv.y);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, yuv.u);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, yuv.v);

    glBindVertexArray(g_quad_vao);

    float norm_x = (2.0f * x / screen_w) - 1.0f;
    float norm_y = 1.0f - (2.0f * y / screen_h);
    float norm_w = (2.0f * w / screen_w);
    float norm_h = (2.0f * h / screen_h);

    float quad_vertices[] = {
        norm_x,           norm_y,           0.0f, 0.0f,
        norm_x,           norm_y - norm_h,  0.0f, 1.0f,
        norm_x + norm_w,  norm_y,           1.0f, 0.0f,
        norm_x + norm_w,  norm_y - norm_h,  1.0f, 1.0f
    };

    glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad_vertices), quad_vertices);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glActiveTexture(GL_TEXTURE0);
}

static const char* gl_color_vert_src = 
    "#version 330 core\n"
    "layout (location = 0) in vec2 position;\n"
    "uniform vec4 color;\n"
    "out vec4 frag_color;\n"
    "void main() {\n"
    "    gl_Position = vec4(position, 0.0, 1.0);\n"
    "    frag_color = color;\n"
    "}\n";

static const char* gl_color_frag_src = 
    "#version 330 core\n"
    "in vec4 frag_color;\n"
    "out vec4 FragColor;\n"
    "void main() {\n"
    "    FragColor = frag_color;\n"
    "}\n";

static GLuint g_color_shader = 0;
static GLuint g_color_vao = 0;
static GLuint g_color_vbo = 0;

static const char* s_ag_vert_src =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec4 a_color;\n"
    "out vec4 v_color;\n"
    "void main() {\n"
    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "    v_color = a_color;\n"
    "}\n";

static const char* s_ag_frag_src =
    "#version 330 core\n"
    "in  vec4 v_color;\n"
    "out vec4 FragColor;\n"
    "void main() { FragColor = v_color; }\n";

static GLuint s_ag_prog  = 0;
static GLuint s_ag_vao   = 0;
static GLuint s_ag_vbo   = 0;
static GLuint s_ag_ebo   = 0;

#define AG_VERTEX_FLOATS 6
#define AG_MAX_VERTS  ((AMBIENT_ZONES + 1) * (AMBIENT_FADE_ROWS + 1))
#define AG_MAX_INDICES (AMBIENT_ZONES * AMBIENT_FADE_ROWS * 6)

static float   s_ag_verts  [AG_MAX_VERTS   * AG_VERTEX_FLOATS];
static GLuint  s_ag_indices [AG_MAX_INDICES];

static void ag_ensure_gl(void) {
    if (s_ag_prog) return;

    s_ag_prog = gl_create_program(s_ag_vert_src, s_ag_frag_src);

    glGenVertexArrays(1, &s_ag_vao);
    glGenBuffers(1, &s_ag_vbo);
    glGenBuffers(1, &s_ag_ebo);

    glBindVertexArray(s_ag_vao);

    glBindBuffer(GL_ARRAY_BUFFER, s_ag_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 AG_MAX_VERTS * AG_VERTEX_FLOATS * sizeof(float),
                 NULL, GL_STREAM_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE,
                          AG_VERTEX_FLOATS * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE,
                          AG_VERTEX_FLOATS * sizeof(float),
                          (void*)(2 * sizeof(float)));

    int idx = 0;
    for (int zv = 0; zv < AMBIENT_ZONES; zv++) {
        for (int fv = 0; fv < AMBIENT_FADE_ROWS; fv++) {
            GLuint a = (GLuint)(zv       * (AMBIENT_FADE_ROWS + 1) + fv);
            GLuint b = (GLuint)((zv + 1) * (AMBIENT_FADE_ROWS + 1) + fv);
            GLuint c = (GLuint)(zv       * (AMBIENT_FADE_ROWS + 1) + fv + 1);
            GLuint d = (GLuint)((zv + 1) * (AMBIENT_FADE_ROWS + 1) + fv + 1);
            s_ag_indices[idx++] = a;
            s_ag_indices[idx++] = b;
            s_ag_indices[idx++] = d;
            s_ag_indices[idx++] = a;
            s_ag_indices[idx++] = d;
            s_ag_indices[idx++] = c;
        }
    }

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_ag_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 AG_MAX_INDICES * sizeof(GLuint),
                 s_ag_indices, GL_STATIC_DRAW);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static inline void ag_set_v(int vi, float x, float y,
                              float r, float g, float b, float a) {
    int base = vi * AG_VERTEX_FLOATS;
    s_ag_verts[base + 0] = x;
    s_ag_verts[base + 1] = y;
    s_ag_verts[base + 2] = r;
    s_ag_verts[base + 3] = g;
    s_ag_verts[base + 4] = b;
    s_ag_verts[base + 5] = a;
}

static void ag_flush(void) {
    glBindBuffer(GL_ARRAY_BUFFER, s_ag_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0,
                    AG_MAX_VERTS * AG_VERTEX_FLOATS * sizeof(float),
                    s_ag_verts);
    glDrawElements(GL_TRIANGLES, AG_MAX_INDICES, GL_UNSIGNED_INT, 0);
}

static inline float ag_nx(float px, float win_w) {
    return 2.0f * px / win_w - 1.0f;
}
static inline float ag_ny(float py, float win_h) {
    return 1.0f - 2.0f * py / win_h;
}

static void gl_init_color_renderer(void) {
    if (g_color_shader != 0) return;

    g_color_shader = gl_create_program(gl_color_vert_src, gl_color_frag_src);

    glGenVertexArrays(1, &g_color_vao);
    glGenBuffers(1, &g_color_vbo);

    glBindVertexArray(g_color_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_color_vbo);
    glBufferData(GL_ARRAY_BUFFER, 8 * sizeof(float), NULL, GL_DYNAMIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
}

static void gl_draw_rect(int x, int y, int w, int h, int screen_w, int screen_h, 
                         uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (g_color_shader == 0) gl_init_color_renderer();

    glUseProgram(g_color_shader);
    glBindVertexArray(g_color_vao);

    float norm_x = (2.0f * x / screen_w) - 1.0f;
    float norm_y = 1.0f - (2.0f * y / screen_h);
    float norm_w = (2.0f * w / screen_w);
    float norm_h = (2.0f * h / screen_h);

    float vertices[] = {
        norm_x,           norm_y,
        norm_x,           norm_y - norm_h,
        norm_x + norm_w,  norm_y,
        norm_x + norm_w,  norm_y - norm_h
    };

    float color[4] = {
        r / 255.0f,
        g / 255.0f,
        b / 255.0f,
        a / 255.0f
    };

    glBindBuffer(GL_ARRAY_BUFFER, g_color_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);

    GLint color_loc = glGetUniformLocation(g_color_shader, "color");
    glUniform4fv(color_loc, 1, color);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

VideoRenderer* vr_create(SDL_Window* window, SDL_GLContext gl_context) {
    avformat_network_init();

    VideoRenderer* vr = (VideoRenderer*)malloc(sizeof(VideoRenderer));
    memset(vr, 0, sizeof(VideoRenderer));
    vr->window = window;
    vr->gl_context = gl_context;
    vr->playback_speed = 1.0;
    vr->current_time = 0.0;
    vr->audio_volume = 1.0f;
    vr->os_passthrough = 0;
    vr->passthrough_active = 0;
    vr->night_mode = 0;
    vr->night_env = 0.0f;
    vr->night_gain = 1.0f;
    vr->ambient_glow = 0;
    {
        SDL_Color zero = {0, 0, 0, 255};
        for (int i = 0; i < AMBIENT_ZONES; i++) {
            vr->ambient_top[i] = vr->ambient_bottom[i] = vr->ambient_left[i] = vr->ambient_right[i] = zero;
        }
    }
    vr->current_audio = -1;
    vr->current_subtitle = -1;
    vr->audio_clock_pts = 0.0;
    vr->start_time = 0.0;
    vr->start_time_set = 0;
    vr->clock_start_ticks = SDL_GetTicks();
    vr->clock_pause_ticks = 0;
    vr->clock_pause_accum = 0;
    vr->clock_paused = 0;
    vr->clock_start_time = 0.0;
    pkt_queue_init(&vr->video_pktq, VIDEO_PKT_QUEUE_CAP);
    pkt_queue_init(&vr->audio_pktq, AUDIO_PKT_QUEUE_CAP);
    vr->pending_valid = 0;
    vr->frame_history_size = 0;
    vr->frame_history_pos = 0;
    memset(vr->frame_history, 0, sizeof(vr->frame_history));
    snprintf(vr->subtitle_override_font, sizeof(vr->subtitle_override_font), "%s", "Arial");
    vr->subtitle_override_color_rgb = 0xFFFFFF;
    vr->subtitle_override_size = 30;
    vr->subtitle_override_margin_bottom = 64;
    vr->subtitle_offset_ms = 0;
    vr->hw_device_ctx = NULL;
    vr->hw_pix_fmt = AV_PIX_FMT_NONE;
    vr->hw_device_type = AV_HWDEVICE_TYPE_NONE;
    vr->hw_device_name[0] = '\0';
    vr->current_filename[0] = '\0';
    vr->hw_bad_frame_count = 0;
    vr->hw_disabled = 0;
    vr->ar_x = 0;
    vr->ar_y = 0;
    vr->zoom_percent = 100;
    vr->desired_win_w = 0;
    vr->desired_win_h = 0;

    vr->overlay_shader_program = 0;
    vr->overlay_shader = NULL;
    vr->overlay_shader_apply_to_subs = 1;
    vr->overlay_shader_include_letterbox = 1;
    vr->overlay_framebuffer = 0;
    vr->overlay_texture = 0;

    vr->audio_queue_target_sec = 0.50;
    vr->avsync_delay_cap_ms = 33;
    vr->target_frame_ms = 16;

    return vr;
}

static enum AVPixelFormat get_hw_format(AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts) {
    if (!ctx || !pix_fmts) return AV_PIX_FMT_NONE;
    VideoRenderer* vr = (VideoRenderer*)ctx->opaque;
    if (!vr) return AV_PIX_FMT_NONE;
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; p++) {
        if (*p == vr->hw_pix_fmt) return *p;
    }
    return AV_PIX_FMT_NONE;
}

static int try_init_hw_decoder(VideoRenderer* vr, AVCodecContext* ctx, const AVCodec* codec, const char* hw_requested) {
    if (!vr || !ctx || !codec) return -1;
    if (!hw_requested || !hw_requested[0]) return -1;

    char req[32];
    snprintf(req, sizeof(req), "%s", hw_requested);
#ifdef _WIN32
    for (char* p = req; *p; ++p) *p = (char)tolower(*p);
#else
    for (char* p = req; *p; ++p) *p = (char)tolower(*p);
#endif

#define MAX_TRY 8
    const char* try_list[MAX_TRY];
    int try_count = 0;
    if (strcmp(req, "none") == 0) {
        nob_log(NOB_INFO, "Hardware decode disabled");
        return -1;
    }
    int is_auto  = strcmp(req, "auto")  == 0;
    int is_accel = strcmp(req, "accel") == 0;

    if (is_auto || is_accel) {
#if SAVE_FILE
#ifdef _WIN32
        const char* defaults[] = {"d3d11va", "dxva2", "vaapi"};
        for (int i = 0; i < (int)(sizeof(defaults)/sizeof(defaults[0])) && try_count < MAX_TRY; i++) {
            if (hw_cache_has(defaults[i])) try_list[try_count++] = defaults[i];
        }
        for (int i = 0; i < (int)(sizeof(defaults)/sizeof(defaults[0])) && try_count < MAX_TRY; i++) {
            int dup = 0; for (int j = 0; j < try_count; j++) if (strcmp(try_list[j], defaults[i]) == 0) { dup = 1; break; }
            if (!dup) try_list[try_count++] = defaults[i];
        }
        try_count = try_count > 0 ? try_count : 3;
#else
        const char* defaults[] = {"vaapi", "d3d11va", "dxva2"};
        for (int i = 0; i < (int)(sizeof(defaults)/sizeof(defaults[0])) && try_count < MAX_TRY; i++) {
            if (hw_cache_has(defaults[i])) try_list[try_count++] = defaults[i];
        }
        for (int i = 0; i < (int)(sizeof(defaults)/sizeof(defaults[0])) && try_count < MAX_TRY; i++) {
            int dup = 0; for (int j = 0; j < try_count; j++) if (strcmp(try_list[j], defaults[i]) == 0) { dup = 1; break; }
            if (!dup) try_list[try_count++] = defaults[i];
        }
        try_count = try_count > 0 ? try_count : 3;
#endif
#endif
    } else {
        try_list[0] = req; try_count = 1;
    }

    for (int ti = 0; ti < try_count; ti++) {
        const char* name = try_list[ti];
        enum AVHWDeviceType type = av_hwdevice_find_type_by_name(name);
        if (type == AV_HWDEVICE_TYPE_NONE) continue;

        if (ctx->codec_id == AV_CODEC_ID_HEVC && ctx->profile == 2 && strcmp(name, "vaapi") == 0) {
            nob_log(NOB_INFO, "HEVC profile 2 detected (10-bit), skipping hardware acceleration");
            return -1;
        }
        if (ctx->codec_id == AV_CODEC_ID_H264) {
            nob_log(NOB_INFO, "H.264 detected, skipping hardware acceleration");
            return -1;
        }

        enum AVPixelFormat pix = AV_PIX_FMT_NONE;
        for (int i = 0; ; i++) {
            const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
            if (!config) break;
            if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type) {
                pix = config->pix_fmt;
                break;
            }
        }
        if (pix == AV_PIX_FMT_NONE) continue;

        AVBufferRef* dev_ctx = NULL;
        int err = -1;
        for (int attempt = 0; attempt < 2; attempt++) {
            err = av_hwdevice_ctx_create(&dev_ctx, type, NULL, NULL, 0);
            if (err == 0 && dev_ctx) break;
            if (dev_ctx) { av_buffer_unref(&dev_ctx); dev_ctx = NULL; }
        }
        if (err < 0 || !dev_ctx) {
            continue;
        }

        vr->hw_device_ctx = dev_ctx;
        vr->hw_pix_fmt = pix;
        vr->hw_device_type = type;
        snprintf(vr->hw_device_name, sizeof(vr->hw_device_name), "%s", name);

        ctx->hw_device_ctx = av_buffer_ref(vr->hw_device_ctx);
        ctx->opaque = vr;
        ctx->get_format = get_hw_format;
        nob_log(NOB_INFO, "HW decode enabled: %s (pixfmt %d)", name, pix);
        if (!vr->hw_backend_marked) {
            #if SAVE_FILE
            hw_cache_mark_success(name);
            #endif
            vr->hw_backend_marked = 1;
        }
        return 0;
    }

    if (is_accel) {
        nob_log(NOB_WARNING, "HW accel requested but none available");
    }
    return -1;
}

static void vr_measure_device_params(VideoRenderer* vr) {
    if (!vr) return;

    double callback_sec = 0.0;
    if (vr->audio_spec.freq > 0 && vr->audio_spec.samples > 0) {
        callback_sec = (double)vr->audio_spec.samples / (double)vr->audio_spec.freq;
    }
    double target = callback_sec * 6.0;
    if (target < 0.35) target = 0.35;
    if (target > 1.50) target = 1.50;
    vr->audio_queue_target_sec = target;

    double frame_dur_ms = 33.3;
    if (vr->fmt_ctx && vr->video_stream_index >= 0) {
        AVStream* st = vr->fmt_ctx->streams[vr->video_stream_index];
        if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) {
            frame_dur_ms = 1000.0
                * (double)st->avg_frame_rate.den
                / (double)st->avg_frame_rate.num;
        }
    }
    int cap = (int)frame_dur_ms;
    if (cap < 8)  cap = 8;
    if (cap > 50) cap = 50;
    vr->avsync_delay_cap_ms = cap;

    SDL_DisplayMode dm;
    int refresh = 60;
    if (SDL_GetCurrentDisplayMode(0, &dm) == 0 && dm.refresh_rate > 0) {
        refresh = dm.refresh_rate;
    }
    vr->target_frame_ms = (Uint32)(1000 / refresh);
    if (vr->target_frame_ms < 8)  vr->target_frame_ms = 8;
    if (vr->target_frame_ms > 33) vr->target_frame_ms = 33;

    nob_log(NOB_INFO,
        "Device params: audio_queue=%.3fs  avsync_cap=%dms  frame_ms=%ums  callback=%.1fms",
        vr->audio_queue_target_sec, vr->avsync_delay_cap_ms,
        vr->target_frame_ms, callback_sec * 1000.0);
}

int vr_load(VideoRenderer* vr, const char* filename, const char* hw_opt) {
    if (!vr || !filename) return 0;
    vr_reset_stream(vr);
    snprintf(vr->current_filename, sizeof(vr->current_filename), "%s", filename);
    vr->hw_bad_frame_count = 0;
    vr->hw_disabled = 0;

    av_log_set_level(AV_LOG_QUIET);

    Uint32 load_start = SDL_GetTicks();

    AVDictionary* open_opts = NULL;
    av_dict_set(&open_opts, "probesize", AMP_FF_PROBE_SIZE, 0);
    av_dict_set(&open_opts, "analyzeduration", AMP_FF_ANALYZE_DURATION_US, 0);

    if (avformat_open_input(&vr->fmt_ctx, filename, NULL, &open_opts) != 0) {
        av_dict_free(&open_opts);
        nob_log(NOB_ERROR, "Failed to open video: %s", filename);
        vr_flash_major_error("Failed to open video file");
        return 0;
    }
    av_dict_free(&open_opts);

    if (avformat_find_stream_info(vr->fmt_ctx, NULL) < 0) {
        nob_log(NOB_ERROR, "Failed to find stream info");
        vr_reset_stream(vr);
        vr_flash_major_error("Failed to parse video streams");
        return 0;
    }

    if (vr->fmt_ctx->start_time != AV_NOPTS_VALUE) {
        vr->start_time = vr->fmt_ctx->start_time * av_q2d(AV_TIME_BASE_Q);
        vr->start_time_set = 1;
    }

    for (unsigned i = 0; i < vr->fmt_ctx->nb_streams; i++) {
        AVStream* stream = vr->fmt_ctx->streams[i];

        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && vr->video_stream_index < 0) {
            vr->video_stream_index = (int)i;
            const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
            if (!codec) { nob_log(NOB_ERROR, "Failed to find video decoder"); continue; }
            
            int skip_hw = 0;
            if (stream->codecpar->codec_id == AV_CODEC_ID_H264) {
                nob_log(NOB_INFO, "H.264 detected, using software decoding");
                skip_hw = 1;
            } else if (stream->codecpar->codec_id == AV_CODEC_ID_HEVC && stream->codecpar->profile == 2 && hw_opt && strcmp(hw_opt, "vaapi") == 0) {
                nob_log(NOB_INFO, "HEVC profile 2 detected (10-bit), forcing software decoding");
                skip_hw = 1;
            }
            
            vr->video_ctx = avcodec_alloc_context3(codec);
            if (!vr->video_ctx) {
                nob_log(NOB_ERROR, "Failed to allocate video decoder context for stream %u", i);
                continue;
            }
            avcodec_parameters_to_context(vr->video_ctx, stream->codecpar);
            
            int hw_tried = 0;
            if (!skip_hw && hw_opt && strcmp(hw_opt, "none") != 0) {
                hw_tried = (try_init_hw_decoder(vr, vr->video_ctx, codec, hw_opt) == 0);
            }
            
            if (avcodec_open2(vr->video_ctx, (AVCodec*)codec, NULL) < 0) {
                if (hw_tried) {
                    nob_log(NOB_WARNING, "Hardware decoder failed to open, falling back to software decoding");
                    avcodec_free_context(&vr->video_ctx);
                    
                    if (vr->hw_device_ctx) {
                        av_buffer_unref(&vr->hw_device_ctx);
                        vr->hw_device_ctx = NULL;
                    }
                    vr->hw_pix_fmt = AV_PIX_FMT_NONE;
                    vr->hw_device_type = AV_HWDEVICE_TYPE_NONE;
                    vr->hw_device_name[0] = '\0';
                    
                    vr->video_ctx = avcodec_alloc_context3(codec);
                    if (!vr->video_ctx) {
                        nob_log(NOB_ERROR, "Failed to allocate software decoder context for stream %u", i);
                        continue;
                    }
                    avcodec_parameters_to_context(vr->video_ctx, stream->codecpar);
                    
                    if (avcodec_open2(vr->video_ctx, (AVCodec*)codec, NULL) < 0) {
                        nob_log(NOB_ERROR, "Failed to open video decoder (software fallback also failed)");
                        avcodec_free_context(&vr->video_ctx);
                        vr->video_ctx = NULL;
                        continue;
                    } else {
                        nob_log(NOB_INFO, "Successfully opened software decoder");
                    }
                } else {
                    nob_log(NOB_ERROR, "Failed to open video decoder");
                    avcodec_free_context(&vr->video_ctx);
                    vr->video_ctx = NULL;
                    continue;
                }
            } else {
                if (hw_tried && vr->hw_device_ctx) {
                    nob_log(NOB_INFO, "Successfully opened hardware decoder: %s", vr->hw_device_name);

                    int hw_probe_ok = 0;
                    AVFrame* probe_frame = av_frame_alloc();
                    AVPacket* probe_pkt = av_packet_alloc();
                    if (probe_frame && probe_pkt) {
                        for (int _tries = 0; _tries < 64 && !hw_probe_ok; _tries++) {
                            if (av_read_frame(vr->fmt_ctx, probe_pkt) < 0) break;
                            if (probe_pkt->stream_index != vr->video_stream_index) {
                                av_packet_unref(probe_pkt);
                                continue;
                            }
                            if (avcodec_send_packet(vr->video_ctx, probe_pkt) >= 0) {
                                if (avcodec_receive_frame(vr->video_ctx, probe_frame) == 0) {
                                    if (probe_frame->format == (int)vr->hw_pix_fmt) {
                                        AVFrame* sw = av_frame_alloc();
                                        if (sw) {
                                            hw_probe_ok = (av_hwframe_transfer_data(sw, probe_frame, 0) == 0 && sw->data[0] != NULL);
                                            av_frame_free(&sw);
                                        }
                                    }
                                    av_frame_unref(probe_frame);
                                }
                            }
                            av_packet_unref(probe_pkt);
                        }
                    }
                    if (probe_frame) av_frame_free(&probe_frame);
                    if (probe_pkt)   av_packet_free(&probe_pkt);

                    av_seek_frame(vr->fmt_ctx, vr->video_stream_index, 0, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(vr->video_ctx);

                    if (!hw_probe_ok) {
                        nob_log(NOB_WARNING, "HW decoder probe failed (surfaces not working), falling back to software");
                        avcodec_free_context(&vr->video_ctx);
                        if (vr->hw_device_ctx) { av_buffer_unref(&vr->hw_device_ctx); vr->hw_device_ctx = NULL; }
                        vr->hw_pix_fmt = AV_PIX_FMT_NONE;
                        vr->hw_device_type = AV_HWDEVICE_TYPE_NONE;
                        vr->hw_device_name[0] = '\0';

                        vr->video_ctx = avcodec_alloc_context3(codec);
                        if (!vr->video_ctx) {
                            nob_log(NOB_ERROR, "Failed to allocate fallback decoder context for stream %u", i);
                            continue;
                        }
                        avcodec_parameters_to_context(vr->video_ctx, stream->codecpar);
                        if (avcodec_open2(vr->video_ctx, (AVCodec*)codec, NULL) < 0) {
                            nob_log(NOB_ERROR, "Failed to open software decoder after HW probe failure");
                            avcodec_free_context(&vr->video_ctx);
                            vr->video_ctx = NULL;
                            continue;
                        }
                        nob_log(NOB_INFO, "Software decoder opened after HW probe failure");
                    }
                } else {
                    nob_log(NOB_INFO, "Successfully opened software decoder");
                }
            }

            av_log_set_level(AV_LOG_ERROR);

            vr->video_time_base = stream->time_base;
            vr->width = vr->video_ctx->width;
            vr->height = vr->video_ctx->height;

            glGenTextures(1, &vr->yuv_textures.y);
            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.y);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, vr->width, vr->height, 0,
                         GL_RED, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glBindTexture(GL_TEXTURE_2D, 0);

            glGenTextures(1, &vr->yuv_textures.u);
            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.u);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, vr->width / 2, vr->height / 2, 0,
                         GL_RED, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glBindTexture(GL_TEXTURE_2D, 0);

            glGenTextures(1, &vr->yuv_textures.v);
            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.v);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, vr->width / 2, vr->height / 2, 0,
                         GL_RED, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glBindTexture(GL_TEXTURE_2D, 0);

            vr->sws_ctx = sws_getContext(
                vr->width, vr->height, vr->video_ctx->pix_fmt,
                vr->width, vr->height, AV_PIX_FMT_YUV420P,
                SWS_LANCZOS | SWS_ACCURATE_RND, NULL, NULL, NULL);
            vr->sws_src_pix_fmt = vr->video_ctx->pix_fmt;

            vr->frame = av_frame_alloc();
            vr->yuv_frame = av_frame_alloc();
            if (!vr->frame || !vr->yuv_frame) {
                nob_log(NOB_ERROR, "Failed to allocate video frame buffers");
                if (vr->frame) av_frame_free(&vr->frame);
                if (vr->yuv_frame) av_frame_free(&vr->yuv_frame);
                glDeleteTextures(1, &vr->yuv_textures.y);
                glDeleteTextures(1, &vr->yuv_textures.u);
                glDeleteTextures(1, &vr->yuv_textures.v);
                vr->yuv_textures.y = 0;
                vr->yuv_textures.u = 0;
                vr->yuv_textures.v = 0;
                avcodec_free_context(&vr->video_ctx);
                vr->video_ctx = NULL;
                continue;
            }
            vr->yuv_buffer = (uint8_t*)malloc(
                av_image_get_buffer_size(AV_PIX_FMT_YUV420P, vr->width, vr->height, 1));
            if (!vr->yuv_buffer) {
                nob_log(NOB_ERROR, "Failed to allocate YUV conversion buffer (%dx%d)", vr->width, vr->height);
                av_frame_free(&vr->frame);
                av_frame_free(&vr->yuv_frame);
                glDeleteTextures(1, &vr->yuv_textures.y);
                glDeleteTextures(1, &vr->yuv_textures.u);
                glDeleteTextures(1, &vr->yuv_textures.v);
                vr->yuv_textures.y = 0;
                vr->yuv_textures.u = 0;
                vr->yuv_textures.v = 0;
                avcodec_free_context(&vr->video_ctx);
                vr->video_ctx = NULL;
                continue;
            }
            if (av_image_fill_arrays(vr->yuv_frame->data, vr->yuv_frame->linesize,
                vr->yuv_buffer, AV_PIX_FMT_YUV420P, vr->width, vr->height, 1) < 0) {
                nob_log(NOB_ERROR, "Failed to initialize YUV frame planes");
                free(vr->yuv_buffer);
                vr->yuv_buffer = NULL;
                av_frame_free(&vr->frame);
                av_frame_free(&vr->yuv_frame);
                glDeleteTextures(1, &vr->yuv_textures.y);
                glDeleteTextures(1, &vr->yuv_textures.u);
                glDeleteTextures(1, &vr->yuv_textures.v);
                vr->yuv_textures.y = 0;
                vr->yuv_textures.u = 0;
                vr->yuv_textures.v = 0;
                avcodec_free_context(&vr->video_ctx);
                vr->video_ctx = NULL;
                continue;
            }

        } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            char* name = vr_dup_stream_name(stream, "Audio");
            vr_add_track(vr, 1, (int)i, name);
            free(name);
        } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE) {
            char* name = vr_dup_stream_name(stream, "Subtitles");
            vr_add_track(vr, 0, (int)i, name);
            free(name);
        }
    }

    if (vr->video_stream_index < 0 || !vr->video_ctx || !vr->fmt_ctx) {
        vr_reset_stream(vr);
        nob_log(NOB_ERROR, "No decodable video stream found for %s", filename);
        vr_flash_major_error("No decodable video stream");
        return 0;
    }

    if (vr->audio_count > 0) {
        vr->current_audio = 0;
        vr->audio_stream_index = vr->audio_streams[0];
    }

    vr->current_subtitle = -1;
    vr->subtitle_stream_index = -1;

    if (vr->audio_stream_index >= 0) {
        AVStream* stream = vr->fmt_ctx->streams[vr->audio_stream_index];
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        if (codec) {
            vr->audio_ctx = avcodec_alloc_context3(codec);
            if (!vr->audio_ctx) {
                nob_log(NOB_ERROR, "Failed to allocate audio decoder context for stream %d", vr->audio_stream_index);
            } else {
                avcodec_parameters_to_context(vr->audio_ctx, stream->codecpar);
                if (avcodec_open2(vr->audio_ctx, (AVCodec*)codec, NULL) < 0) {
                    avcodec_free_context(&vr->audio_ctx);
                    vr->audio_ctx = NULL;
                }
            }
        }

        if (vr->audio_ctx) {
            vr->audio_time_base = stream->time_base;
            vr->passthrough_active = vr_audio_should_passthrough(vr);
            
            SDL_AudioSpec want;
            SDL_zero(want);
            want.freq = vr->passthrough_active ? 48000 : vr->audio_ctx->sample_rate;
            want.format = AUDIO_S16SYS;
            want.channels = 2;
            want.samples = vr->passthrough_active ? 2048 : 1024;
            want.callback = NULL;
            if (vr->audio_dev && vr->audio_spec.freq == want.freq) {
                SDL_ClearQueuedAudio(vr->audio_dev);
            } else {
                if (vr->audio_dev) {
                    SDL_PauseAudioDevice(vr->audio_dev, 1);
                    SDL_CloseAudioDevice(vr->audio_dev);
                    vr->audio_dev = 0;
                }
                vr->audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &vr->audio_spec,
                                                     SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
                if (!vr->audio_dev) {
                    nob_log(NOB_ERROR, "SDL_OpenAudioDevice failed: %s", SDL_GetError());
                }
            }
            if (vr->audio_dev) SDL_PauseAudioDevice(vr->audio_dev, 0);

            if (vr->passthrough_active) {
                const AVBitStreamFilter* spdif = av_bsf_get_by_name("spdif");
                if (!spdif) {
                    if (amp_audio_device_supports_passthrough()) {
                        nob_log(NOB_INFO, "Passthrough: SPDIF BSF unavailable, using manual IEC 61937 framing");
                        vr->spdif_manual = 1;
                    } else {
                        nob_log(NOB_WARNING, "Passthrough: SPDIF BSF unavailable, output is not a digital audio device");
                        vr->passthrough_active = 0;
                        vr->passthrough_no_digital_device = 1;
                    }
                } else if (av_bsf_alloc(spdif, &vr->spdif_bsf) < 0) {
                    nob_log(NOB_WARNING, "Passthrough: av_bsf_alloc failed, passthrough disabled");
                    vr->passthrough_active = 0;
                } else {
                    vr->spdif_bsf->time_base_in = stream->time_base;
                    if (avcodec_parameters_copy(vr->spdif_bsf->par_in, stream->codecpar) < 0) {
                        nob_log(NOB_WARNING, "Passthrough: avcodec_parameters_copy failed");
                        av_bsf_free(&vr->spdif_bsf);
                        vr->spdif_bsf = NULL;
                        vr->passthrough_active = 0;
                    } else if (av_bsf_init(vr->spdif_bsf) < 0) {
                        nob_log(NOB_WARNING, "Passthrough: av_bsf_init failed");
                        av_bsf_free(&vr->spdif_bsf);
                        vr->spdif_bsf = NULL;
                        vr->passthrough_active = 0;
                    }
                }
            }

            if (!vr->passthrough_active) {
                AVChannelLayout in_layout = vr->audio_ctx->ch_layout;
                AVChannelLayout out_layout;
                av_channel_layout_default(&out_layout, 2);
                if (swr_alloc_set_opts2(&vr->swr_ctx,
                    &out_layout, AV_SAMPLE_FMT_S16, vr->audio_spec.freq,
                    &in_layout, vr->audio_ctx->sample_fmt, vr->audio_ctx->sample_rate,
                    0, NULL) < 0 || !vr->swr_ctx) {
                    nob_log(NOB_ERROR, "Failed to allocate audio resampler");
                } else if (swr_init(vr->swr_ctx) < 0) {
                    nob_log(NOB_ERROR, "Failed to initialize audio resampler");
                    swr_free(&vr->swr_ctx);
                }
                vr->audio_frame = av_frame_alloc();
                if (!vr->audio_frame) {
                    nob_log(NOB_ERROR, "Failed to allocate audio decode frame");
                }
            }
        }
    }

    if (!vr->ass_lib) {
        vr->ass_lib = ass_library_init();
    }
    if (!vr->ass_renderer && vr->ass_lib) {
        vr->ass_renderer = ass_renderer_init(vr->ass_lib);
        ass_set_frame_size(vr->ass_renderer, vr->width, vr->height);
        ass_set_fonts(vr->ass_renderer, NULL, "Arial", 1, NULL, 1);
    }

    fprintf(stderr, "[AUDIO TRACKS] Found %d audio track(s):\n", vr->audio_count);
    for (int i = 0; i < vr->audio_count; i++) {
        fprintf(stderr, "  [%02d] %s (stream %d)%s\n",
            i, vr->audio_names[i], vr->audio_streams[i],
            i == vr->current_audio ? " <- SELECTED" : "");
    }
    fprintf(stderr, "[SUBTITLE TRACKS] Found %d subtitle track(s):\n", vr->subtitle_count);
    for (int i = 0; i < vr->subtitle_count; i++) {
        fprintf(stderr, "  [%02d] %s (stream %d)\n",
            i, vr->subtitle_names[i], vr->subtitle_streams[i]);
    }

    vr_measure_device_params(vr);

    nob_log(NOB_INFO, "vr_load total: %u ms", SDL_GetTicks() - load_start);
    return 1;
}

static void vr_demux_packets(VideoRenderer* vr) {
    if (!vr || !vr->fmt_ctx) return;

    if (pkt_queue_is_full(&vr->video_pktq)
        && (!vr->audio_ctx || pkt_queue_is_full(&vr->audio_pktq))
        && !vr->pending_valid) {
        return;
    }

    int reads = 0;
    const Uint64 perf_freq = SDL_GetPerformanceFrequency();
    const Uint64 start_counter = SDL_GetPerformanceCounter();

    while (reads < DEMUX_MAX_READS_PER_TICK) {
        Uint64 now_counter = SDL_GetPerformanceCounter();
        double elapsed_ms = perf_freq > 0
            ? ((double)(now_counter - start_counter) * 1000.0 / (double)perf_freq)
            : 0.0;
        if (reads >= DEMUX_MIN_READS_PER_TICK && elapsed_ms >= DEMUX_TIME_BUDGET_MS) {
            break;
        }

        if (vr->pending_valid) {
            int stream_index = vr->pending_pkt.stream_index;
            if (stream_index == vr->video_stream_index) {
                if (pkt_queue_is_full(&vr->video_pktq)) return;
                pkt_queue_push(&vr->video_pktq, &vr->pending_pkt);
            } else if (vr->audio_ctx && stream_index == vr->audio_stream_index) {
                if (pkt_queue_is_full(&vr->audio_pktq)) return;
                pkt_queue_push(&vr->audio_pktq, &vr->pending_pkt);
            } else if (vr->subtitle_ctx
                       && vr->subtitle_stream_index >= 0
                       && stream_index == vr->subtitle_stream_index) {
                vr_process_subtitle(vr, &vr->pending_pkt);
            }
            av_packet_unref(&vr->pending_pkt);
            vr->pending_valid = 0;
            reads++;
            continue;
        }

        AVPacket pkt;
        if (av_read_frame(vr->fmt_ctx, &pkt) < 0) return;

        if (pkt.stream_index == vr->video_stream_index) {
            if (pkt_queue_is_full(&vr->video_pktq)) {
                av_packet_move_ref(&vr->pending_pkt, &pkt);
                vr->pending_valid = 1;
                return;
            }
            pkt_queue_push(&vr->video_pktq, &pkt);
        } else if (vr->audio_ctx && pkt.stream_index == vr->audio_stream_index) {
            if (pkt_queue_is_full(&vr->audio_pktq)) {
                av_packet_move_ref(&vr->pending_pkt, &pkt);
                vr->pending_valid = 1;
                return;
            }
            pkt_queue_push(&vr->audio_pktq, &pkt);
        } else if (vr->subtitle_ctx
                   && vr->subtitle_stream_index >= 0
                   && pkt.stream_index == vr->subtitle_stream_index) {
            vr_process_subtitle(vr, &pkt);
        }
        av_packet_unref(&pkt);
        reads++;
    }
}

static void vr_decode_audio(VideoRenderer* vr) {
    if (!vr || !vr->audio_ctx || !vr->audio_dev) return;
    if (!vr->audio_frame) {
        nob_log(NOB_ERROR, "Audio decode frame is NULL");
        return;
    }

    if (vr->passthrough_active) {
        double queued_passthrough = vr_get_audio_queue_seconds(vr);
        if (queued_passthrough >= vr->audio_queue_target_sec) return;

        while (queued_passthrough < vr->audio_queue_target_sec) {
            if (pkt_queue_is_empty(&vr->audio_pktq)) break;
            AVPacket pkt;
            if (!pkt_queue_pop(&vr->audio_pktq, &pkt)) break;
            vr_queue_passthrough_packet(vr, &pkt);
            av_packet_unref(&pkt);
            queued_passthrough = vr_get_audio_queue_seconds(vr);
        }
        return;
    }

    double queued = vr_get_audio_queue_seconds(vr);
    if (queued >= vr->audio_queue_target_sec) return;

    while (queued < vr->audio_queue_target_sec) {
        int recv = avcodec_receive_frame(vr->audio_ctx, vr->audio_frame);
        if (recv == 0) {
            vr_queue_audio(vr, vr->audio_frame);
            queued = vr_get_audio_queue_seconds(vr);
            continue;
        }
        if (recv != AVERROR(EAGAIN)) {
            nob_log(NOB_WARNING, "Audio receive_frame failed: %d", recv);
            break;
        }
        if (pkt_queue_is_empty(&vr->audio_pktq)) break;
        AVPacket pkt;
        if (!pkt_queue_pop(&vr->audio_pktq, &pkt)) break;
        int send_ret = avcodec_send_packet(vr->audio_ctx, &pkt);
        av_packet_unref(&pkt);
        if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) {
            nob_log(NOB_WARNING, "Audio send_packet failed: %d", send_ret);
        }
    }
}

static int vr_init_deinterlace_filter(VideoRenderer* vr, AVFrame* frame) {
    if (!vr || !frame) return -1;

    char args[512];
    int ret = 0;
    const AVFilter* buffersrc = avfilter_get_by_name("buffer");
    const AVFilter* buffersink = avfilter_get_by_name("buffersink");
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs = avfilter_inout_alloc();

    vr->filter_graph = avfilter_graph_alloc();
    if (!outputs || !inputs || !vr->filter_graph) {
        ret = AVERROR(ENOMEM);
        goto end;
    }

    snprintf(args, sizeof(args),
             "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d",
             frame->width, frame->height, frame->format,
             vr->video_time_base.num, vr->video_time_base.den,
             frame->sample_aspect_ratio.num, 
             frame->sample_aspect_ratio.den > 0 ? frame->sample_aspect_ratio.den : 1);

    ret = avfilter_graph_create_filter(&vr->buffersrc_ctx, buffersrc, "in",
                                        args, NULL, vr->filter_graph);
    if (ret < 0) {
        nob_log(NOB_ERROR, "Cannot create buffer source");
        goto end;
    }

    ret = avfilter_graph_create_filter(&vr->buffersink_ctx, buffersink, "out",
                                        NULL, NULL, vr->filter_graph);
    if (ret < 0) {
        nob_log(NOB_ERROR, "Cannot create buffer sink");
        goto end;
    }

    outputs->name       = av_strdup("in");
    outputs->filter_ctx = vr->buffersrc_ctx;
    outputs->pad_idx    = 0;
    outputs->next       = NULL;

    inputs->name       = av_strdup("out");
    inputs->filter_ctx = vr->buffersink_ctx;
    inputs->pad_idx    = 0;
    inputs->next       = NULL;

    const char* filter_descr = "bwdif=mode=send_frame:parity=auto:deint=all";
    
    ret = avfilter_graph_parse_ptr(vr->filter_graph, filter_descr,
                                     &inputs, &outputs, NULL);
    if (ret < 0) {
        nob_log(NOB_ERROR, "Failed to parse filter graph");
        goto end;
    }

    ret = avfilter_graph_config(vr->filter_graph, NULL);
    if (ret < 0) {
        nob_log(NOB_ERROR, "Failed to configure filter graph");
        goto end;
    }

    vr->filtered_frame = av_frame_alloc();
    if (!vr->filtered_frame) {
        ret = AVERROR(ENOMEM);
        goto end;
    }

end:
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);

    if (ret < 0 && vr->filter_graph) {
        avfilter_graph_free(&vr->filter_graph);
        vr->filter_graph = NULL;
        vr->buffersrc_ctx = NULL;
        vr->buffersink_ctx = NULL;
        if (vr->filtered_frame) {
            av_frame_free(&vr->filtered_frame);
            vr->filtered_frame = NULL;
        }
    }

    return ret;
}

static SDL_Color yuv_to_sdl_color(int Y, int U, int V) {
    int r = Y + (int)(1.402f   * (float)(V - 128));
    int g = Y - (int)(0.344f   * (float)(U - 128)) - (int)(0.714f * (float)(V - 128));
    int b = Y + (int)(1.772f   * (float)(U - 128));
    SDL_Color c;
    c.r = (Uint8)(r < 0 ? 0 : r > 255 ? 255 : r);
    c.g = (Uint8)(g < 0 ? 0 : g > 255 ? 255 : g);
    c.b = (Uint8)(b < 0 ? 0 : b > 255 ? 255 : b);
    c.a = 255;
    return c;
}

static void vr_sample_ambient_colors(VideoRenderer* vr) {
    int W = vr->width;
    int H = vr->height;
    if (W <= 0 || H <= 0 || !vr->yuv_frame || !vr->yuv_frame->data[0]) return;

    const int STRIP = 16;
    const int STEP  = 4;

    for (int z = 0; z < AMBIENT_ZONES; z++) {
        int zx0 = z * W / AMBIENT_ZONES;
        int zx1 = (z + 1) * W / AMBIENT_ZONES;
        if (zx1 <= zx0) zx1 = zx0 + 1;

        {
            long sumY = 0, sumU = 0, sumV = 0, cnt = 0;
            int rows = (STRIP < H) ? STRIP : H;
            for (int y = 0; y < rows; y++) {
                for (int x = zx0; x < zx1; x += STEP) {
                    sumY += vr->yuv_frame->data[0][y * vr->yuv_frame->linesize[0] + x];
                    int ux = x >> 1, uy = y >> 1;
                    sumU += vr->yuv_frame->data[1][uy * vr->yuv_frame->linesize[1] + ux];
                    sumV += vr->yuv_frame->data[2][uy * vr->yuv_frame->linesize[2] + ux];
                    cnt++;
                }
            }
            if (cnt > 0) vr->ambient_top[z] = yuv_to_sdl_color((int)(sumY/cnt), (int)(sumU/cnt), (int)(sumV/cnt));
        }

        {
            long sumY = 0, sumU = 0, sumV = 0, cnt = 0;
            int y0b = (H - STRIP > 0) ? H - STRIP : 0;
            for (int y = y0b; y < H; y++) {
                for (int x = zx0; x < zx1; x += STEP) {
                    sumY += vr->yuv_frame->data[0][y * vr->yuv_frame->linesize[0] + x];
                    int ux = x >> 1, uy = y >> 1;
                    sumU += vr->yuv_frame->data[1][uy * vr->yuv_frame->linesize[1] + ux];
                    sumV += vr->yuv_frame->data[2][uy * vr->yuv_frame->linesize[2] + ux];
                    cnt++;
                }
            }
            if (cnt > 0) vr->ambient_bottom[z] = yuv_to_sdl_color((int)(sumY/cnt), (int)(sumU/cnt), (int)(sumV/cnt));
        }
    }

    for (int z = 0; z < AMBIENT_ZONES; z++) {
        int zy0 = z * H / AMBIENT_ZONES;
        int zy1 = (z + 1) * H / AMBIENT_ZONES;
        if (zy1 <= zy0) zy1 = zy0 + 1;

        {
            long sumY = 0, sumU = 0, sumV = 0, cnt = 0;
            int cols = (STRIP < W) ? STRIP : W;
            for (int y = zy0; y < zy1; y += STEP) {
                for (int x = 0; x < cols; x++) {
                    sumY += vr->yuv_frame->data[0][y * vr->yuv_frame->linesize[0] + x];
                    int ux = x >> 1, uy = y >> 1;
                    sumU += vr->yuv_frame->data[1][uy * vr->yuv_frame->linesize[1] + ux];
                    sumV += vr->yuv_frame->data[2][uy * vr->yuv_frame->linesize[2] + ux];
                    cnt++;
                }
            }
            if (cnt > 0) vr->ambient_left[z] = yuv_to_sdl_color((int)(sumY/cnt), (int)(sumU/cnt), (int)(sumV/cnt));
        }

        {
            long sumY = 0, sumU = 0, sumV = 0, cnt = 0;
            int x0r = (W - STRIP > 0) ? W - STRIP : 0;
            for (int y = zy0; y < zy1; y += STEP) {
                for (int x = x0r; x < W; x++) {
                    sumY += vr->yuv_frame->data[0][y * vr->yuv_frame->linesize[0] + x];
                    int ux = x >> 1, uy = y >> 1;
                    sumU += vr->yuv_frame->data[1][uy * vr->yuv_frame->linesize[1] + ux];
                    sumV += vr->yuv_frame->data[2][uy * vr->yuv_frame->linesize[2] + ux];
                    cnt++;
                }
            }
            if (cnt > 0) vr->ambient_right[z] = yuv_to_sdl_color((int)(sumY/cnt), (int)(sumU/cnt), (int)(sumV/cnt));
        }
    }
}

int vr_render_frame(VideoRenderer* vr) {
    if (!vr || !vr->video_ctx) return 0;
    if (!vr->frame || !vr->yuv_frame || !vr->yuv_buffer) {
        nob_log(NOB_ERROR, "Video frame buffers are not initialized");
        return 0;
    }

    for (;;) {
        int recv = avcodec_receive_frame(vr->video_ctx, vr->frame);
        if (recv == 0) {
            AVFrame* use_frame = vr->frame;
            AVFrame* tmp_sw = NULL;

            if (vr->hw_device_ctx) {
                tmp_sw = av_frame_alloc();
                if (tmp_sw) {
                    int transfer_err = av_hwframe_transfer_data(tmp_sw, vr->frame, 0);
                    if (transfer_err == 0) {
                        int expected_ls0 = av_image_get_linesize(tmp_sw->format, tmp_sw->width, 0);
                        int expected_ls1 = av_image_get_linesize(tmp_sw->format, tmp_sw->width, 1);
                        int bad = 0;
                        if (expected_ls0 <= 0 || tmp_sw->linesize[0] <= 0 || tmp_sw->data[0] == NULL) bad = 1;
                        if (expected_ls1 > 0) {
                            if (tmp_sw->linesize[1] <= 0 || tmp_sw->data[1] == NULL) bad = 1;
                        }
                        if (bad) {
                            nob_log(NOB_WARNING, "HW->SW transfer produced invalid software frame (format=%d w=%d h=%d ls0=%d ls1=%d)",
                                tmp_sw->format, tmp_sw->width, tmp_sw->height, tmp_sw->linesize[0], tmp_sw->linesize[1]);
                            av_frame_free(&tmp_sw);
                            tmp_sw = NULL;
                        } else {
                            use_frame = tmp_sw;
                        }
                    } else {
                        nob_log(NOB_WARNING, "HW->SW transfer failed (err=%d)", transfer_err);
                        av_frame_free(&tmp_sw);
                        tmp_sw = NULL;
                    }
                } else {
                    nob_log(NOB_WARNING, "Failed to allocate tmp_sw for HW transfer");
                }
            }

            if (!use_frame->data[0] || use_frame->linesize[0] <= 0 || use_frame->width <= 0 || use_frame->height <= 0) {
                nob_log(NOB_WARNING, "Dropped frame: invalid source pointers/linesize (format=%d, w=%d, h=%d, ls0=%d)",
                    use_frame->format, use_frame->width, use_frame->height, use_frame->linesize[0]);
                if (tmp_sw) av_frame_free(&tmp_sw);
                av_frame_unref(vr->frame);
                if (vr->hw_device_ctx && !vr->hw_disabled) {
                    vr->hw_bad_frame_count++;
                    if (vr->hw_bad_frame_count >= 5) {
                        nob_log(NOB_ERROR, "Too many bad HW->SW frames, disabling HW and reloading as software decode");
                        char fname[512];
                        snprintf(fname, sizeof(fname), "%s", vr->current_filename[0] ? vr->current_filename : "");
                        if (vr->hw_device_ctx) {
                            av_buffer_unref(&vr->hw_device_ctx);
                            vr->hw_device_ctx = NULL;
                        }
                        vr->hw_pix_fmt = AV_PIX_FMT_NONE;
                        vr->hw_device_type = AV_HWDEVICE_TYPE_NONE;
                        vr->hw_device_name[0] = '\0';
                        vr_reset_stream(vr);
                        if (fname[0]) {
                            if (!vr_load(vr, fname, "none")) {
                                nob_log(NOB_ERROR, "Failed to reload file without HW: %s", fname);
                            }
                        }
                        vr->hw_disabled = 1;
                        return 0;
                    }
                }
                continue;
            }

            if (!vr->filter_graph) {
                if (vr_init_deinterlace_filter(vr, use_frame) < 0) {
                    nob_log(NOB_WARNING, "Failed to initialize deinterlace filter, continuing without it");
                }
            }

            AVFrame* final_frame = use_frame;

            if (vr->filter_graph) {
                if (av_buffersrc_add_frame_flags(vr->buffersrc_ctx, use_frame, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0) {
                    if (av_buffersink_get_frame(vr->buffersink_ctx, vr->filtered_frame) >= 0) {
                        final_frame = vr->filtered_frame;
                        static int logged_filter_use = 0;
                        if (!logged_filter_use) {
                            logged_filter_use = 1;
                        }
                    }
                }
            }

            if (final_frame->format != vr->sws_src_pix_fmt) {
                if (vr->sws_ctx) sws_freeContext(vr->sws_ctx);
                vr->sws_ctx = sws_getContext(
                    final_frame->width, final_frame->height, final_frame->format,
                    final_frame->width, final_frame->height, AV_PIX_FMT_YUV420P,
                    SWS_LANCZOS | SWS_ACCURATE_RND, NULL, NULL, NULL);
                vr->sws_src_pix_fmt = final_frame->format;
                if (!vr->sws_ctx) {
                    nob_log(NOB_ERROR, "Failed to create sws_ctx for format %d", final_frame->format);
                    if (final_frame == vr->filtered_frame) av_frame_unref(vr->filtered_frame);
                    if (tmp_sw) av_frame_free(&tmp_sw);
                    av_frame_unref(vr->frame);
                    continue;
                }
            }

            int scaled_h = sws_scale(vr->sws_ctx,
                (const uint8_t* const*)final_frame->data,
                final_frame->linesize, 0, final_frame->height,
                vr->yuv_frame->data, vr->yuv_frame->linesize);
            if (scaled_h <= 0) {
                nob_log(NOB_WARNING, "sws_scale failed for frame format=%d", final_frame->format);
                if (final_frame == vr->filtered_frame) {
                    av_frame_unref(vr->filtered_frame);
                }
                if (tmp_sw) av_frame_free(&tmp_sw);
                av_frame_unref(vr->frame);
                continue;
            }

            if (final_frame == vr->filtered_frame) {
                av_frame_unref(vr->filtered_frame);
            }
            if (tmp_sw) av_frame_free(&tmp_sw);

            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.y);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vr->width, vr->height,
                            GL_RED, GL_UNSIGNED_BYTE, vr->yuv_frame->data[0]);
            glBindTexture(GL_TEXTURE_2D, 0);

            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.u);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vr->width / 2, vr->height / 2,
                            GL_RED, GL_UNSIGNED_BYTE, vr->yuv_frame->data[1]);
            glBindTexture(GL_TEXTURE_2D, 0);

            glBindTexture(GL_TEXTURE_2D, vr->yuv_textures.v);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vr->width / 2, vr->height / 2,
                            GL_RED, GL_UNSIGNED_BYTE, vr->yuv_frame->data[2]);
            glBindTexture(GL_TEXTURE_2D, 0);

            if (vr->ambient_glow) vr_sample_ambient_colors(vr);

            vr->hw_bad_frame_count = 0;
            vr->video_ready = 1;

            int64_t vts = vr->frame->best_effort_timestamp;
            if (vts != AV_NOPTS_VALUE) {
                double vts_sec = vts * av_q2d(vr->video_time_base);
                if (!vr->start_time_set) {
                    vr->start_time = vts_sec;
                    vr->start_time_set = 1;
                }
                vr->current_time = vts_sec - vr->start_time;

                if (vr->frame_history_size < 32) {
                    vr->frame_history[vr->frame_history_size++] = vr->current_time;
                } else {
                    for (int i = 1; i < 32; i++) vr->frame_history[i-1] = vr->frame_history[i];
                    vr->frame_history[31] = vr->current_time;
                }
                vr->frame_history_pos = vr->frame_history_size - 1;
            }
            vr->playback_speed = vr->playback_speed > 0 ? vr->playback_speed : 1.0f;
            return 1;
        }

        if (recv != AVERROR(EAGAIN)) {
            nob_log(NOB_WARNING, "Video receive_frame failed: %d", recv);
            break;
        }
        if (pkt_queue_is_empty(&vr->video_pktq)) break;
        AVPacket pkt;
        if (!pkt_queue_pop(&vr->video_pktq, &pkt)) break;
        int send_ret = avcodec_send_packet(vr->video_ctx, &pkt);
        av_packet_unref(&pkt);
        if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) {
            nob_log(NOB_WARNING, "Video send_packet failed: %d", send_ret);
        }
    }
    return 0;
}

YUVTextures vr_get_texture(VideoRenderer* vr) {
    return (vr && vr->video_ready) ? vr->yuv_textures : (YUVTextures){0, 0, 0};
}

GLuint vr_get_subtitle_texture(VideoRenderer* vr) {
    return vr ? vr->subtitle_texture : 0;
}

double vr_get_video_time(VideoRenderer* vr) {
    return vr ? vr->current_time : 0.0;
}

double vr_get_audio_time(VideoRenderer* vr) {
    if (!vr || !vr->audio_dev || !vr->audio_clock_valid) return vr ? vr->current_time : 0.0;
    return vr_get_audio_clock(vr);
}

void vr_resync_audio(VideoRenderer* vr, double target_time) {
    if (!vr || !vr->audio_dev) return;
    SDL_ClearQueuedAudio(vr->audio_dev);
    if (vr->audio_ctx && !vr->passthrough_active) avcodec_flush_buffers(vr->audio_ctx);
    if (vr->spdif_bsf) av_bsf_flush(vr->spdif_bsf);
    vr->audio_clock_base      = target_time;
    vr->audio_clock_pts       = 0.0;
    vr->audio_base_samples    = 0;
    vr->audio_samples_written = 0;
    vr->audio_clock_valid     = 0;
}

int vr_render_subtitles(VideoRenderer* vr, double seconds) {
    if (!vr || !vr->ass_renderer) return 0;
    if (vr->current_subtitle < 0) return 0;
    if (!vr->ass_track) return 0;

    int changed = 0;
    ASS_Image* img = ass_render_frame(vr->ass_renderer, vr->ass_track,
                                      (long long)(seconds * 1000.0 + vr->subtitle_offset_ms), &changed);
    if (!img) return 0;

    if (!vr->subtitle_texture) {
        glGenTextures(1, &vr->subtitle_texture);
        glBindTexture(GL_TEXTURE_2D, vr->subtitle_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, vr->width, vr->height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, 0);
        vr->subtitle_texture_valid = 0;
    }

    if (changed == 0 && vr->subtitle_texture_valid) {
        return 1;
    }

    void* pixels = NULL;
    int pitch = vr->width * 4;
    
    static uint8_t* subtitle_buffer = NULL;
    static int subtitle_buffer_size = 0;
    int needed_size = pitch * vr->height;
    
    if (subtitle_buffer_size < needed_size) {
        free(subtitle_buffer);
        subtitle_buffer = (uint8_t*)malloc(needed_size);
        subtitle_buffer_size = needed_size;
    }
    
    if (!subtitle_buffer) return 0;
    pixels = subtitle_buffer;
    
    memset(pixels, 0, (size_t)pitch * vr->height);

    for (ASS_Image* p = img; p; p = p->next) {
        int x = p->dst_x;
        int y = p->dst_y;
        int w = p->w;
        int h = p->h;

        int bmp_ox = 0, bmp_oy = 0;
        if (x < 0) { bmp_ox = -x; w += x; x = 0; }
        if (y < 0) { bmp_oy = -y; h += y; y = 0; }
        if (x + w > vr->width)  w = vr->width  - x;
        if (y + h > vr->height) h = vr->height - y;
        if (w <= 0 || h <= 0) continue;

        uint32_t color = p->color;
        uint8_t cr    = (color >> 24) & 0xFF;
        uint8_t cg    = (color >> 16) & 0xFF;
        uint8_t cb    = (color >>  8) & 0xFF;
        uint8_t a_inv =  color        & 0xFF;

        for (int j = 0; j < h; j++) {
            const uint8_t* src = p->bitmap + (bmp_oy + j) * p->stride + bmp_ox;
            uint8_t* dst = (uint8_t*)pixels + (y + j) * pitch + x * 4;
            for (int i = 0; i < w; i++) {
                int src_a = (src[i] * (255 - (int)a_inv)) / 255;
                if (src_a == 0) continue;

                uint8_t* d = dst + i * 4;
                int dst_a = d[3];

                if (dst_a == 0) {
                    d[0] = cr;
                    d[1] = cg;
                    d[2] = cb;
                    d[3] = (uint8_t)src_a;
                } else {
                    int out_a = src_a + (dst_a * (255 - src_a)) / 255;
                    if (out_a == 0) continue;
                    d[0] = (uint8_t)((cr * src_a + d[0] * dst_a * (255 - src_a) / 255) / out_a);
                    d[1] = (uint8_t)((cg * src_a + d[1] * dst_a * (255 - src_a) / 255) / out_a);
                    d[2] = (uint8_t)((cb * src_a + d[2] * dst_a * (255 - src_a) / 255) / out_a);
                    d[3] = (uint8_t)out_a;
                }
            }
        }
    }

    glBindTexture(GL_TEXTURE_2D, vr->subtitle_texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vr->width, vr->height,
                    GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    
    vr->subtitle_texture_valid = 1;
    return 1;
}

void vr_seek(VideoRenderer* vr, double seconds) {
    if (!vr || !vr->fmt_ctx || vr->video_stream_index < 0) return;

    seconds = FFMAX(0.0, seconds);
    if (vr->fmt_ctx->duration != AV_NOPTS_VALUE)
        seconds = FFMIN(seconds, (double)vr->fmt_ctx->duration / AV_TIME_BASE);

    int64_t ts      = (int64_t)llround(seconds * AV_TIME_BASE);
    int64_t min_ts  = ts - 2 * AV_TIME_BASE;
    int ret = avformat_seek_file(vr->fmt_ctx, -1, min_ts, ts, ts, 0);
    if (ret < 0)
        ret = av_seek_frame(vr->fmt_ctx, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        nob_log(NOB_WARNING, "vr_seek: seek to %.2f failed", seconds);
        return;
    }

    avcodec_flush_buffers(vr->video_ctx);
    if (vr->audio_ctx)    avcodec_flush_buffers(vr->audio_ctx);
    if (vr->subtitle_ctx) avcodec_flush_buffers(vr->subtitle_ctx);
    if (vr->audio_dev)    SDL_ClearQueuedAudio(vr->audio_dev);

    vr->subtitle_texture_valid = 0;

    if (vr->filter_graph) {
        avfilter_graph_free(&vr->filter_graph);
        vr->filter_graph   = NULL;
        vr->buffersrc_ctx  = NULL;
        vr->buffersink_ctx = NULL;
    }

    if (vr->ass_track && vr->ass_lib) {
        ass_free_track(vr->ass_track);
        vr->ass_track = ass_new_track(vr->ass_lib);
        if (vr->ass_track) {
            vr->ass_track->PlayResX = vr->width;
            vr->ass_track->PlayResY = vr->height;
            if (vr->subtitle_stream_index >= 0) {
                AVStream* st = vr->fmt_ctx->streams[vr->subtitle_stream_index];
                if (st->codecpar->extradata_size > 0) {
                    ass_process_codec_private(vr->ass_track,
                        (char*)st->codecpar->extradata,
                        st->codecpar->extradata_size);
                }
            }
        }
    }

    if (vr->pending_valid) {
        av_packet_unref(&vr->pending_pkt);
        vr->pending_valid = 0;
    }
    pkt_queue_clear(&vr->video_pktq);
    pkt_queue_clear(&vr->audio_pktq);

    vr->current_time          = seconds;
    vr->last_time             = seconds;
    vr->seeking               = 1;
    vr->audio_clock_valid     = 0;
    vr->audio_clock_pts       = 0.0;
    vr->audio_base_samples    = 0;
    vr->audio_samples_written = 0;

    int was_paused          = vr->clock_paused;
    vr->clock_start_time    = seconds;
    vr->clock_start_ticks   = SDL_GetTicks();
    vr->clock_pause_accum   = 0;
    vr->clock_paused        = was_paused;
    if (was_paused) vr->clock_pause_ticks = vr->clock_start_ticks;
}

double vr_get_time(VideoRenderer* vr) {
    if (!vr) return 0.0;

    double t;
    if (vr->audio_dev && vr->audio_clock_valid) {
        double audio_time = vr_get_audio_clock(vr);
        double master     = vr_get_master_time(vr);
        t = (master - audio_time > 1.0) ? master : audio_time;
    } else {
        double master = vr_get_master_time(vr);
        double frame_dur = 1.0;
        if (vr->fmt_ctx && vr->video_stream_index >= 0) {
            AVStream* st = vr->fmt_ctx->streams[vr->video_stream_index];
            if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0)
                frame_dur = (double)st->avg_frame_rate.den / (double)st->avg_frame_rate.num;
        }
        t = (master > vr->current_time + frame_dur) ? vr->current_time : (master > vr->current_time ? master : vr->current_time);
    }

    if (!vr->seeking && t < vr->last_time) return vr->last_time;
    vr->seeking  = 0;
    vr->last_time = t;
    return t;
}

void vr_next_frame(VideoRenderer* vr, int count) {
    if (!vr || count == 0) return;
    int step = (count > 0) ? 1 : -1;
    int n = abs(count);
    double frame_duration = 0.04;

    if (vr->video_ctx && vr->video_time_base.num > 0 && vr->video_time_base.den > 0) {
        if (vr->fmt_ctx && vr->video_stream_index >= 0) {
            AVStream* stream = vr->fmt_ctx->streams[vr->video_stream_index];
            if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
                frame_duration = 1.0 / av_q2d(stream->avg_frame_rate);
            } else {
                frame_duration = av_q2d(vr->video_time_base);
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (step > 0) {
            int rendered = 0;
            int tries = 0;
            while (!rendered && tries < 32) {
                vr_demux_packets(vr);
                rendered = vr_render_frame(vr);
                tries++;
            }
        } else {
            double target_time = vr->current_time - frame_duration;
            if (target_time < 0.0) target_time = 0.0;
            vr_seek(vr, target_time);

            int tries = 0;
            while (tries < 128) {
                vr_demux_packets(vr);
                if (vr_render_frame(vr)) {
                    if (vr->current_time >= target_time - 0.001) break;
                }
                tries++;
            }
        }

        vr->last_time = vr->current_time;
        vr->clock_start_time = vr->current_time;
        vr->clock_start_ticks = SDL_GetTicks();
        vr->clock_pause_accum = 0;
        if (vr->clock_paused) {
            vr->clock_pause_ticks = vr->clock_start_ticks;
        }
        vr->seeking = 1;
        vr_resync_audio(vr, vr->current_time);
    }
}

void vr_set_speed(VideoRenderer* vr, double speed) {
    if (!vr) return;
    if (speed <= 0.0) speed = 1.0;
    double now_time = vr_get_master_time(vr);
    vr->playback_speed = speed;
    vr->clock_start_time = now_time;
    vr->clock_start_ticks = SDL_GetTicks();
    vr->clock_pause_accum = 0;
    if (vr->clock_paused) {
        vr->clock_pause_ticks = vr->clock_start_ticks;
    }
    vr->seeking = 1;
}

void vr_set_volume(VideoRenderer* vr, float volume) {
    if (!vr) return;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 2.0f) volume = 2.0f;
    vr->audio_volume = volume;
}

void vr_set_os_passthrough(VideoRenderer* vr, int enabled) {
    if (!vr) return;
    enabled = enabled ? 1 : 0;
    if (vr->os_passthrough == enabled) return;
    vr->os_passthrough = enabled;
    if (vr->current_audio >= 0) {
        vr_select_audio_track(vr, vr->current_audio);
    }
}

int vr_get_os_passthrough(VideoRenderer* vr) {
    return vr ? vr->os_passthrough : 0;
}

int vr_is_os_passthrough_active(VideoRenderer* vr) {
    return vr ? vr->passthrough_active : 0;
}

void vr_set_night_mode(VideoRenderer* vr, int enabled) {
    if (!vr) return;
    vr->night_mode = enabled ? 1 : 0;
    if (!vr->night_mode) {
        vr->night_env = 0.0f;
        vr->night_gain = 1.0f;
    }
}

int vr_get_night_mode(VideoRenderer* vr) {
    return vr ? vr->night_mode : 0;
}

void vr_set_ambient_glow(VideoRenderer* vr, int enabled) {
    if (!vr) return;
    vr->ambient_glow = enabled ? 1 : 0;
}

int vr_get_ambient_glow(VideoRenderer* vr) {
    return vr ? vr->ambient_glow : 0;
}

void vr_get_ambient_colors(VideoRenderer* vr, SDL_Color top[AMBIENT_ZONES], SDL_Color bottom[AMBIENT_ZONES], SDL_Color left[AMBIENT_ZONES], SDL_Color right[AMBIENT_ZONES]) {
    SDL_Color zero = {0, 0, 0, 255};
    if (!vr) {
        if (top)    for (int i = 0; i < AMBIENT_ZONES; i++) top[i]    = zero;
        if (bottom) for (int i = 0; i < AMBIENT_ZONES; i++) bottom[i] = zero;
        if (left)   for (int i = 0; i < AMBIENT_ZONES; i++) left[i]   = zero;
        if (right)  for (int i = 0; i < AMBIENT_ZONES; i++) right[i]  = zero;
        return;
    }
    if (top)    memcpy(top,    vr->ambient_top,    sizeof(vr->ambient_top));
    if (bottom) memcpy(bottom, vr->ambient_bottom, sizeof(vr->ambient_bottom));
    if (left)   memcpy(left,   vr->ambient_left,   sizeof(vr->ambient_left));
    if (right)  memcpy(right,  vr->ambient_right,  sizeof(vr->ambient_right));
}

void vr_set_subtitle_style_override(VideoRenderer* vr, uint32_t color_rgb, int size, int margin_bottom) {
    if (!vr) return;
    vr->subtitle_override_color_rgb = color_rgb & 0xFFFFFF;
    if (size < 8) size = 8;
    if (size > 96) size = 96;
    if (margin_bottom < 0) margin_bottom = 0;
    if (margin_bottom > 1000) margin_bottom = 1000;
    vr->subtitle_override_size = size;
    vr->subtitle_override_margin_bottom = margin_bottom;
    vr->subtitle_texture_valid = 0;
}

int vr_get_subtitle_style_mode(VideoRenderer* vr) {
    return vr_subtitle_style_mode(vr);
}

void vr_set_aspect_ratio_mode(VideoRenderer* vr, unsigned int x, unsigned int y) {
    if (!vr) return;
    vr->ar_x = x;
    vr->ar_y = y;
}

void vr_set_zoom(VideoRenderer* vr, int zoom) {
    if (!vr) return;
    if (zoom < 1) zoom = 1;
    vr->zoom_percent = zoom;
}

int vr_get_zoom(VideoRenderer* vr) {
    return vr ? vr->zoom_percent : 100;
}

void vr_load_overlay_shader(VideoRenderer* vr, Shader* shader) {
    if (!vr) return;
    
    if (vr->overlay_shader_program != 0) {
        glDeleteProgram(vr->overlay_shader_program);
        vr->overlay_shader_program = 0;
    }
    
    vr->overlay_shader = shader;
    
    if (shader && shader->vert_src && shader->frag_src) {
        vr->overlay_shader_program = gl_create_program(shader->vert_src, shader->frag_src);
    }

    if (shader)
        nob_log(NOB_INFO, "Overlay shader '%s' loaded", shader->shader_name);
    else
        nob_log(NOB_INFO, "Overlay shader unloaded");
}

void vr_capture_framebuffer_for_overlay(VideoRenderer* vr, int x, int y, int w, int h) {
    if (!vr) return;
    
    if (vr->overlay_texture == 0) {
        glGenTextures(1, &vr->overlay_texture);
    }
    
    glBindTexture(GL_TEXTURE_2D, vr->overlay_texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, x, y, w, h, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void vr_render_overlay_shader(VideoRenderer* vr, int x, int y, int w, int h, int screen_w, int screen_h) {
    if (!vr || vr->overlay_shader_program == 0) return;
    
    if (g_quad_vao == 0) gl_init_quad_renderer();
    
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    
    glUseProgram(vr->overlay_shader_program);
    
    static Uint32 frame_count = 0;
    frame_count++;
    
    glUniform2f(glGetUniformLocation(vr->overlay_shader_program, "u_src_size"), 
                (float)w, (float)h);
    glUniform2f(glGetUniformLocation(vr->overlay_shader_program, "u_dst_size"), 
                (float)screen_w, (float)screen_h);
    glUniform1ui(glGetUniformLocation(vr->overlay_shader_program, "u_frame"), 
                frame_count);
    
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, vr->overlay_texture);
    glUniform1i(glGetUniformLocation(vr->overlay_shader_program, "u_source"), 0);
    
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, vr->overlay_texture);
    glUniform1i(glGetUniformLocation(vr->overlay_shader_program, "u_buf1"), 1);
    
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, vr->overlay_texture);
    glUniform1i(glGetUniformLocation(vr->overlay_shader_program, "u_buf2"), 2);
    
    float matrix[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    glUniformMatrix4fv(glGetUniformLocation(vr->overlay_shader_program, "u_mvp"), 1, GL_FALSE, matrix);
    
    glBindVertexArray(g_quad_vao);
    
    float norm_x = (2.0f * x / screen_w) - 1.0f;
    float norm_y = 1.0f - (2.0f * y / screen_h);
    float norm_w = (2.0f * w / screen_w);
    float norm_h = (2.0f * h / screen_h);
    
    float quad_vertices[] = {
        norm_x,           norm_y,           0.0f, 1.0f,
        norm_x,           norm_y - norm_h,  0.0f, 0.0f,
        norm_x + norm_w,  norm_y,           1.0f, 1.0f,
        norm_x + norm_w,  norm_y - norm_h,  1.0f, 0.0f
    };
    
    glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad_vertices), quad_vertices);
    
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void vr_set_overlay_shader_apply_to_subs(VideoRenderer* vr, bool apply) {
    if (!vr) return;
    vr->overlay_shader_apply_to_subs = apply;
}

bool vr_get_overlay_shader_apply_to_subs(VideoRenderer* vr) {
    return vr ? vr->overlay_shader_apply_to_subs : false;
}

void vr_set_overlay_shader_include_letterbox(VideoRenderer* vr, bool include) {
    if (!vr) return;
    vr->overlay_shader_include_letterbox = include;
}

bool vr_get_overlay_shader_include_letterbox(VideoRenderer* vr) {
    return vr ? vr->overlay_shader_include_letterbox : false;
}

GLuint vr_get_overlay_shader_program(VideoRenderer* vr) {
    return vr ? vr->overlay_shader_program : 0;
}

Shader* vr_get_overlay_shader(VideoRenderer* vr) {
    return vr ? vr->overlay_shader : NULL;
}

float vr_get_volume(VideoRenderer* vr) {
    return vr ? vr->audio_volume : 1.0f;
}

double vr_get_duration(VideoRenderer* vr) {
    if (!vr || !vr->fmt_ctx || vr->fmt_ctx->duration == AV_NOPTS_VALUE) return 0.0;
    return (double)vr->fmt_ctx->duration / AV_TIME_BASE;
}

int vr_get_audio_track_count(VideoRenderer* vr) {
    return vr ? vr->audio_count : 0;
}

const char* vr_get_audio_track_name(VideoRenderer* vr, int idx) {
    if (!vr || idx < 0 || idx >= vr->audio_count) return NULL;
    return vr->audio_names[idx];
}

int vr_get_subtitle_track_count(VideoRenderer* vr) {
    return vr ? vr->subtitle_count : 0;
}

const char* vr_get_subtitle_track_name(VideoRenderer* vr, int idx) {
    if (!vr || idx < 0 || idx >= vr->subtitle_count) return NULL;
    return vr->subtitle_names[idx];
}

void vr_select_audio_track(VideoRenderer* vr, int idx) {
    if (!vr || idx < 0 || idx >= vr->audio_count) return;

    double t = vr->current_time;

    vr->audio_stream_index = vr->audio_streams[idx];
    vr->current_audio = idx;

    vr->audio_clock_base = 0.0;
    vr->audio_base_samples = 0;
    vr->audio_samples_written = 0;
    vr->audio_clock_valid = 0;

    if (vr->pending_valid) {
        av_packet_unref(&vr->pending_pkt);
        vr->pending_valid = 0;
    }
    pkt_queue_clear(&vr->audio_pktq);

    if (vr->audio_dev) { SDL_CloseAudioDevice(vr->audio_dev); vr->audio_dev = 0; }
    if (vr->audio_ctx) { avcodec_free_context(&vr->audio_ctx); vr->audio_ctx = NULL; }
    if (vr->swr_ctx)   { swr_free(&vr->swr_ctx); vr->swr_ctx = NULL; }
    if (vr->spdif_bsf) { av_bsf_free(&vr->spdif_bsf); vr->spdif_bsf = NULL; }
    vr->spdif_manual = 0;
    vr->passthrough_no_digital_device = 0;
    if (vr->audio_frame) { av_frame_free(&vr->audio_frame); vr->audio_frame = NULL; }

    AVStream* stream = vr->fmt_ctx->streams[vr->audio_stream_index];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) return;
    vr->audio_ctx = avcodec_alloc_context3(codec);
    if (!vr->audio_ctx) {
        nob_log(NOB_ERROR, "Failed to allocate audio decoder context for selected track %d", idx);
        return;
    }
    avcodec_parameters_to_context(vr->audio_ctx, stream->codecpar);
    if (avcodec_open2(vr->audio_ctx, (AVCodec*)codec, NULL) < 0) {
        avcodec_free_context(&vr->audio_ctx);
        vr->audio_ctx = NULL;
        return;
    }
    vr->audio_time_base = stream->time_base;

    SDL_AudioSpec want;
    SDL_zero(want);
    vr->passthrough_active = vr_audio_should_passthrough(vr);
    want.freq = vr->passthrough_active ? 48000 : vr->audio_ctx->sample_rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = vr->passthrough_active ? 2048 : 1024;
    want.callback = NULL;
    vr->audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &vr->audio_spec,
                                         SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (!vr->audio_dev) {
        nob_log(NOB_ERROR, "SDL_OpenAudioDevice failed: %s", SDL_GetError());
        return;
    }
    SDL_PauseAudioDevice(vr->audio_dev, 0);

    if (vr->passthrough_active) {
        const AVBitStreamFilter* spdif = av_bsf_get_by_name("spdif");
        if (!spdif) {
            if (amp_audio_device_supports_passthrough()) {
                nob_log(NOB_INFO, "Passthrough: SPDIF BSF unavailable, using manual IEC 61937 framing");
                vr->spdif_manual = 1;
            } else {
                nob_log(NOB_WARNING, "Passthrough: SPDIF BSF unavailable, output is not a digital audio device");
                vr->passthrough_active = 0;
                vr->passthrough_no_digital_device = 1;
            }
        } else if (av_bsf_alloc(spdif, &vr->spdif_bsf) < 0) {
            nob_log(NOB_WARNING, "Passthrough: av_bsf_alloc failed, passthrough disabled");
            vr->passthrough_active = 0;
        } else {
            vr->spdif_bsf->time_base_in = stream->time_base;
            if (avcodec_parameters_copy(vr->spdif_bsf->par_in, stream->codecpar) < 0) {
                nob_log(NOB_WARNING, "Passthrough: avcodec_parameters_copy failed");
                av_bsf_free(&vr->spdif_bsf);
                vr->spdif_bsf = NULL;
                vr->passthrough_active = 0;
            } else if (av_bsf_init(vr->spdif_bsf) < 0) {
                nob_log(NOB_WARNING, "Passthrough: av_bsf_init failed");
                av_bsf_free(&vr->spdif_bsf);
                vr->spdif_bsf = NULL;
                vr->passthrough_active = 0;
            }
        }
    }

    if (!vr->passthrough_active) {
        AVChannelLayout in_layout = vr->audio_ctx->ch_layout;
        AVChannelLayout out_layout;
        av_channel_layout_default(&out_layout, 2);
        if (swr_alloc_set_opts2(&vr->swr_ctx,
            &out_layout, AV_SAMPLE_FMT_S16, vr->audio_spec.freq,
            &in_layout, vr->audio_ctx->sample_fmt, vr->audio_ctx->sample_rate,
            0, NULL) < 0 || !vr->swr_ctx) {
            nob_log(NOB_ERROR, "Failed to allocate resampler for selected audio track %d", idx);
            return;
        }
        if (swr_init(vr->swr_ctx) < 0) {
            nob_log(NOB_ERROR, "Failed to initialize resampler for selected audio track %d", idx);
            swr_free(&vr->swr_ctx);
            return;
        }
        vr->audio_frame = av_frame_alloc();
        if (!vr->audio_frame) {
            nob_log(NOB_ERROR, "Failed to allocate audio frame for selected track %d", idx);
            return;
        }
    }

    vr_seek(vr, t);
}

void vr_select_subtitle_track(VideoRenderer* vr, int idx) {
    if (!vr) return;

    if (vr->subtitle_ctx) {
        avcodec_free_context(&vr->subtitle_ctx);
        vr->subtitle_ctx = NULL;
    }
    if (vr->ass_track) {
        ass_free_track(vr->ass_track);
        vr->ass_track = NULL;
    }
    if (vr->subtitle_texture) {
        glDeleteTextures(1, &vr->subtitle_texture);
        vr->subtitle_texture = 0;
        vr->subtitle_texture_valid = 0;
    }

    if (idx < 0 || idx >= vr->subtitle_count) {
        vr->current_subtitle = -1;
        vr->subtitle_stream_index = -1;
        return;
    }

    vr->subtitle_stream_index = vr->subtitle_streams[idx];
    vr->current_subtitle = idx;

    const AVStream* stream = vr->fmt_ctx->streams[vr->subtitle_stream_index];

    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (codec) {
        vr->subtitle_ctx = avcodec_alloc_context3(codec);
        if (vr->subtitle_ctx) {
            avcodec_parameters_to_context(vr->subtitle_ctx, stream->codecpar);
            if (avcodec_open2(vr->subtitle_ctx, (AVCodec*)codec, NULL) < 0) {
                avcodec_free_context(&vr->subtitle_ctx);
                vr->subtitle_ctx = NULL;
            }
        }
    }

    if (vr->ass_lib && vr->ass_renderer) {
        vr->ass_track = ass_new_track(vr->ass_lib);
        if (vr->ass_track) {
            vr->ass_track->PlayResX = vr->width;
            vr->ass_track->PlayResY = vr->height;
            if (stream->codecpar->extradata_size > 0) {
                ass_process_codec_private(vr->ass_track,
                    (char*)stream->codecpar->extradata,
                    stream->codecpar->extradata_size);
            }
        }
    }

    double current_pos = vr->current_time;

    vr_seek(vr, current_pos);

    AVPacket pkt;
    int reads = 0;
    while (reads < 200) {
        if (av_read_frame(vr->fmt_ctx, &pkt) < 0) break;
        reads++;

        if (pkt.stream_index == vr->subtitle_stream_index) {
            double pkt_time = 0.0;
            if (pkt.pts != AV_NOPTS_VALUE) {
                pkt_time = (double)av_rescale_q(pkt.pts,
                    vr->fmt_ctx->streams[pkt.stream_index]->time_base,
                    AV_TIME_BASE_Q) / (double)AV_TIME_BASE;
                if (vr->fmt_ctx->start_time != AV_NOPTS_VALUE)
                    pkt_time -= (double)vr->fmt_ctx->start_time / AV_TIME_BASE;
            }
            vr_process_subtitle(vr, &pkt);
            av_packet_unref(&pkt);
            if (pkt_time > current_pos + 0.1) break;
        } else if (pkt.stream_index == vr->video_stream_index) {
            if (!pkt_queue_is_full(&vr->video_pktq))
                pkt_queue_push(&vr->video_pktq, &pkt);
            av_packet_unref(&pkt);
        } else if (vr->audio_ctx && pkt.stream_index == vr->audio_stream_index) {
            if (!pkt_queue_is_full(&vr->audio_pktq))
                pkt_queue_push(&vr->audio_pktq, &pkt);
            av_packet_unref(&pkt);
        } else {
            av_packet_unref(&pkt);
        }
    }

    if (vr->ass_renderer && vr->ass_track)
        vr_render_subtitles(vr, current_pos);
}

void vr_set_paused(VideoRenderer* vr, int paused) {
    if (!vr) return;
    if (vr->audio_dev) {
        SDL_PauseAudioDevice(vr->audio_dev, paused ? 1 : 0);
    }
    if (paused && !vr->clock_paused) {
        vr->clock_pause_ticks = SDL_GetTicks();
        vr->clock_paused = 1;
    } else if (!paused && vr->clock_paused) {
        Uint32 now = SDL_GetTicks();
        vr->clock_pause_accum += (now - vr->clock_pause_ticks);
        vr->clock_paused = 0;
    }
}

void vr_free(VideoRenderer* vr) {
    if (!vr) return;
    vr_reset_stream(vr);
    if (vr->audio_dev) {
        SDL_PauseAudioDevice(vr->audio_dev, 1);
        SDL_CloseAudioDevice(vr->audio_dev);
        vr->audio_dev = 0;
    }
    pkt_queue_free(&vr->video_pktq);
    pkt_queue_free(&vr->audio_pktq);
    free(vr);
}
