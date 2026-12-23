/* M5GFX-compatible canvas backed by our own RGB565 framebuffer.
 *
 * The upstream renderers draw in a 240x135 virtual space. This canvas maps that
 * space onto the board's 480x480 panel with an integer scale and a centring
 * offset, so shapes are rasterised at device resolution instead of being
 * pixel-doubled after the fact.
 *
 * It also supports an optional white halo for near-black strokes, used to keep
 * the creature readable on a black background.
 */
#pragma once

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>

#include "arduino_shim.h"

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif
#include "canvas_font.h"
#include "canvas_cjk_font.h"

#define TFT_BLACK 0x0000
#define TFT_NAVY 0x000F
#define TFT_DARKGREEN 0x03E0
#define TFT_DARKCYAN 0x03EF
#define TFT_MAROON 0x7800
#define TFT_PURPLE 0x780F
#define TFT_OLIVE 0x7BE0
#define TFT_LIGHTGREY 0xC618
#define TFT_DARKGREY 0x7BEF
#define TFT_BLUE 0x001F
#define TFT_GREEN 0x07E0
#define TFT_CYAN 0x07FF
#define TFT_RED 0xF800
#define TFT_MAGENTA 0xF81F
#define TFT_YELLOW 0xFFE0
#define TFT_WHITE 0xFFFF
#define TFT_ORANGE 0xFDA0

/* The LCD controller takes big-endian RGB565 while RAM holds little-endian
 * halfwords, so device builds store the byte-swapped value directly. */
static inline uint16_t dev_color(uint16_t c)
{
#if defined(ESP_PLATFORM)
    return (uint16_t)((c >> 8) | (c << 8));
#else
    return c;
#endif
}

namespace fonts {
struct FontStub {
    int dummy;
};
static FontStub efontCN_12;
static FontStub Font0;
}  // namespace fonts

class M5Canvas {
public:
    M5Canvas() {}
    ~M5Canvas() { release(); }

    void createSprite(int w, int h)
    {
        release();
        w_ = w;
        h_ = h;
#if defined(ESP_PLATFORM)
        /* The 480x480 canvas is 460 KB: internal RAM cannot hold it. */
        buf_ = (uint16_t *)heap_caps_malloc((size_t)w * h * sizeof(uint16_t),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf_) {
            buf_ = (uint16_t *)heap_caps_malloc((size_t)w * h * sizeof(uint16_t),
                                                MALLOC_CAP_8BIT);
        }
#else
        buf_ = new (std::nothrow) uint16_t[(size_t)w * h];
#endif
        if (buf_) {
            memset(buf_, 0, (size_t)w * h * sizeof(uint16_t));
        }
    }

    uint16_t *getBuffer() { return buf_; }
    int width() const { return w_; }
    int height() const { return h_; }

    /* Virtual (upstream 240x135) -> device coordinates. */
    void setTransform(float scale, int off_x, int off_y)
    {
        scale_ = scale;
        off_x_ = off_x;
        off_y_ = off_y;
    }

    /* Scales subsequent drawing about a point; used to enlarge small props. */
    void pushScale(float cx, float cy, float factor)
    {
        saved_scale_ = scale_;
        saved_off_x_ = off_x_;
        saved_off_y_ = off_y_;
        const float ns = scale_ * factor;
        off_x_ = (int)(cx * scale_ + off_x_ - cx * ns);
        off_y_ = (int)(cy * scale_ + off_y_ - cy * ns);
        scale_ = ns;
    }

    void popScale()
    {
        scale_ = saved_scale_;
        off_x_ = saved_off_x_;
        off_y_ = saved_off_y_;
    }

    /* Union outline: record the shapes drawn between begin/end, then stroke the
     * combined silhouette once so separate parts read as one connected body. */
    void beginShapeOutline()
    {
        if (!mask_) {
            mask_ = new (std::nothrow) uint8_t[(size_t)(w_ * h_) / 8 + 1];
        }
        if (!mask_) {
            return;
        }
        memset(mask_, 0, (size_t)(w_ * h_) / 8 + 1);
        mask_active_ = true;
    }

