#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif
#include <string.h>
#include <math.h>
#if (defined(__x86_64__) || defined(_M_X64) || defined(__amd64__)) && !(defined(__APPLE__) || defined(USE_SSE2_SIMD))
#define USE_SSE2_SIMD 1
#include <emmintrin.h>
#else
#define USE_SSE2_SIMD 0
#endif
#include "../thirdparty/SDL2/SDL.h"
#include "../thirdparty/tinyfd.h"
#include "../thirdparty/nob.h"
#include "config.h"

typedef enum {
    TOOL_PEN,
    TOOL_ERASER,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_CIRCLE,
    TOOL_FILLED_RECT,
    TOOL_FILLED_CIRCLE,
} DrawTool;

typedef struct {
    int x, y;
} Point;

typedef struct {
    Point* points;
    int point_count;
    int point_capacity;
    SDL_Color color;
    int size;
    DrawTool tool;
    Point start;
    Point end;
} Stroke;

typedef struct {
    Stroke strokes[MAX_DRAW_STROKES];
    int stroke_count;
    int last_rendered_stroke_count;
    int needs_full_redraw;
    int stroke_rendered_point_count;
    int undo_stack[MAX_DRAW_UNDO_STACK];
    int undo_count;
    int redo_stack[MAX_DRAW_UNDO_STACK];
    int redo_count;

    DrawTool  current_tool;
    SDL_Color current_color;
    SDL_Color custom_color;
    uint32_t  brush_size;

    int   is_drawing;
    Point last_point;
    Point smooth_point;
    Point shape_start;

    int show_palette;
    int zoom_percent;
    int pan_x;
    int pan_y;
    
    Uint8* canvas_buf;
    int canvas_buf_w;
    int canvas_buf_h;

    SDL_Rect last_video_dst;
    double   last_video_time;
} DrawingState;

static SDL_Color draw_palette[7];
static const int draw_palette_count = 7;


static void draw_push_undo(DrawingState* ds);

