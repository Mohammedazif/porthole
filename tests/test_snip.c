#include "media/snip.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

static ph_rect crop_of(const ph_snip *s)
{
    ph_rect r = {0};
    assert(ph_snip_crop(s, &r));
    assert(r.x % 2 == 0 && r.y % 2 == 0 && r.w % 2 == 0 && r.h % 2 == 0);
    assert(r.x >= s->source.x && r.y >= s->source.y);
    assert(r.x + r.w <= s->source.x + s->source.w && r.y + r.h <= s->source.y + s->source.h);
    assert(r.x + r.w <= s->frame_w && r.y + r.h <= s->frame_h);
    return r;
}

/* Portrait phone screen in a landscape AirPlay frame (letterboxed), shown in a
 * window rectangle half its size: window points map back to frame pixels. */
static void test_letterbox(void)
{
    ph_snip s;
    ph_rect source = {656, 0, 608, 1080}; /* 1920x1080 frame, phone in the middle */
    assert(ph_snip_begin(&s, 1920, 1080, source));
    ph_rect view = {10, 32, 304, 540};
    int fx, fy;
    assert(ph_snip_frame_point(&s, view, 10, 32, &fx, &fy) && fx == 656 && fy == 0);
    assert(ph_snip_frame_point(&s, view, 10 + 304, 32 + 540, &fx, &fy) && fx == 1264 && fy == 1080);
    assert(ph_snip_frame_point(&s, view, 10 + 152, 32 + 270, &fx, &fy) && fx == 960 && fy == 540);
    /* Outside the picture clamps to its edge, never into the letterbox. */
    assert(ph_snip_frame_point(&s, view, 0, 0, &fx, &fy) && fx == 656 && fy == 0);
    ph_snip_press(&s, 700, 100);
    ph_snip_drag(&s, 900, 300);
    ph_snip_release(&s, 900, 300);
    assert(s.selection.x == 700 && s.selection.y == 100 && s.selection.w == 200 && s.selection.h == 200);
    ph_rect shown = ph_snip_view_rect(&s, view, s.selection);
    assert(shown.x == 10 + 22 && shown.y == 32 + 50 && shown.w == 100 && shown.h == 100);
    /* The same selection, after the window doubled in size (or on a 200% display). */
    ph_rect bigger = {20, 64, 608, 1080};
    shown = ph_snip_view_rect(&s, bigger, s.selection);
    assert(shown.x == 20 + 44 && shown.y == 64 + 100 && shown.w == 200 && shown.h == 200);
    ph_rect c = crop_of(&s);
    assert(c.x == 700 && c.y == 100 && c.w == 200 && c.h == 200);
    puts("snip letterbox: window points to frame pixels, resize and scale passed");
}

/* A broadcast frame with an odd crop: the selection stays inside the screen and
 * comes out even-aligned for the YUV encoder. */
static void test_crop_and_landscape(void)
{
    ph_snip s;
    ph_rect source = {3, 5, 2337, 1077}; /* landscape, odd edges */
    assert(ph_snip_begin(&s, 2340, 1082, source));
    ph_snip_press(&s, 2400, 2000); /* past the edge: clamped */
    ph_snip_drag(&s, 1, 1);
    ph_snip_release(&s, 1, 1);
    assert(s.selection.x == 3 && s.selection.y == 5 && s.selection.w == 2337 && s.selection.h == 1077);
    ph_rect c = crop_of(&s);
    assert(c.x == 4 && c.y == 6 && c.w == 2336 && c.h == 1076);
    /* Dragged up and to the left works the same as down and to the right. */
    ph_snip_press(&s, 501, 401);
    ph_snip_release(&s, 101, 201);
    assert(s.selection.x == 101 && s.selection.y == 201 && s.selection.w == 400 && s.selection.h == 200);
    c = crop_of(&s);
    assert(c.x == 100 && c.y == 200 && c.w == 402 && c.h == 202);
    puts("snip crop: clamped to the screen, even-aligned, any drag direction passed");
}

static void test_click_and_keyboard(void)
{
    ph_snip s;
    assert(!ph_snip_begin(&s, 100, 100, (ph_rect){0, 0, 200, 100}));
    assert(ph_snip_begin(&s, 1080, 2340, (ph_rect){0, 0, 1080, 2340}));
    unsigned serial = s.serial;
    /* A click is not a selection. */
    ph_snip_press(&s, 500, 500);
    ph_snip_release(&s, 502, 503);
    assert(!ph_snip_has_selection(&s));
    ph_rect r;
    assert(!ph_snip_crop(&s, &r));
    /* The first arrow key starts a selection in the middle. */
    ph_snip_nudge(&s, PH_SNIP_STEP, 0, false);
    assert(ph_snip_has_selection(&s) && s.serial != serial);
    assert(s.selection.x == 270 && s.selection.w == 540 && s.selection.h == 585);
    ph_rect before = s.selection;
    ph_snip_nudge(&s, PH_SNIP_BIG_STEP, -PH_SNIP_STEP, false);
    assert(s.selection.x == before.x + PH_SNIP_BIG_STEP && s.selection.y == before.y - PH_SNIP_STEP &&
           s.selection.w == before.w && s.selection.h == before.h);
    /* Moving stops at the edge without shrinking. */
    for (int i = 0; i < 200; i++)
        ph_snip_nudge(&s, -PH_SNIP_BIG_STEP, -PH_SNIP_BIG_STEP, false);
    assert(s.selection.x == 0 && s.selection.y == 0 && s.selection.w == before.w);
    /* Resizing grows the right and bottom edges, down to a minimum. */
    ph_snip_nudge(&s, 10, 20, true);
    assert(s.selection.w == before.w + 10 && s.selection.h == before.h + 20);
    for (int i = 0; i < 200; i++)
        ph_snip_nudge(&s, -PH_SNIP_BIG_STEP, -PH_SNIP_BIG_STEP, true);
    assert(s.selection.w == PH_SNIP_MIN && s.selection.h == PH_SNIP_MIN);
    for (int i = 0; i < 200; i++)
        ph_snip_nudge(&s, PH_SNIP_BIG_STEP, PH_SNIP_BIG_STEP, true);
    assert(s.selection.w == 1080 && s.selection.h == 2340);
    serial = s.serial;
    ph_snip_nudge(&s, 5, 5, true); /* already as big as it gets */
    assert(s.serial == serial);
    ph_snip_clear(&s);
    assert(!ph_snip_has_selection(&s) && s.serial != serial);
    ph_snip_select_all(&s);
    r = crop_of(&s);
    assert(r.w == 1080 && r.h == 2340);
    puts("snip keyboard: click, first key, move, resize and select all passed");
}

int main(void)
{
    test_letterbox();
    test_crop_and_landscape();
    test_click_and_keyboard();
    return 0;
}