    /* Pauses mask recording so a part can be drawn without joining the outline. */
    void setMaskRecording(bool on) { mask_paused_ = !on; }

    void endShapeOutline(uint16_t color)
    {
        if (!mask_active_) {
            return;
        }
        mask_active_ = false;
        if (!mask_) {
            return;
        }
        /* Flatten the interior so per-part outlines become one silhouette; both
         * the flattening and the stroke skip pixels inside the body so the rope
         * joins the body instead of being outlined over it. */
        for (int y = 0; y < h_; y++) {
            for (int x = 0; x < w_; x++) {
                if (mask_at(x, y) && !in_body_mask(x, y)) {
                    buf_[(size_t)y * w_ + x] = 0x0000;
                }
            }
        }
        for (int y = 0; y < h_; y++) {
            for (int x = 0; x < w_; x++) {
                if (!mask_at(x, y) || in_body_mask(x, y)) {
                    continue;
                }
                const bool edge = !mask_at(x - 1, y) || !mask_at(x + 1, y) ||
                                  !mask_at(x, y - 1) || !mask_at(x, y + 1);
                if (edge) {
                    buf_[(size_t)y * w_ + x] = dev_color(color);
                }
            }
        }
    }

    /* White halo behind near-black strokes (keeps them visible on black). */
    /* Outline pixels landing inside this mask are suppressed, so strokes that
     * run under the body are not outlined until they leave it. */
    void setOutlineClip(const bool *mask, int gw, int gh, int scale, uint16_t outline_color)
    {
        clip_mask_ = mask;
        clip_gw_ = gw;
        clip_gh_ = gh;
        clip_scale_ = scale > 0 ? scale : 1;
        clip_color_ = outline_color;
    }

    void setAutoOutline(bool enabled, int width = 1)
    {
        outline_ = enabled;
        outline_width_ = width < 1 ? 1 : width;
    }

    /* Fill the whole device buffer: the virtual-rect version left trails. */
    void fillScreen(uint16_t c) { rect(0, 0, w_, h_, c); }
    void fillSprite(uint16_t c) { fillScreen(c); }

    void drawPixel(int x, int y, uint16_t c)
    {
        const int dx = map_x(x);
        const int dy = map_y(y);
        if (wantsOutline(c)) {
            for (int oy = -outline_width_; oy <= outline_width_; oy++) {
                for (int ox = -outline_width_; ox <= outline_width_; ox++) {
                    put(dx + ox, dy + oy, 0xFFFF);
                }
            }
        }
        put(dx, dy, ink(c));
    }

    uint16_t readPixel(int x, int y) const
    {
        const int dx = map_x(x);
        const int dy = map_y(y);
        if (dx >= 0 && dx < w_ && dy >= 0 && dy < h_ && buf_) {
            return dev_color(buf_[(size_t)dy * w_ + dx]);
        }
        return 0;
    }

    void drawFastHLine(int x, int y, int len, uint16_t c)
    {
        if (len <= 0) {
            return;
        }
        const int dx = map_x(x);
        const int dy = map_y(y);
        const int dlen = scaled(len);
        if (wantsOutline(c)) {
            for (int o = -outline_width_; o <= outline_width_; o++) {
                hline(dx, dy + o, dlen, 0xFFFF);
            }
        }
        hline(dx, dy, dlen, ink(c));
    }

    void drawFastVLine(int x, int y, int len, uint16_t c)
    {
        if (len <= 0) {
            return;
        }
        const int dx = map_x(x);
        const int dy = map_y(y);
        const int dlen = scaled(len);
        if (wantsOutline(c)) {
            for (int o = -outline_width_; o <= outline_width_; o++) {
                vline(dx + o, dy, dlen, 0xFFFF);
            }
        }
        vline(dx, dy, dlen, ink(c));
    }

