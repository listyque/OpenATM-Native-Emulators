#ifndef OPENATM_RETRO_MENU_H
#define OPENATM_RETRO_MENU_H

#include "openatm-language.h"
#include "retro_input.h"
#include "retro_opts.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct openatm_language game_language;

static inline const char *game_label(const char *text)
{
    return openatm_message(&game_language, text);
}

enum retro_menu_action {
    MENU_ACT_NONE = 0,
    MENU_ACT_RESUME,
    MENU_ACT_SAVE_STATE,
    MENU_ACT_LOAD_STATE,
    MENU_ACT_RESET,
    MENU_ACT_EXIT
};

struct retro_menu {
    bool open;
    bool dirty;
    int page; /* 0 = main, 1 = core options */
    int cursor;
    int opt_cursor;
    int opt_scroll;
    int slot;
    bool stretch_full;
    bool hud_on;
    char status[64];
    uint32_t pixels[648 * 456];
};

/* Same Roboto masks, logo, focus treatment and theme file as MultiBoot. */
#include "openatm-appearance.h"
#include "menu-font.h"
#include "menu-font-ru.h"
#include "menu-icons.h"

static struct openatm_palette game_palette;
static uint16_t menu_canvas[648 * 456];
static int menu_width = 432, menu_height = 304;
static struct openatm_glass_surface screen;

static void menu_geometry(unsigned height)
{
    menu_width = height >= 456 ? 648 : 432;
    menu_height = height >= 456 ? 456 : 304;
    game_palette = openatm_default_palettes[0];
    openatm_theme_load(&game_palette);
}

static int mask_value(const unsigned char *mask, unsigned pos)
{
    return (mask[pos/2] >> ((pos & 1) ? 0 : 4)) & 15;
}

static uint16_t menu_color(unsigned c)
{
    return ((c >> 8) & 0xf800) | ((c >> 5) & 0x7e0) | ((c >> 3) & 31);
}

static void menu_mask(const unsigned char *mask, int offset, int width, int height,
                      int left, int top, int size, uint16_t ink)
{
    int pitch = size ? size : width;
    for (int y=0; y<(size ? size : height); ++y) {
        if ((unsigned)(top+y) >= (unsigned)menu_height) continue;
        for (int x=0; x<pitch; ++x) {
            if ((unsigned)(left+x) >= (unsigned)menu_width) continue;
            unsigned alpha;
            if (size) {
                unsigned acc = 0;
                for (int j=0; j<3; ++j) for (int i=0; i<3; ++i)
                    acc += mask_value(mask, (y*3+j)*80/(3*size)*80+(x*3+i)*80/(3*size));
                alpha = (acc*32+67)/135;
            } else alpha = (mask_value(mask+offset, y*width+x)*32+7)/15;
            uint16_t *d = menu_canvas+(top+y)*menu_width+left+x;
            *d = openatm_glass_mix(*d, ink, alpha);
        }
    }
}

static int menu_px(int n) { return (n*menu_width + 216)/432; }

static void menu_text(int x,int y,int limit,const char *label,unsigned rgb,int medium,int right)
{
    int hd = menu_height > 304;
    int start = menu_px(x), top = menu_px(y)-(hd ? 12 : 8);
    int advance = 0, count = 0, max = menu_px(limit);
    const struct menu_glyph *glyph[96];
    const unsigned char *mask[96];
    const unsigned char *s = (const unsigned char *)label;
    while (*s && count<95) {
        unsigned c = *s++;
        if (c>=0xc2 && c<=0xdf && (*s&192)==128) c=((c&31)<<6)|(*s++&63);
        else if (c>=128) { while ((*s&192)==128) s++; c='?'; }
        int ru = (c>=0x410 && c<=0x44f) || c==0x401 || c==0x451;
        unsigned i = ru ? (c==0x401 ? 64 : c==0x451 ? 65 : c-0x410) :
                          (c>=32 && c<127 ? c-32 : '?'-32);
#define FACE(name) do { glyph[count] = (ru ? name##_ru_glyphs : name##_glyphs)+i; \
                        mask[count] = ru ? name##_ru_pixels : name##_pixels; } while (0)
        if (hd) { if (medium) FACE(medium_hd); else FACE(body_hd); }
        else { if (medium) FACE(medium); else FACE(body); }
        if (advance + glyph[count]->advance > max) {
            i = '.'-32; ru = 0;
            if (hd) FACE(body_hd); else FACE(body);
            const struct menu_glyph *dot = glyph[count];
            const unsigned char *dots = mask[count];
            while (count && advance+3*dot->advance>max) advance-=glyph[--count]->advance;
            for (int k=0;k<3 && count<96;++k) {
                mask[count]=dots; glyph[count++]=dot; advance+=dot->advance;
            }
            break;
        }
#undef FACE
        advance += glyph[count++]->advance;
    }
    if (right) start-=advance;
    for (int k=0;k<count;k++) {
        const struct menu_glyph *g=glyph[k];
        menu_mask(mask[k],g->offset,g->w,g->h,start+g->x,top+g->y,0,menu_color(rgb));
        start+=g->advance;
    }
}

