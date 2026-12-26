/*
 * mii_mui_prefs.c
 *
 * Copyright (C) 2025 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#include "mui.h"
#include "mii_mui_settings.h"
#include "mii_mui.h"

#define MII_LIVE_PREFS

enum {
    MII_PREFS_WINDOW_ID         = FCC('p','r','e','f'),
    // control IDs for the preferences window
    MII_PREFS_SAVE              = FCC('s','a','v','e'),
    MII_PREFS_CANCEL            = FCC('c','a','n','c'),

    MII_PREFS_NSC               = FCC('n','s','c','l'),
    MII_PREFS_RAMWORKS          = FCC('r','a','m','w'),
    MII_PREFS_RAMWORKS_SIZE     = FCC('r','a','m','s'),
    MII_PREFS_TITAN             = FCC('t','i','t','a'),
    MII_PREFS_MOCKINGBOARD_S    = FCC('m','o','k','s'),

    MII_PREFS_SPEAKER_VOL       = FCC('s','p','e','v'),
    MII_PREFS_MOCKINGBOARD_VOL  = FCC('m','o','k','v'),
    MII_PREFS_REVERB_EN         = FCC('r','e','v','b'),
    MII_PREFS_REVERB_MIX        = FCC('r','e','v','v'),

    MII_PREFS_VIDEO_DISTORTION  = FCC('v','d','i','s'),
};

typedef struct mii_ui_prefs_t {
    mui_window_t            win;
    mii_machine_config_t *  dst;
    mii_machine_config_t    config;

    mui_control_t *         nsc;
    mui_control_t *         ramworks;
    mui_control_t *         ramworks_size;
    mui_control_t *         titan;
    mui_control_t *         mockingboard_s;

    mui_control_t *         speaker_vol;
    mui_control_t *         mockingboard_vol;
    mui_control_t *         reverb_en;
    mui_control_t *         reverb_mix;

    mui_control_t *         video_distortion;
} mii_ui_prefs_t;

extern const mii_machine_config_t mii_default_config;

#ifdef MII_LIVE_PREFS
static void
_mii_prefs_apply_live(
        mii_ui_prefs_t * m)
{
    mii_mui_t * ui = (mii_mui_t*)m->win.ui;
    mii_t * mii = &ui->mii;

    // Apply speaker volume
    mii_audio_source_t * s;
    SLIST_FOREACH(s, &mii->audio.source, self) {
        if (strcasecmp(s->name, "Speaker") == 0) {
            mii_audio_source_volume(s, m->config.speaker_volume);
        }
        if (strncasecmp(s->name, "MB ", 3) == 0) {
            mii_audio_source_volume(s, m->config.mockingboard_volume);
        }
    }
    // Reverb
    mii->audio.reverb.enabled = m->config.reverb_enabled;
    mii->audio.reverb.mix = m->config.reverb_mix;

    // Video Distortion
    if (ui->config.video.distortion != m->config.video.distortion) {
        ui->config.video.distortion = m->config.video.distortion;
        mii_generate_screen_mesh(ui);
    }
}
#endif

static int
_mii_prefs_action_cb(
        mui_control_t * c,  // control here
        void *          cb_param, // mii_ui_prefs_t
        uint32_t        what,
        void *          param)  // not used
{
    mii_ui_prefs_t * m = cb_param;
    uint32_t uid = mui_control_get_uid(c);

    switch (what) {
        case MUI_CONTROL_ACTION_VALUE_CHANGED:
        case MUI_CONTROL_ACTION_SELECT: {
            switch (uid) {
                case MII_PREFS_SAVE: {
                    if (m->dst)
                        *m->dst = m->config;
                    mui_window_action(&m->win, MII_MUI_PREFS_SAVE, m->dst);
                    mui_window_dispose(&m->win);
                }   return 0;
                case MII_PREFS_CANCEL: {
                    mui_window_dispose(&m->win);
                }   return 0;

                case MII_PREFS_NSC:
                    m->config.no_slot_clock = mui_control_get_value(c);
                    break;
                case MII_PREFS_RAMWORKS:
                    m->config.ramworks = mui_control_get_value(c);
                    break;
                case MII_PREFS_RAMWORKS_SIZE: {
                    mui_menu_items_t * items = mui_popupmenu_get_items(c);
                    int idx = mui_control_get_value(c);
                    if (items && idx >= 0 && idx < (int)items->count) {
                        char buf[5] = {0};
                        memcpy(buf, &items->e[idx].uid, 4);
                        m->config.ramworks_size = atoi(buf);
                        printf("%s: decoded ramworks size: %d banks (%d KB)\n",
                                __func__, m->config.ramworks_size,
                                m->config.ramworks_size * 256);
                    }
                }   break;
                case MII_PREFS_TITAN:
                    m->config.titan_accelerator = mui_control_get_value(c);
                    break;
                case MII_PREFS_MOCKINGBOARD_S:
                    m->config.stealth_mockingboard = mui_control_get_value(c);
                    break;

                case MII_PREFS_SPEAKER_VOL:
                    m->config.speaker_volume = mui_control_get_value(c) + 1;
                    break;
                case MII_PREFS_MOCKINGBOARD_VOL:
                    m->config.mockingboard_volume = mui_control_get_value(c) + 1;
                    break;
                case MII_PREFS_REVERB_EN:
                    m->config.reverb_enabled = mui_control_get_value(c);
                    break;
                case MII_PREFS_REVERB_MIX:
                    m->config.reverb_mix = (mui_control_get_value(c) / 100.0f) + 0.1f;
                    break;
                case MII_PREFS_VIDEO_DISTORTION:
                    m->config.video.distortion = mui_control_get_value(c);
                    break;
            }
#ifdef MII_LIVE_PREFS
            _mii_prefs_apply_live(m);
#endif
        }   break;
    }
    return 0;
}

struct mui_window_t *
mii_mui_configure_prefs(
        struct mui_t *mui,
        mii_machine_config_t *config)
{
    mui_t *ui = mui;

    mui_window_t *w = mui_window_get_by_id(mui, MII_PREFS_WINDOW_ID);
    if (w) {
        mui_window_select(w);
        return w;
    }

    w = mui_dialog_load(mui, "preferences", MUI_WINDOW_LAYER_NORMAL, sizeof(mii_ui_prefs_t));
    if (!w) {
        printf("%s: failed to load preferences dialog from resources\n", __func__);
        return NULL;
    }
    mii_ui_prefs_t *m = (mii_ui_prefs_t*)w;
    m->dst = config;
    if (config)
        m->config = *config;

    mui_window_set_id(w, MII_PREFS_WINDOW_ID);
    m->nsc = mui_control_get_by_id(w, MII_PREFS_NSC);
    m->ramworks = mui_control_get_by_id(w, MII_PREFS_RAMWORKS);
    m->ramworks_size = mui_control_get_by_id(w, MII_PREFS_RAMWORKS_SIZE);
    m->titan = mui_control_get_by_id(w, MII_PREFS_TITAN);
    m->mockingboard_s = mui_control_get_by_id(w, MII_PREFS_MOCKINGBOARD_S);

    m->speaker_vol = mui_control_get_by_id(w, MII_PREFS_SPEAKER_VOL);
    m->mockingboard_vol = mui_control_get_by_id(w, MII_PREFS_MOCKINGBOARD_VOL);
    m->reverb_en = mui_control_get_by_id(w, MII_PREFS_REVERB_EN);
    m->reverb_mix = mui_control_get_by_id(w, MII_PREFS_REVERB_MIX);

    m->video_distortion = mui_control_get_by_id(w, MII_PREFS_VIDEO_DISTORTION);

    // Populate controls
    if (m->nsc) mui_control_set_value(m->nsc, m->config.no_slot_clock);
    if (m->ramworks) mui_control_set_value(m->ramworks, m->config.ramworks);
    if (m->ramworks_size) {
        char id_str[5] = {0};
        sprintf(id_str, "%4d", m->config.ramworks_size);
        uint32_t target_uid = *(uint32_t*)id_str;
        mui_menu_items_t * items = mui_popupmenu_get_items(m->ramworks_size);
        if (items) {
            for (uint i = 0; i < items->count; i++) {
                if (items->e[i].uid == target_uid) {
                    mui_control_set_value(m->ramworks_size, i);
                    break;
                }
            }
        }
    }
    if (m->titan) mui_control_set_value(m->titan, m->config.titan_accelerator);
    if (m->mockingboard_s) mui_control_set_value(m->mockingboard_s, m->config.stealth_mockingboard);

    if (m->speaker_vol) {
        mui_scrollbar_set_max(m->speaker_vol, 9);
        mui_scrollbar_set_visible(m->speaker_vol, 0);
        mui_scrollbar_set_line_step(m->speaker_vol, 1);
        mui_scrollbar_set_page(m->speaker_vol, 2);
        mui_control_set_value(m->speaker_vol, m->config.speaker_volume - 1);
    }
    if (m->mockingboard_vol) {
        mui_scrollbar_set_max(m->mockingboard_vol, 9);
        mui_scrollbar_set_visible(m->mockingboard_vol, 0);
        mui_scrollbar_set_line_step(m->mockingboard_vol, 1);
        mui_scrollbar_set_page(m->mockingboard_vol, 2);
        mui_control_set_value(m->mockingboard_vol, m->config.mockingboard_volume - 1);
    }
    if (m->reverb_en) mui_control_set_value(m->reverb_en, m->config.reverb_enabled);
    if (m->reverb_mix) {
        mui_scrollbar_set_max(m->reverb_mix, 80);
        mui_scrollbar_set_visible(m->reverb_mix, 0);
        mui_scrollbar_set_line_step(m->reverb_mix, 5);
        mui_scrollbar_set_page(m->reverb_mix, 10);
        mui_control_set_value(m->reverb_mix, (m->config.reverb_mix - 0.1f) * 100.0f);
    }
    if (m->video_distortion) mui_control_set_value(m->video_distortion, m->config.video.distortion);

    // Center it
    c2_rect_t wpos = w->frame;
    c2_coord_t width = c2_rect_width(&wpos);
    c2_coord_t height = c2_rect_height(&wpos);
    wpos.l = (ui->screen_size.x / 2) - (width / 2);
    wpos.t = (ui->screen_size.y * 0.4) - (height / 2);
    wpos.r = wpos.l + width;
    wpos.b = wpos.t + height;
    mui_window_set_frame(w, wpos);

    mui_control_t * c = mui_controls_first(&w->controls, MUI_CONTROLS_ALL);
    for (; c; c = mui_controls_next(c, MUI_CONTROLS_ALL)) {
        if (mui_control_get_uid(c) == 0)
            continue;
        mui_control_set_action(c, _mii_prefs_action_cb, m);
    }

    mui_window_show(w);
    return w;
}