    void drawLine(int x0, int y0, int x1, int y1, uint16_t c)
    {
        if (wantsOutline(c)) {
            for (int oy = -outline_width_; oy <= outline_width_; oy++) {
                for (int ox = -outline_width_; ox <= outline_width_; ox++) {
                    line(map_x(x0) + ox, map_y(y0) + oy, map_x(x1) + ox, map_y(y1) + oy,
                         0xFFFF);
                }
            }
        }
        line(map_x(x0), map_y(y0), map_x(x1), map_y(y1), ink(c));
    }

    void fillRect(int x, int y, int w, int h, uint16_t c)
    {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int dx = map_x(x);
        const int dy = map_y(y);
        const int dw = scaled(w);
        const int dh = scaled(h);
        if (wantsOutline(c)) {
            for (int oy = -outline_width_; oy <= outline_width_; oy++) {
                for (int ox = -outline_width_; ox <= outline_width_; ox++) {
                    rect(dx + ox, dy + oy, dw, dh, 0xFFFF);
                }
            }
        }
        rect(dx, dy, dw, dh, ink(c));
    }

    void drawRect(int x, int y, int w, int h, uint16_t c)
    {
        if (w <= 0 || h <= 0) {
            return;
        }
        drawFastHLine(x, y, w, c);
        drawFastHLine(x, y + h - 1, w, c);
        drawFastVLine(x, y, h, c);
        drawFastVLine(x + w - 1, y, h, c);
    }


    void fillCircle(int cx, int cy, int r, uint16_t c)
    {
        const int dx = map_x(cx);
        const int dy = map_y(cy);
        int dr = scaled(r);
        if (dr < 1) {
            dr = 1;
        }
        if (wantsOutline(c)) {
            disc(dx, dy, dr + outline_width_, 0xFFFF);
        }
        disc(dx, dy, dr, ink(c));
    }

    void drawCircle(int cx, int cy, int r, uint16_t c)
    {
        const int dx = map_x(cx);
        const int dy = map_y(cy);
        int dr = scaled(r);
        if (dr < 1) {
            dr = 1;
        }
        if (wantsOutline(c)) {
            circle(dx, dy, dr + outline_width_, 0xFFFF);
        }
        circle(dx, dy, dr, ink(c));
    }

    void fillEllipse(int cx, int cy, int rx, int ry, uint16_t c)
    {
        if (rx <= 0 || ry <= 0) {
            return;
        }
        const int dx = map_x(cx);
        const int dy = map_y(cy);
        int drx = scaled(rx);
        int dry = scaled(ry);
        if (drx < 1) {
            drx = 1;
        }
        if (dry < 1) {
            dry = 1;
        }
        if (wantsOutline(c)) {
            ellipse(dx, dy, drx + outline_width_, dry + outline_width_, 0xFFFF);
        }
        ellipse(dx, dy, drx, dry, ink(c));
    }


    /* RGB888 -> RGB565, matching M5GFX's M5Canvas::color565(). */
    uint16_t color565(int r, int g, int b) const
    {
        return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    }

    /* Filled triangle (used by the glass-breach / crack overlays).  Scanline
     * fill in logical coordinates; rect() applies the canvas transform. */
    void fillTriangle(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c)
    {
        int ax = x0, ay = y0, bx = x1, by = y1, cx = x2, cy = y2;
        if (ay > by) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
        if (by > cy) { int t = bx; bx = cx; cx = t; t = by; by = cy; cy = t; }
        if (ay > by) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
        if (cy == ay) return;
        for (int y = ay; y <= cy; ++y) {
            /* Long edge a->c and the two short edges a->b / b->c give the two
             * x ends of this scanline. */
            float t1 = (float)(y - ay) / (float)(cy - ay);
            float xa = (float)ax + ((float)cx - (float)ax) * t1;
            float xb;
            if (y < by) {
                float t2 = (float)(y - ay) / (float)(by - ay);
                xb = (float)ax + ((float)bx - (float)ax) * t2;
            } else {
                float t2 = (float)(y - by) / (float)(cy - by);
                xb = (float)bx + ((float)cx - (float)bx) * t2;
            }
            int xl = (int)floorf(xa < xb ? xa : xb);
            int xr = (int)ceilf(xa > xb ? xa : xb);
            if (xr >= xl) rect(map_x(xl), map_y(y), scaled(xr - xl + 1), 1, ink(c));
        }
    }