static void menu_begin(const char *title,const char *detail)
{
    const struct openatm_palette *p=&game_palette;
    screen=(struct openatm_glass_surface){menu_canvas,menu_width,menu_height,menu_width/432.f,0,0,p};
    openatm_glass_background(screen);
    openatm_glass_shape(screen,14,9,24,24,7,p->accent,p->accent,255);
    for (int i=0;i<3;i++)
        menu_mask(logo_faces[i],0,80,80,menu_px(16),menu_px(11),menu_px(20),menu_color(p->action_ink));
    menu_text(46,21,199,title,p->ink,1,0);
    menu_text(415,21,163,detail,p->muted,0,1);
    openatm_kit_panel(screen,10,40,412,228,13,0);
}

static void menu_row(int row,const char *label,const char *value,bool selected)
{
    const struct openatm_palette *p=&game_palette;
    int y=54+25*row;
    if (selected) {
        openatm_kit_panel(screen,14,y-12,404,24,9,1);
        unsigned key=openatm_style(p)->key;
        openatm_glass_shape(screen,20,y-7,3,14,1.5f,key,key,255);
    }
    menu_text(30,y,*value?237:370,label,selected?p->action_ink:p->ink,selected,0);
    if (*value) menu_text(402,y,128,value,selected?p->action_ink:p->accent,1,1);
}

static void menu_hint(int x,int width,const char *key,const char *label,int accent)
{
    unsigned color=accent ? openatm_style(&game_palette)->key : OPENATM_HINT_KEY;
    openatm_glass_shape(screen,x,276,width,20,10,color,color,255);
    menu_text(x+(width==20?5:7),286,width,key,OPENATM_HINT_INK,1,0);
    menu_text(x+width+6,286,95,game_label(label),game_palette.ink,0,0);
}

static void menu_finish(struct retro_menu *m)
{
    if (m->status[0]) menu_text(18,286,396,m->status,game_palette.ink,1,0);
    else {
        menu_hint(18,20,"A","Выбрать",1);
        menu_hint(147,36,"< >","Изменить",0);
        menu_hint(330,20,"B","Назад",0);
    }
    for (int y=0;y<menu_height;y++) {
        struct openatm_span span=openatm_round_span(0,0,menu_width,menu_height,menu_px(18),y);
        for (int x=0;x<menu_width;x++) {
            int i=y*menu_width+x;
            unsigned c=menu_canvas[i], r=c>>11, g=c>>5&63, b=c&31;
            unsigned a=(unsigned)(openatm_span_area(&span,x)*248+.5f);
            m->pixels[i]=(a<<24)|((b*255/31)<<16)|((g*255/63)<<8)|(r*255/31);
        }
    }
    m->dirty=false;
}

static inline void retro_menu_render(struct retro_menu *m,const struct retro_opt_store *opts,const char *title)
{
    if (!game_palette.id[0]) menu_geometry(320);
    menu_begin(game_label(m->page ? "Настройки ядра" : "Пауза"),title && *title ? title : "OpenATM");
    if (!m->page) {
        char slot[24];
        snprintf(slot,sizeof slot,"%d",m->slot);
        const char *labels[]={"Продолжить игру","Сохранить","Загрузить","Слот сохранения",
            "Формат экрана","Монитор FPS","Настройки ядра","Перезапустить","Выйти в Retro"};
        const char *values[]={"","","",slot,game_label(m->stretch_full?"Весь экран":"Авто"),
                              game_label(m->hud_on?"Вкл":"Выкл"),">","",""};
        for (int i=0;i<9;i++) menu_row(i,game_label(labels[i]),values[i],i==m->cursor);
    } else if (!opts->count) {
        menu_row(0,game_label("У ядра нет доступных настроек"),"",false);
    } else {
        for (int i=0;i<9 && m->opt_scroll+i<opts->count;i++) {
            const struct retro_core_opt *o=&opts->items[m->opt_scroll+i];
            menu_row(i,o->desc[0]?o->desc:o->key,o->val,m->opt_scroll+i==m->opt_cursor);
        }
    }
    menu_finish(m);
}

