#include "media/snip.h"

#include <math.h>
#include <string.h>

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

bool ph_snip_begin(ph_snip *s, int frame_w, int frame_h, ph_rect source)
{
    memset(s, 0, sizeof *s);
    if (frame_w < 2 || frame_h < 2 || source.w < 2 || source.h < 2 || source.x < 0 ||
        source.y < 0 || source.x + source.w > frame_w || source.y + source.h > frame_h)
        return false;
    s->frame_w = frame_w;
    s->frame_h = frame_h;
    s->source = source;
    s->serial = 1;
    return true;
}

bool ph_snip_has_selection(const ph_snip *s)
{
    return s->selection.w > 0 && s->selection.h > 0;
}

bool ph_snip_frame_point(const ph_snip *s, ph_rect view, double x, double y, int *fx, int *fy)
{
    if (view.w <= 0 || view.h <= 0 || s->source.w <= 0)
        return false;
    double u = (x - view.x) / view.w, v = (y - view.y) / view.h;
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    *fx = s->source.x + (int)lround(u * s->source.w);
    *fy = s->source.y + (int)lround(v * s->source.h);
    return true;
}

ph_rect ph_snip_view_rect(const ph_snip *s, ph_rect view, ph_rect r)
{
    if (s->source.w <= 0 || s->source.h <= 0)
        return (ph_rect){0, 0, 0, 0};
    double sx = (double)view.w / s->source.w, sy = (double)view.h / s->source.h;
    int x0 = view.x + (int)lround((r.x - s->source.x) * sx);
    int y0 = view.y + (int)lround((r.y - s->source.y) * sy);
    int x1 = view.x + (int)lround((r.x + r.w - s->source.x) * sx);
    int y1 = view.y + (int)lround((r.y + r.h - s->source.y) * sy);
    return (ph_rect){x0, y0, x1 - x0, y1 - y0};
}

static void set_between(ph_snip *s, int ax, int ay, int bx, int by)
{
    int left = clampi(ax < bx ? ax : bx, s->source.x, s->source.x + s->source.w);
    int right = clampi(ax < bx ? bx : ax, s->source.x, s->source.x + s->source.w);
    int top = clampi(ay < by ? ay : by, s->source.y, s->source.y + s->source.h);
    int bottom = clampi(ay < by ? by : ay, s->source.y, s->source.y + s->source.h);
    ph_rect next = {left, top, right - left, bottom - top};
    if (memcmp(&next, &s->selection, sizeof next)) {
        s->selection = next;
        s->serial++;
    }
}

void ph_snip_press(ph_snip *s, int fx, int fy)
{
    s->dragging = true;
    s->anchor_x = fx;
    s->anchor_y = fy;
    set_between(s, fx, fy, fx, fy);
}

void ph_snip_drag(ph_snip *s, int fx, int fy)
{
    if (s->dragging)
        set_between(s, s->anchor_x, s->anchor_y, fx, fy);
}

void ph_snip_release(ph_snip *s, int fx, int fy)
{
    if (!s->dragging)
        return;
    ph_snip_drag(s, fx, fy);
    s->dragging = false;
    if (s->selection.w < PH_SNIP_MIN || s->selection.h < PH_SNIP_MIN)
        ph_snip_clear(s);
}

void ph_snip_clear(ph_snip *s)
{
    if (s->selection.w || s->selection.h) {
        s->selection = (ph_rect){0, 0, 0, 0};
        s->serial++;
    }
    s->dragging = false;
}

void ph_snip_select_all(ph_snip *s)
{
    s->dragging = false;
    set_between(s, s->source.x, s->source.y, s->source.x + s->source.w, s->source.y + s->source.h);
}

void ph_snip_nudge(ph_snip *s, int dx, int dy, bool resize)
{
    if (s->dragging)
        return;
    if (!ph_snip_has_selection(s)) {
        /* Start in the middle: half the width, a quarter of the height. */
        int w = s->source.w / 2, h = s->source.h / 4;
        int x = s->source.x + (s->source.w - w) / 2, y = s->source.y + (s->source.h - h) / 2;
        set_between(s, x, y, x + w, y + h);
        return;
    }
    ph_rect r = s->selection;
    int min_x = s->source.x, min_y = s->source.y;
    int max_x = s->source.x + s->source.w, max_y = s->source.y + s->source.h;
    if (resize) {
        int right = clampi(r.x + r.w + dx, r.x + PH_SNIP_MIN, max_x);
        int bottom = clampi(r.y + r.h + dy, r.y + PH_SNIP_MIN, max_y);
        set_between(s, r.x, r.y, right, bottom);
    } else {
        int x = clampi(r.x + dx, min_x, max_x - r.w), y = clampi(r.y + dy, min_y, max_y - r.h);
        set_between(s, x, y, x + r.w, y + r.h);
    }
}

bool ph_snip_crop(const ph_snip *s, ph_rect *out)
{
    if (!ph_snip_has_selection(s))
        return false;
    /* Round outward to even pixels, then keep inside the source and the frame. */
    int x0 = s->selection.x & ~1, y0 = s->selection.y & ~1;
    int x1 = (s->selection.x + s->selection.w + 1) & ~1;
    int y1 = (s->selection.y + s->selection.h + 1) & ~1;
    int lo_x = (s->source.x + 1) & ~1, lo_y = (s->source.y + 1) & ~1;
    int hi_x = (s->source.x + s->source.w) & ~1, hi_y = (s->source.y + s->source.h) & ~1;
    hi_x = hi_x > (s->frame_w & ~1) ? (s->frame_w & ~1) : hi_x;
    hi_y = hi_y > (s->frame_h & ~1) ? (s->frame_h & ~1) : hi_y;
    x0 = clampi(x0, lo_x, hi_x);
    y0 = clampi(y0, lo_y, hi_y);
    x1 = clampi(x1, lo_x, hi_x);
    y1 = clampi(y1, lo_y, hi_y);
    if (x1 - x0 < 2 || y1 - y0 < 2)
        return false;
    *out = (ph_rect){x0, y0, x1 - x0, y1 - y0};
    return true;
}