    /* Text: 5x7 pixel font, digits and uppercase (HUD labels). */
    void setTextColor(uint16_t fg, uint16_t = 0) { text_color_ = fg; }
    void setTextSize(int s) { text_scale_ = s < 1 ? 1 : s; }
    void setFont(const fonts::FontStub *) {}
    void setTextWrap(bool) {}
    void setCursor(int x, int y)
    {
        cursor_x_ = x;
        cursor_y_ = y;
    }
    void print(const char *text)
    {
        if (text) {
            drawString(text, cursor_x_, cursor_y_);
        }
    }
    int printf(const char *fmt, ...)
    {
        char buf[192];
        va_list ap;
        va_start(ap, fmt);
        const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        if (n > 0) {
            print(buf);
        }
        return n;
    }
    void println(const char *text = "")
    {
        print(text);
        cursor_y_ += 8 * text_scale_;
    }
    void drawString(const char *text, int x, int y)
    {
        if (!text) {
            return;
        }
        const int scale = text_scale_ * (scale_ >= 2.0f ? 2 : 1);
        const unsigned char *p = (const unsigned char *)text;
        while (*p) {
            if (*p < 0x80) {
                uint8_t rows[7];
                canvas_font_glyph((char)*p, rows);
                const int bx = map_x(x);
                const int by = map_y(y);
                for (int row = 0; row < 7; row++) {
                    for (int col = 0; col < 5; col++) {
                        if (rows[row] & (1 << (4 - col))) {
                            for (int sy = 0; sy < scale; sy++) {
                                for (int sx = 0; sx < scale; sx++) {
                                    put(bx + (col * scale) + sx, by + (row * scale) + sy,
                                        text_color_);
                                }
                            }
                        }
                    }
                }
                x += 6 * text_scale_;
                ++p;
                continue;
            }
            /* UTF-8: the mind-echo notes are Chinese, so decode the sequence and
             * blit a 12x12 glyph from the generated table. Unknown characters
             * (anything the table does not cover) advance as a blank cell. */
            uint32_t cp = 0;
            int len = 1;
            if ((*p & 0xE0) == 0xC0) {
                cp = *p & 0x1F;
                len = 2;
            } else if ((*p & 0xF0) == 0xE0) {
                cp = *p & 0x0F;
                len = 3;
            } else if ((*p & 0xF8) == 0xF0) {
                cp = *p & 0x07;
                len = 4;
            } else {
                ++p;
                continue;
            }
            for (int k = 1; k < len && p[k]; ++k) {
                cp = (cp << 6) | (p[k] & 0x3F);
            }
            drawCjkGlyph(cp, map_x(x), map_y(y), scale);
            x += k_canvas_cjk_cell_px * text_scale_;
            p += len;
        }
    }

private:
    bool wantsOutline(uint16_t) const { return false; }

    /* 12x12 bitmap from the generated table; unknown code points stay blank.
     * The table is packed (20 bytes per entry), so it is walked as bytes to keep
     * every access aligned. */
    void drawCjkGlyph(uint32_t cp, int bx, int by, int scale)
    {
        const uint8_t *base = (const uint8_t *)k_canvas_cjk_glyphs;
        const int stride = (int)sizeof(canvas_cjk_glyph_t);
        int lo = 0;
        int hi = k_canvas_cjk_glyph_count - 1;
        int found = -1;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            const uint8_t *entry = base + mid * stride;
            const uint16_t value = (uint16_t)(entry[0] | (entry[1] << 8));
            if (value == cp) {
                found = mid;
                break;
            }
            if (value < cp) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        if (found < 0) {
            return;
        }
        const uint8_t *bits = base + found * stride + 2;
        for (int row = 0; row < 12; row++) {
            for (int col = 0; col < 12; col++) {
                const int index = row * 12 + col;
                if ((bits[index >> 3] & (0x80 >> (index & 7))) == 0) {
                    continue;
                }
                for (int sy = 0; sy < scale; sy++) {
                    for (int sx = 0; sx < scale; sx++) {
                        put(bx + col * scale + sx, by + row * scale + sy, text_color_);
                    }
                }
            }
        }
    }