static void draw_init(DrawingState* ds) {
    if (!ds) return;

    draw_palette[0] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_1[0], THEME_DRAW_PALETTE_COLOR_1[1], THEME_DRAW_PALETTE_COLOR_1[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[1] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_2[0], THEME_DRAW_PALETTE_COLOR_2[1], THEME_DRAW_PALETTE_COLOR_2[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[2] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_3[0], THEME_DRAW_PALETTE_COLOR_3[1], THEME_DRAW_PALETTE_COLOR_3[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[3] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_4[0], THEME_DRAW_PALETTE_COLOR_4[1], THEME_DRAW_PALETTE_COLOR_4[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[4] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_5[0], THEME_DRAW_PALETTE_COLOR_5[1], THEME_DRAW_PALETTE_COLOR_5[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[5] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_6[0], THEME_DRAW_PALETTE_COLOR_6[1], THEME_DRAW_PALETTE_COLOR_6[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    draw_palette[6] = (SDL_Color){THEME_DRAW_PALETTE_COLOR_7[0], THEME_DRAW_PALETTE_COLOR_7[1], THEME_DRAW_PALETTE_COLOR_7[2], THEME_DRAW_PALETTE_COLOR_ALPHA};

    Uint8* saved_canvas_buf = ds->canvas_buf;
    int saved_canvas_buf_w = ds->canvas_buf_w;
    int saved_canvas_buf_h = ds->canvas_buf_h;

    memset(ds, 0, sizeof(DrawingState));
    ds->current_tool  = TOOL_PEN;
    ds->current_color = (SDL_Color){THEME_DRAW_PALETTE_COLOR_1[0], THEME_DRAW_PALETTE_COLOR_1[1], THEME_DRAW_PALETTE_COLOR_1[2], THEME_DRAW_PALETTE_COLOR_ALPHA};
    ds->custom_color  = ds->current_color;
    ds->brush_size    = DRAW_BRUSH_SIZE_DEFAULT;
    ds->zoom_percent  = 100;
    ds->show_palette  = 1;
    ds->needs_full_redraw = 1;

    ds->canvas_buf = saved_canvas_buf;
    ds->canvas_buf_w = saved_canvas_buf_w;
    ds->canvas_buf_h = saved_canvas_buf_h;
}

static void draw_clear(DrawingState* ds) {
    if (!ds) return;
    draw_push_undo(ds);
    ds->stroke_count               = 0;
    ds->is_drawing                 = 0;
    ds->last_rendered_stroke_count = 0;
    ds->needs_full_redraw          = 1;
}

static void draw_notify_canvas_resized(DrawingState* ds, int canvas_w, int canvas_h) {
    if (!ds) return;
    
    if (ds->canvas_buf) free(ds->canvas_buf);
    ds->canvas_buf = (Uint8*)malloc(canvas_w * canvas_h * 4);
    if (ds->canvas_buf) {
        memset(ds->canvas_buf, 0, canvas_w * canvas_h * 4);
        ds->canvas_buf_w = canvas_w;
        ds->canvas_buf_h = canvas_h;
    }
    
    ds->needs_full_redraw = 1;
}

static void draw_free(DrawingState* ds) {
    if (!ds) return;
    for (int i = 0; i < MAX_DRAW_STROKES; i++) {
        if (ds->strokes[i].points) {
            free(ds->strokes[i].points);
            ds->strokes[i].points = NULL;
        }
    }
    if (ds->canvas_buf) {
        free(ds->canvas_buf);
        ds->canvas_buf = NULL;
    }
}

static void draw_push_undo(DrawingState* ds) {
    if (!ds) return;
    if (ds->undo_count < MAX_DRAW_UNDO_STACK) {
        ds->undo_stack[ds->undo_count++] = ds->stroke_count;
    } else {
        memmove(ds->undo_stack, ds->undo_stack + 1, sizeof(int) * (MAX_DRAW_UNDO_STACK - 1));
        ds->undo_stack[MAX_DRAW_UNDO_STACK - 1] = ds->stroke_count;
    }
    ds->redo_count = 0;
}

static int draw_undo(DrawingState* ds) {
    if (!ds || ds->undo_count == 0) return 0;
    int prev = ds->undo_stack[--ds->undo_count];
    if (ds->redo_count < MAX_DRAW_UNDO_STACK)
        ds->redo_stack[ds->redo_count++] = ds->stroke_count;
    ds->stroke_count = prev;
    ds->needs_full_redraw = 1;
    return 1;
}

static int draw_redo(DrawingState* ds) {
    if (!ds || ds->redo_count == 0) return 0;
    int next = ds->redo_stack[--ds->redo_count];
    if (ds->undo_count < MAX_DRAW_UNDO_STACK)
        ds->undo_stack[ds->undo_count++] = ds->stroke_count;
    ds->stroke_count = next;
    ds->needs_full_redraw = 1;
    return 1;
}

static void draw_add_point_to_current_stroke(DrawingState* ds, int x, int y) {
    if (!ds || ds->stroke_count >= MAX_DRAW_STROKES) return;
    Stroke* stroke = &ds->strokes[ds->stroke_count];

    if (stroke->point_count >= stroke->point_capacity) {
        int cap = stroke->point_capacity == 0 ? 256 : stroke->point_capacity * 2;
        Point* np = (Point*)realloc(stroke->points, sizeof(Point) * cap);
        if (!np) return;
        stroke->points   = np;
        stroke->point_capacity = cap;
    }

    if (ds->current_tool == TOOL_PEN || ds->current_tool == TOOL_ERASER) {
        if (stroke->point_count == 0) {
            ds->smooth_point.x = x;
            ds->smooth_point.y = y;
        } else {
            ds->smooth_point.x = (int)(DRAW_SMOOTHING_ALPHA * x + (1.0f - DRAW_SMOOTHING_ALPHA) * ds->smooth_point.x);
            ds->smooth_point.y = (int)(DRAW_SMOOTHING_ALPHA * y + (1.0f - DRAW_SMOOTHING_ALPHA) * ds->smooth_point.y);
        }
        stroke->points[stroke->point_count].x = ds->smooth_point.x;
        stroke->points[stroke->point_count].y = ds->smooth_point.y;
    } else {
        stroke->points[stroke->point_count].x = x;
        stroke->points[stroke->point_count].y = y;
    }
    stroke->point_count++;
}

static void draw_begin_stroke(DrawingState* ds, int x, int y) {
    if (!ds || ds->stroke_count >= MAX_DRAW_STROKES) return;

    draw_push_undo(ds);

    Stroke* stroke = &ds->strokes[ds->stroke_count];
    if (stroke->points) { free(stroke->points); stroke->points = NULL; }
    memset(stroke, 0, sizeof(Stroke));
    stroke->color = ds->current_color;
    stroke->size  = ds->brush_size;
    stroke->tool  = ds->current_tool;
    stroke->start.x = x;
    stroke->start.y = y;

    ds->is_drawing    = 1;
    ds->last_point.x  = x;
    ds->last_point.y  = y;
    ds->shape_start.x = x;
    ds->shape_start.y = y;
    ds->stroke_rendered_point_count = 0;

    if (ds->current_tool == TOOL_PEN ||
        ds->current_tool == TOOL_ERASER) {
        draw_add_point_to_current_stroke(ds, x, y);
    }
}

static void draw_continue_stroke(DrawingState* ds, int x, int y) {
    if (!ds || !ds->is_drawing || ds->stroke_count >= MAX_DRAW_STROKES) return;

    Stroke* stroke = &ds->strokes[ds->stroke_count];

    if (ds->current_tool == TOOL_PEN ||
        ds->current_tool == TOOL_ERASER) {
        int dx    = x - ds->last_point.x;
        int dy    = y - ds->last_point.y;
        float dist = sqrtf((float)(dx * dx + dy * dy));
        int steps = (int)(dist / 2.0f) + 1;

        for (int i = 1; i <= steps; i++) {
            float t  = (float)i / (float)steps;
            int px   = ds->last_point.x + (int)(dx * t);
            int py   = ds->last_point.y + (int)(dy * t);
            draw_add_point_to_current_stroke(ds, px, py);
        }
    } else {
        stroke->end.x = x;
        stroke->end.y = y;
    }

    ds->last_point.x = x;
    ds->last_point.y = y;
}

static void gl_draw_circle_filled_to_buffer(Uint8* pixels, int width, int height, int cx, int cy, int radius, SDL_Color color) {
    for (int dy = -radius; dy <= radius; dy++) {
        for (int dx = -radius; dx <= radius; dx++) {
            if (dx * dx + dy * dy <= radius * radius) {
                int x = cx + dx, y = cy + dy;
                if (x >= 0 && x < width && y >= 0 && y < height) {
                    int idx = (y * width + x) * 4;
                    int alpha = color.a;
                    if (alpha == 0) {
                        pixels[idx + 3] = 0;
                        continue;
                    }
                    if (alpha == 255) {
                        pixels[idx + 0] = color.r;
                        pixels[idx + 1] = color.g;
                        pixels[idx + 2] = color.b;
                        pixels[idx + 3] = color.a;
                    } else {
                        int inv = 255 - alpha;
                        pixels[idx + 0] = (color.r * alpha + pixels[idx + 0] * inv) / 255;
                        pixels[idx + 1] = (color.g * alpha + pixels[idx + 1] * inv) / 255;
                        pixels[idx + 2] = (color.b * alpha + pixels[idx + 2] * inv) / 255;
                        pixels[idx + 3] = alpha + (pixels[idx + 3] * inv) / 255;
                    }
                }
            }
        }
    }
}

static void draw_render_stroke(Stroke* stroke, DrawingState* ds) {
    if (!stroke || !ds || !ds->canvas_buf) return;

    SDL_Color color = stroke->color;
    int width = ds->canvas_buf_w;
    int height = ds->canvas_buf_h;
    Uint8* pixels = ds->canvas_buf;

    if (stroke->tool == TOOL_ERASER) {
        color = (SDL_Color){0, 0, 0, 0};
    }

    switch (stroke->tool) {
        case TOOL_PEN:
        case TOOL_ERASER:
            for (int i = 0; i < stroke->point_count; i++)
                gl_draw_circle_filled_to_buffer(pixels, width, height, stroke->points[i].x, stroke->points[i].y,
                                                 stroke->size / 2, color);
            break;
        case TOOL_LINE: {
            int x1 = stroke->start.x, y1 = stroke->start.y;
            int x2 = stroke->end.x, y2 = stroke->end.y;
            int dx = abs(x2 - x1), dy = abs(y2 - y1);
            int sx = x1 < x2 ? 1 : -1;
            int sy = y1 < y2 ? 1 : -1;
            int err = dx - dy;
            while (1) {
                for (int ty = -stroke->size / 2; ty <= stroke->size / 2; ty++)
                    for (int tx = -stroke->size / 2; tx <= stroke->size / 2; tx++)
                        gl_draw_circle_filled_to_buffer(pixels, width, height, x1 + tx, y1 + ty, 1, color);
                if (x1 == x2 && y1 == y2) break;
                int e2 = 2 * err;
                if (e2 > -dy) { err -= dy; x1 += sx; }
                if (e2 <  dx) { err += dx; y1 += sy; }
            }
            break;
        }
        case TOOL_RECT: {
            SDL_Rect r = {
                stroke->start.x < stroke->end.x ? stroke->start.x : stroke->end.x,
                stroke->start.y < stroke->end.y ? stroke->start.y : stroke->end.y,
                abs(stroke->end.x - stroke->start.x),
                abs(stroke->end.y - stroke->start.y)
            };
            for (int i = 0; i < stroke->size; i++) {
                for (int x = r.x - i; x < r.x - i + r.w + i * 2; x++) {
                    gl_draw_circle_filled_to_buffer(pixels, width, height, x, r.y - i, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, x, r.y - i + r.h + i * 2 - 1, 1, color);
                }
                for (int y = r.y - i; y < r.y - i + r.h + i * 2; y++) {
                    gl_draw_circle_filled_to_buffer(pixels, width, height, r.x - i, y, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, r.x - i + r.w + i * 2 - 1, y, 1, color);
                }
            }
            break;
        }
        case TOOL_FILLED_RECT: {
            SDL_Rect r = {
                stroke->start.x < stroke->end.x ? stroke->start.x : stroke->end.x,
                stroke->start.y < stroke->end.y ? stroke->start.y : stroke->end.y,
                abs(stroke->end.x - stroke->start.x),
                abs(stroke->end.y - stroke->start.y)
            };
            for (int y = r.y; y < r.y + r.h; y++) {
                for (int x = r.x; x < r.x + r.w; x++) {
                    gl_draw_circle_filled_to_buffer(pixels, width, height, x, y, 1, color);
                }
            }
            break;
        }
        case TOOL_CIRCLE: {
            int cx = (stroke->start.x + stroke->end.x) / 2;
            int cy = (stroke->start.y + stroke->end.y) / 2;
            int ddx = stroke->end.x - stroke->start.x;
            int ddy = stroke->end.y - stroke->start.y;
            int radius = (int)(sqrtf((float)(ddx * ddx + ddy * ddy)) / 2.0f);
            for (int w = 0; w < stroke->size; w++) {
                int r = radius - w;
                int x = r, y = 0, err = 0;
                while (x >= y) {
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx + x, cy + y, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx + y, cy + x, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx - y, cy + x, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx - x, cy + y, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx - x, cy - y, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx - y, cy - x, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx + y, cy - x, 1, color);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx + x, cy - y, 1, color);
                    if (err <= 0) { y++; err += 2 * y + 1; }
                    if (err > 0)  { x--; err -= 2 * x + 1; }
                }
            }
            break;
        }
        case TOOL_FILLED_CIRCLE: {
            int cx = (stroke->start.x + stroke->end.x) / 2;
            int cy = (stroke->start.y + stroke->end.y) / 2;
            int ddx = stroke->end.x - stroke->start.x;
            int ddy = stroke->end.y - stroke->start.y;
            int radius = (int)(sqrtf((float)(ddx * ddx + ddy * ddy)) / 2.0f);
            gl_draw_circle_filled_to_buffer(pixels, width, height, cx, cy, radius, color);
            break;
        }
    }
}

static void gl_draw_circle_outline(int cx, int cy, int radius, SDL_Color color, int thickness, Uint8* pixels, int width, int height) {
    for (int w = 0; w < thickness; w++) {
        int r = radius - w;
        int x = r, y = 0, err = 0;
        while (x >= y) {
            int points_x[] = {cx + x, cx + y, cx - y, cx - x, cx - x, cx - y, cx + y, cx + x};
            int points_y[] = {cy + y, cy + x, cy + x, cy + y, cy - y, cy - x, cy - x, cy - y};
            for (int p = 0; p < 8; p++) {
                int px = points_x[p], py = points_y[p];
                if (px >= 0 && px < width && py >= 0 && py < height) {
                    int idx = (py * width + px) * 4;
                    pixels[idx + 0] = color.r;
                    pixels[idx + 1] = color.g;
                    pixels[idx + 2] = color.b;
                    pixels[idx + 3] = color.a;
                }
            }
            if (err <= 0) { y++; err += 2 * y + 1; }
            if (err > 0)  { x--; err -= 2 * x + 1; }
        }
    }
}

static void draw_render_preview(DrawingState* ds, int mouse_x, int mouse_y, Uint8* pixels, int width, int height) {
    if (!ds || !pixels) return;

    if (ds->is_drawing) {
        if (ds->current_tool != TOOL_PEN &&
            ds->current_tool != TOOL_ERASER)
        {
            Stroke preview = {0};
            preview.color  = ds->current_color;
            preview.size   = ds->brush_size;
            preview.tool   = ds->current_tool;
            preview.start  = ds->shape_start;
            preview.end.x  = mouse_x;
            preview.end.y  = mouse_y;
            preview.point_count = 0;
            preview.points = NULL;
            
            SDL_Color color = preview.color;
            switch (preview.tool) {
                case TOOL_LINE: {
                    int x1 = preview.start.x, y1 = preview.start.y;
                    int x2 = preview.end.x, y2 = preview.end.y;
                    int dx = abs(x2 - x1), dy = abs(y2 - y1);
                    int sx = x1 < x2 ? 1 : -1;
                    int sy = y1 < y2 ? 1 : -1;
                    int err = dx - dy;
                    while (1) {
                        for (int ty = -preview.size / 2; ty <= preview.size / 2; ty++)
                            for (int tx = -preview.size / 2; tx <= preview.size / 2; tx++)
                                gl_draw_circle_filled_to_buffer(pixels, width, height, x1 + tx, y1 + ty, 1, color);
                        if (x1 == x2 && y1 == y2) break;
                        int e2 = 2 * err;
                        if (e2 > -dy) { err -= dy; x1 += sx; }
                        if (e2 <  dx) { err += dx; y1 += sy; }
                    }
                    break;
                }
                case TOOL_RECT: {
                    SDL_Rect r = {
                        preview.start.x < preview.end.x ? preview.start.x : preview.end.x,
                        preview.start.y < preview.end.y ? preview.start.y : preview.end.y,
                        abs(preview.end.x - preview.start.x),
                        abs(preview.end.y - preview.start.y)
                    };
                    for (int i = 0; i < preview.size; i++) {
                        for (int x = r.x - i; x < r.x - i + r.w + i * 2; x++) {
                            gl_draw_circle_filled_to_buffer(pixels, width, height, x, r.y - i, 1, color);
                            gl_draw_circle_filled_to_buffer(pixels, width, height, x, r.y - i + r.h + i * 2 - 1, 1, color);
                        }
                        for (int y = r.y - i; y < r.y - i + r.h + i * 2; y++) {
                            gl_draw_circle_filled_to_buffer(pixels, width, height, r.x - i, y, 1, color);
                            gl_draw_circle_filled_to_buffer(pixels, width, height, r.x - i + r.w + i * 2 - 1, y, 1, color);
                        }
                    }
                    break;
                }
                case TOOL_FILLED_RECT: {
                    SDL_Rect r = {
                        preview.start.x < preview.end.x ? preview.start.x : preview.end.x,
                        preview.start.y < preview.end.y ? preview.start.y : preview.end.y,
                        abs(preview.end.x - preview.start.x),
                        abs(preview.end.y - preview.start.y)
                    };
                    for (int y = r.y; y < r.y + r.h; y++) {
                        for (int x = r.x; x < r.x + r.w; x++) {
                            gl_draw_circle_filled_to_buffer(pixels, width, height, x, y, 1, color);
                        }
                    }
                    break;
                }
                case TOOL_CIRCLE: {
                    int cx = (preview.start.x + preview.end.x) / 2;
                    int cy = (preview.start.y + preview.end.y) / 2;
                    int ddx = preview.end.x - preview.start.x;
                    int ddy = preview.end.y - preview.start.y;
                    int radius = (int)(sqrtf((float)(ddx * ddx + ddy * ddy)) / 2.0f);
                    gl_draw_circle_outline(cx, cy, radius, color, preview.size, pixels, width, height);
                    break;
                }
                case TOOL_FILLED_CIRCLE: {
                    int cx = (preview.start.x + preview.end.x) / 2;
                    int cy = (preview.start.y + preview.end.y) / 2;
                    int ddx = preview.end.x - preview.start.x;
                    int ddy = preview.end.y - preview.start.y;
                    int radius = (int)(sqrtf((float)(ddx * ddx + ddy * ddy)) / 2.0f);
                    gl_draw_circle_filled_to_buffer(pixels, width, height, cx, cy, radius, color);
                    break;
                }
                default:
                    break;
            }
        }
    }

    SDL_Color cursor_color = ds->current_color;
    if (ds->current_tool == TOOL_ERASER)
        cursor_color = (SDL_Color){255, 255, 255, 255};

    gl_draw_circle_outline(mouse_x, mouse_y, ds->brush_size / 2 + 2,
                           (SDL_Color){0, 0, 0, 180}, 1, pixels, width, height);
    gl_draw_circle_outline(mouse_x, mouse_y, ds->brush_size / 2,
                           cursor_color, 1, pixels, width, height);
    
    for (int i = -4; i <= 4; i++) {
        if (mouse_x + i >= 0 && mouse_x + i < width && mouse_y >= 0 && mouse_y < height) {
            int idx = (mouse_y * width + mouse_x + i) * 4;
            pixels[idx + 0] = cursor_color.r;
            pixels[idx + 1] = cursor_color.g;
            pixels[idx + 2] = cursor_color.b;
            pixels[idx + 3] = cursor_color.a;
        }
        if (mouse_y + i >= 0 && mouse_y + i < height && mouse_x >= 0 && mouse_x < width) {
            int idx = ((mouse_y + i) * width + mouse_x) * 4;
            pixels[idx + 0] = cursor_color.r;
            pixels[idx + 1] = cursor_color.g;
            pixels[idx + 2] = cursor_color.b;
            pixels[idx + 3] = cursor_color.a;
        }
    }
}

static void draw_end_stroke(DrawingState* ds, int x, int y) {
    if (!ds || !ds->is_drawing) return;

    Stroke* stroke = &ds->strokes[ds->stroke_count];

    stroke->start = ds->shape_start;
    stroke->end.x = x;
    stroke->end.y = y;

    ds->stroke_count++;
    ds->is_drawing = 0;
}

static void draw_render_all(GLuint canvas_tex, DrawingState* ds) {
    if (!canvas_tex || !ds) return;

    if (!ds->canvas_buf) return;

    if (ds->needs_full_redraw) {
        memset(ds->canvas_buf, 0, ds->canvas_buf_w * ds->canvas_buf_h * 4);
        
        for (int i = 0; i < ds->stroke_count; i++) {
            draw_render_stroke(&ds->strokes[i], ds);
        }

        ds->last_rendered_stroke_count = ds->stroke_count;
        ds->needs_full_redraw = 0;
        ds->stroke_rendered_point_count = 0;
    } else {
        for (int i = ds->last_rendered_stroke_count; i < ds->stroke_count; i++) {
            draw_render_stroke(&ds->strokes[i], ds);
        }
        ds->last_rendered_stroke_count = ds->stroke_count;
    }

    if (ds->is_drawing && ds->stroke_count < MAX_DRAW_STROKES) {
        Stroke* current = &ds->strokes[ds->stroke_count];
        
        int from = ds->stroke_rendered_point_count;
        if (from > current->point_count) from = 0;
        SDL_Color color = current->color;
        int radius = current->size / 2;
        
        if (current->tool == TOOL_ERASER) {
            color = (SDL_Color){0, 0, 0, 0};
        }
        
        for (int i = from; i < current->point_count; i++) {
            int px = current->points[i].x;
            int py = current->points[i].y;
            gl_draw_circle_filled_to_buffer(ds->canvas_buf, ds->canvas_buf_w, ds->canvas_buf_h, px, py, radius, color);
        }
        ds->stroke_rendered_point_count = current->point_count;
    }
}

static int draw_palette_click(DrawingState* ds, int mouse_x, int mouse_y,
                               int win_w, int win_h)
{
    if (!ds || !ds->show_palette) return 0;
    (void)win_w;

    int swatch_size = 32, padding = 6, cols = 4, rows = 2;
    int palette_x = 20;
    int palette_h = rows * (swatch_size + padding) + padding * 2;
    int palette_y = win_h - palette_h - 90;

    for (int i = 0; i < 7; i++) {
        int col = i % cols, row = i / cols;
        SDL_Rect swatch = {
            palette_x + padding + col * (swatch_size + padding),
            palette_y + padding + row * (swatch_size + padding),
            swatch_size, swatch_size
        };
        if (mouse_x >= swatch.x && mouse_x < swatch.x + swatch.w &&
            mouse_y >= swatch.y && mouse_y < swatch.y + swatch.h) {
            ds->current_color = draw_palette[i];
            return 1;
        }
    }

    SDL_Rect custom_btn = {
        palette_x + padding + 3 * (swatch_size + padding),
        palette_y + padding + 1 * (swatch_size + padding),
        swatch_size, swatch_size
    };
    if (mouse_x >= custom_btn.x && mouse_x < custom_btn.x + custom_btn.w &&
        mouse_y >= custom_btn.y && mouse_y < custom_btn.y + custom_btn.h) {
        unsigned char rgb[3] = {ds->custom_color.r, ds->custom_color.g, ds->custom_color.b};
        const char* hex = tinyfd_colorChooser("Choose Color", NULL, rgb, rgb);
        if (hex) {
            unsigned int r, g, b;
            if (sscanf(hex, "#%02x%02x%02x", &r, &g, &b) == 3) {
                ds->custom_color = (SDL_Color){(Uint8)r, (Uint8)g, (Uint8)b, 255};
                ds->current_color = ds->custom_color;
            }
        }
        return 1;
    }
    return 0;
}

static int export_save_dialog(char* out_path, size_t out_size,
                               char* out_ext, char* default_filename) {
#ifdef _WIN32
    char filebuf[PATH_MAX];
    snprintf(filebuf, sizeof(filebuf), "%s.png", default_filename);
    const char filter[] =
        "PNG (*.png)\0*.png\0"
        "JPEG (*.jpg)\0*.jpg\0"
        "BMP (*.bmp)\0*.bmp\0"
        "TGA (*.tga)\0*.tga\0\0";
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = filebuf;
    ofn.nMaxFile    = sizeof(filebuf);
    ofn.lpstrDefExt = "png";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameA(&ofn)) return 0;
    strncpy(out_path, filebuf, out_size - 1);
    out_path[out_size - 1] = 0;
    switch (ofn.nFilterIndex) {
        case 1: strcpy(out_ext, "png"); break;
        case 2: strcpy(out_ext, "jpg"); break;
        case 3: strcpy(out_ext, "bmp"); break;
        case 4: strcpy(out_ext, "tga"); break;
        default: strcpy(out_ext, "png");
    }
    char* dot = strrchr(out_path, '.');
    if (!dot || _stricmp(dot + 1, out_ext) != 0) {
        if (dot) *dot = '\0';
        strncat(out_path, ".", out_size - strlen(out_path) - 1);
        strncat(out_path, out_ext, out_size - strlen(out_path) - 1);
    }
    return 1;
#else
    char filename[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s.png", default_filename);
    const char* filters[] = {"*.png", "*.jpg", "*.bmp", "*.tga"};
    const char* path = tinyfd_saveFileDialog("Export Drawing", filename, 4,
                                              filters, "PNG, JPG, BMP, TGA");
    if (!path) return 0;
    strncpy(out_path, path, out_size - 1);
    out_path[out_size - 1] = 0;
    const char* dot = strrchr(out_path, '.');
    if (dot) {
        dot++;
        if      (!strcasecmp(dot, "png"))  strcpy(out_ext, "png");
        else if (!strcasecmp(dot, "jpg") || !strcasecmp(dot, "jpeg")) strcpy(out_ext, "jpg");
        else if (!strcasecmp(dot, "bmp"))  strcpy(out_ext, "bmp");
        else if (!strcasecmp(dot, "tga"))  strcpy(out_ext, "tga");
        else                               strcpy(out_ext, "png");
    } else {
        strcpy(out_ext, "png");
        strncat(out_path, ".png", out_size - strlen(out_path) - 1);
    }
    return 1;
#endif
}

static void draw_export(GLuint         canvas_tex,
                        int            win_w,
                        int            win_h,
                        int            include_video,
                        VideoRenderer* vr)
{
    if (!canvas_tex) return;

    char path[1024], ext[8];
    if (!export_save_dialog(path, sizeof(path), ext, "drawing")) return;

    int export_w = win_w;
    int export_h = win_h;
    
    if (include_video && vr) {
        export_w = vr->width;
        export_h = vr->height;
    }

    GLuint framebuffer = 0;
    GLuint render_tex = 0;
    
    glGenFramebuffers(1, &framebuffer);
    glGenTextures(1, &render_tex);
    
    glBindTexture(GL_TEXTURE_2D, render_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, export_w, export_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, render_tex, 0);
    
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    
    glViewport(0, 0, export_w, export_h);
    
    if (include_video && vr) {
        YUVTextures yuv_tex = vr_get_texture(vr);
        if (yuv_tex.y) {
            gl_render_yuv_texture(yuv_tex, 0, 0, export_w, export_h, export_w, export_h);
            double video_time = vr_get_video_time(vr);
            if (vr_render_subtitles(vr, video_time)) {
                GLuint sub = vr_get_subtitle_texture(vr);
                if (sub) gl_render_texture(sub, 0, 0, export_w, export_h, export_w, export_h);
            }
            if (vr_get_overlay_shader_apply_to_subs(vr)) {
                vr_capture_framebuffer_for_overlay(vr, 0, 0, export_w, export_h);
                vr_render_overlay_shader(vr, 0, 0, export_w, export_h, export_w, export_h);
            }
        }
    }
    
    if (canvas_tex) {
        gl_render_texture(canvas_tex, 0, 0, export_w, export_h, export_w, export_h);
    }
    
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    
    Uint8* pixels = (Uint8*)malloc(export_w * export_h * 4);
    if (pixels) {
        glBindTexture(GL_TEXTURE_2D, render_tex);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        
        Uint8* flipped = (Uint8*)malloc(export_w * export_h * 4);
        if (flipped) {
            int row_bytes = export_w * 4;
            for (int y = 0; y < export_h; y++) {
                memcpy(flipped + y * row_bytes, pixels + (export_h - 1 - y) * row_bytes, row_bytes);
            }

            if (strcmp(ext, "png") == 0)
                stbi_write_png(path, export_w, export_h, 4, flipped, export_w * 4);
            else if (strcmp(ext, "jpg") == 0)
                stbi_write_jpg(path, export_w, export_h, 4, flipped, 90);
            else if (strcmp(ext, "bmp") == 0) {
                SDL_Surface* surf = SDL_CreateRGBSurfaceFrom(flipped, export_w, export_h, 32, export_w * 4,
                                                              0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000);
                if (surf) {
                    SDL_SaveBMP(surf, path);
                    SDL_FreeSurface(surf);
                }
            } else if (strcmp(ext, "tga") == 0)
                stbi_write_tga(path, export_w, export_h, 4, flipped);

            free(flipped);
        }
        free(pixels);
    }
    
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &render_tex);

    {
        char exe_dir[512];
        get_exe_dir(exe_dir, sizeof(exe_dir));
        if (exe_dir[0]) {
#ifdef _WIN32
            SetCurrentDirectoryA(exe_dir);
#else
            chdir(exe_dir);
#endif
        }
    }
}