static inline enum retro_menu_action retro_menu_step(
    struct retro_menu *m, unsigned edge, struct retro_opt_store *opts, const char *opts_save_path)
{
    if (edge & MENU_KEY_TOGGLE) {
        m->open = !m->open;
        m->page = 0;
        m->status[0] = '\0';
        m->dirty = true;
        return m->open ? MENU_ACT_NONE : MENU_ACT_RESUME;
    }
    if (!m->open || !edge) return MENU_ACT_NONE;

    if (m->page == 0) {
        if (edge & MENU_KEY_UP)   { m->cursor = (m->cursor + 8) % 9; m->status[0] = '\0'; m->dirty = true; }
        if (edge & MENU_KEY_DOWN) { m->cursor = (m->cursor + 1) % 9; m->status[0] = '\0'; m->dirty = true; }
        if (edge & (MENU_KEY_LEFT | MENU_KEY_RIGHT)) {
            int dir = (edge & MENU_KEY_RIGHT) ? 1 : -1;
            if (m->cursor == 3) { m->slot = (m->slot + dir + 10) % 10; m->dirty = true; }
            else if (m->cursor == 4) { m->stretch_full = !m->stretch_full; m->dirty = true; }
            else if (m->cursor == 5) { m->hud_on = !m->hud_on; m->dirty = true; }
        }
        if (edge & MENU_KEY_CANCEL) {
            m->open = false;
            m->dirty = true;
            return MENU_ACT_RESUME;
        }
        if (edge & MENU_KEY_CONFIRM) {
            switch (m->cursor) {
            case 0: m->open = false; m->dirty = true; return MENU_ACT_RESUME;
            case 1: return MENU_ACT_SAVE_STATE;
            case 2: return MENU_ACT_LOAD_STATE;
            case 3: m->slot = (m->slot + 1) % 10; m->dirty = true; break;
            case 4: m->stretch_full = !m->stretch_full; m->dirty = true; break;
            case 5: m->hud_on = !m->hud_on; m->dirty = true; break;
            case 6: m->page = 1; m->opt_cursor = 0; m->opt_scroll = 0; m->status[0] = '\0'; m->dirty = true; break;
            case 7: m->open = false; m->dirty = true; return MENU_ACT_RESET;
            case 8: return MENU_ACT_EXIT;
            }
        }
    } else {
        if (edge & MENU_KEY_CANCEL) {
            if (opts->updated) retro_opt_save_file(opts, opts_save_path);
            m->page = 0; m->status[0] = '\0'; m->dirty = true;
            return MENU_ACT_NONE;
        }
        if (opts->count > 0) {
            if (edge & MENU_KEY_UP) {
                m->opt_cursor = (m->opt_cursor + opts->count - 1) % opts->count;
                if (m->opt_cursor < m->opt_scroll) m->opt_scroll = m->opt_cursor;
                if (m->opt_cursor >= m->opt_scroll + 9) m->opt_scroll = m->opt_cursor - 8;
                m->dirty = true;
            }
            if (edge & MENU_KEY_DOWN) {
                m->opt_cursor = (m->opt_cursor + 1) % opts->count;
                if (m->opt_cursor < m->opt_scroll) m->opt_scroll = m->opt_cursor;
                if (m->opt_cursor >= m->opt_scroll + 9) m->opt_scroll = m->opt_cursor - 8;
                m->dirty = true;
            }
            if (edge & (MENU_KEY_LEFT | MENU_KEY_RIGHT | MENU_KEY_CONFIRM)) {
                int dir = (edge & MENU_KEY_LEFT) ? -1 : 1;
                retro_opt_cycle(opts, &opts->items[m->opt_cursor], dir);
                if (!retro_opt_save_file(opts, opts_save_path))
                    snprintf(m->status, sizeof m->status, "%s", game_label("Не удалось сохранить настройки"));
                else m->status[0] = '\0';
                m->dirty = true;
            }
        }
    }
    return MENU_ACT_NONE;
}

#endif