    /* Near-black ink is rendered white while outline mode is on, which reads as
     * an outline on a black panel without fattening thin strokes. */
    uint16_t ink(uint16_t c) const
    {
        return (outline_ && (c == 0x0000 || c == 0x0841)) ? 0xFFFF : c;
    }

    int map_x(int x) const { return (int)(x * scale_) + off_x_; }
    int map_y(int y) const { return (int)(y * scale_) + off_y_; }
    int scaled(int v) const { return (int)(v * scale_); }

    bool in_body_mask(int x, int y) const
    {
        if (!clip_mask_) {
            return false;
        }
        const int gx = x / clip_scale_;
        const int gy = y / clip_scale_;
        if (gx < 0 || gy < 0 || gx >= clip_gw_ || gy >= clip_gh_) {
            return false;
        }
        return clip_mask_[gy * clip_gw_ + gx];
    }

    bool clipped_outline(int x, int y, uint16_t c) const
    {
        if (!clip_mask_ || c != clip_color_) {
            return false;
        }
        const int gx = x / clip_scale_;
        const int gy = y / clip_scale_;
        if (gx < 0 || gy < 0 || gx >= clip_gw_ || gy >= clip_gh_) {
            return false;
        }
        return clip_mask_[gy * clip_gw_ + gx];
    }

    bool mask_at(int x, int y) const
    {
        if (!mask_ || x < 0 || y < 0 || x >= w_ || y >= h_) {
            return false;
        }
        const size_t idx = (size_t)y * w_ + x;
        return (mask_[idx >> 3] >> (idx & 7)) & 1;
    }

    void mask_set(int x, int y)
    {
        if (!mask_ || x < 0 || y < 0 || x >= w_ || y >= h_) {
            return;
        }
        const size_t idx = (size_t)y * w_ + x;
        mask_[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    }

    void put(int x, int y, uint16_t c)
    {
        if (x < 0 || x >= w_ || y < 0 || y >= h_ || !buf_) {
            return;
        }
        if (mask_active_ && !mask_paused_) {
            mask_set(x, y);
        }
        if (clipped_outline(x, y, c)) {
            return;
        }
        buf_[(size_t)y * w_ + x] = dev_color(c);
    }

    void hline(int x, int y, int len, uint16_t c)
    {
        if (y < 0 || y >= h_) {
            return;
        }
        const int x0 = x < 0 ? 0 : x;
        const int x1 = (x + len) > w_ ? w_ : (x + len);
        for (int i = x0; i < x1; i++) {
            buf_[(size_t)y * w_ + i] = dev_color(c);
        }
    }

    void vline(int x, int y, int len, uint16_t c)
    {
        if (x < 0 || x >= w_) {
            return;
        }
        const int y0 = y < 0 ? 0 : y;
        const int y1 = (y + len) > h_ ? h_ : (y + len);
        for (int j = y0; j < y1; j++) {
            buf_[(size_t)j * w_ + x] = dev_color(c);
        }
    }

    void rect(int x, int y, int w, int h, uint16_t c)
    {
        /* Fast path for the common case: identity transform, no mask recording
         * and no outline bookkeeping. The per-pixel path costs ~25 ns/pixel,
         * which is 5.9 ms for the full-screen clear at 480x480; this loop is a
         * plain row store. */
        if (scale_ == 1.0f && off_x_ == 0 && off_y_ == 0 && !mask_active_ && !outline_ &&
            buf_ != nullptr) {
            const int x0 = x < 0 ? 0 : x;
            const int y0 = y < 0 ? 0 : y;
            const int x1 = (x + w) > w_ ? w_ : (x + w);
            const int y1 = (y + h) > h_ ? h_ : (y + h);
            if (x1 <= x0 || y1 <= y0) {
                return;
            }
            const uint16_t value = dev_color(c);
            const uint32_t pair = ((uint32_t)value << 16) | value;
            for (int j = y0; j < y1; j++) {
                uint16_t *row = buf_ + (size_t)j * w_;
                int i = x0;
                /* Two pixels per store: the canvas lives in PSRAM, so the fill is
                 * limited by write bandwidth rather than by loop overhead. */
                if ((i & 1) != 0) {
                    row[i++] = value;
                }
                for (; i + 1 < x1; i += 2) {
                    /* Two pixels per store. The buffer is uint16_t, so writing
                     * through a uint32_t pointer would break strict aliasing and
                     * require 4-byte alignment; memcpy states the intent and the
                     * compiler still emits the single wide store. */
                    memcpy(row + i, &pair, sizeof(pair));
                }
                if (i < x1) {
                    row[i] = value;
                }
            }
            return;
        }
        for (int j = 0; j < h; j++) {
            hline(x, y + j, w, c);
        }
    }

    void disc(int cx, int cy, int r, uint16_t c)
    {
        for (int dy = -r; dy <= r; dy++) {
            const float t = (float)(r * r - dy * dy);
            if (t <= 0.0f) {
                continue;
            }
            const int span = (int)sqrtf(t);
            hline(cx - span, cy + dy, span * 2 + 1, c);
        }
    }

    void circle(int cx, int cy, int r, uint16_t c)
    {
        int x = r;
        int y = 0;
        int err = 1 - r;
        while (x >= y) {
            put(cx + x, cy + y, c);
            put(cx + y, cy + x, c);
            put(cx - y, cy + x, c);
            put(cx - x, cy + y, c);
            put(cx - x, cy - y, c);
            put(cx - y, cy - x, c);
            put(cx + y, cy - x, c);
            put(cx + x, cy - y, c);
            y++;
            if (err < 0) {
                err += 2 * y + 1;
            } else {
                x--;
                err += 2 * (y - x) + 1;
            }
        }
    }

    void ellipse(int cx, int cy, int rx, int ry, uint16_t c)
    {
        for (int dy = -ry; dy <= ry; dy++) {
            const float t = 1.0f - (float)(dy * dy) / (float)(ry * ry);
            if (t <= 0.0f) {
                continue;
            }
            const int span = (int)(rx * sqrtf(t));
            hline(cx - span, cy + dy, span * 2 + 1, c);
        }
    }

    void line(int x0, int y0, int x1, int y1, uint16_t c)
    {
        int dx = abs(x1 - x0);
        int dy = -abs(y1 - y0);
        const int sx = x0 < x1 ? 1 : -1;
        const int sy = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        while (true) {
            put(x0, y0, c);
            if (x0 == x1 && y0 == y1) {
                break;
            }
            const int e2 = 2 * err;
            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }

    void release()
    {
        delete[] buf_;
        buf_ = nullptr;
        w_ = h_ = 0;
    }

    float scale_ = 1.0f;
    int off_x_ = 0;
    int off_y_ = 0;
    int vw_ = 240;
    int vh_ = 135;
    int vmin_x_ = 0;
    int vmin_y_ = 0;
    uint8_t *mask_ = nullptr;
    bool mask_active_ = false;
    bool mask_paused_ = false;
    float saved_scale_ = 1.0f;
    int saved_off_x_ = 0;
    int saved_off_y_ = 0;
    const bool *clip_mask_ = nullptr;
    int clip_gw_ = 0;
    int clip_gh_ = 0;
    int clip_scale_ = 1;
    uint16_t clip_color_ = 0;
    bool outline_ = false;
    int outline_width_ = 1;
    uint16_t text_color_ = 0xFFFF;
    int text_scale_ = 1;
    int cursor_x_ = 0;
    int cursor_y_ = 0;
    uint16_t *buf_ = nullptr;
    int w_ = 0;
    int h_ = 0;
};
