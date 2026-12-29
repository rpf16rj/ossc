//
// Copyright (C) 2015-2023  Markus Hiienkari <mhiienka@niksula.hut.fi>
//
// This file is part of Open Source Scan Converter project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include <string.h>
#include "system.h"
#include "avconfig.h"
#include "av_controller.h"
#include "userdata.h"
#include "altera_avalon_pio_regs.h"
#include "tvp7002.h"

#define DEFAULT_ON              1

extern avmode_t cm;
extern alt_u8 update_cur_vm;
extern uint8_t sd_profile_sel_menu;
extern char cur_profile_name[USERDATA_NAME_LEN+1];
extern mode_data_t video_modes_plm[];
extern const int num_video_modes_plm;

// Target configuration
avconfig_t tc;

// Default configuration
const avconfig_t tc_default = {
    .pm_240p = 1,
    .pm_384p = 1,
    .pm_480i = 1,
    .pm_1080i = 1,
    .l3_mode = 1,
    .clamp_offset = SIGNED_NUMVAL_ZERO,
    .sl_altern = 1,
    .sync_vth = DEFAULT_SYNC_VTH,
    .linelen_tol = DEFAULT_LINELEN_TOL,
    .vsync_thold = DEFAULT_VSYNC_THOLD,
    .pre_coast = DEFAULT_PRE_COAST,
    .post_coast = DEFAULT_POST_COAST,
    .adc_pll_bw = 1,
    .sync_lpf = DEFAULT_SYNC_LPF,
    .alc_h_filter = DEFAULT_ALC_H_FILTER,
    .alc_v_filter = DEFAULT_ALC_V_FILTER,
    .col = {
        .r_f_gain = DEFAULT_FINE_GAIN,
        .g_f_gain = DEFAULT_FINE_GAIN,
        .b_f_gain = DEFAULT_FINE_GAIN,
        .r_f_off = DEFAULT_FINE_OFFSET,
        .g_f_off = DEFAULT_FINE_OFFSET,
        .b_f_off = DEFAULT_FINE_OFFSET,
        .c_gain = DEFAULT_COARSE_GAIN,
    },
    .mask_br = 8,
    .shmask_str = 15,
    .audio_dw_sampl = DEFAULT_ON,
    .audio_gain = AUDIO_GAIN_0DB,
    .link_av = AV_LAST,
};

int set_default_profile(int update_cc)
{
    memcpy(&tc, &tc_default, sizeof(avconfig_t));

    tc.tx_mode = (IORD_ALTERA_AVALON_PIO_DATA(PIO_1_BASE) & HDMITX_MODE_MASK) ? TX_DVI : TX_HDMI_RGB;

    if (update_cc)
        memcpy(&cm.cc, &tc, sizeof(avconfig_t));

    set_default_c_shmask();
    set_default_c_lc_palette_set();
    set_default_vm_table();
    update_cur_vm = 1;

    return 0;
}

enum {
    SAMPLE_480P_DTV = 1,
    PROCESS_480P_LINE2X = 1,
    SAMPLER_PHASE_45_DEG = 4,
    LINE2X_320_COL = 3,
    LINE2X_256_COL = 4,
    VIDEO_LPF_9MHZ = 5,
    HDMI_ASPECT_4_3 = 1,
};

typedef struct {
    const char *name;
    const char *saved_name;
    uint8_t l2_mode;
    uint8_t pm_480p;
    uint8_t s480p_mode;
    uint8_t dtv_480p_phase;
    uint8_t ntsc_240p_phase;
    uint8_t video_lpf;
    uint8_t interlaced_passthru;
    uint8_t hdmi_ar;
    mode_flags timing_mode;
    uint16_t h_total;
    uint8_t h_total_adj;
    uint8_t h_synclen;
    uint16_t h_backporch;
} console_preset_t;

// Timing reference: https://www.junkerhq.net/xrgb/index.php?title=Optimal_timings
// NTSC starting phases: https://www.firebrandx.com/osscprofiles.html
static const console_preset_t console_presets[] = {
    { .name = "Dreamcast", .s480p_mode = SAMPLE_480P_DTV, .hdmi_ar = HDMI_ASPECT_4_3 },
    { .name = "Dreamcast VGA", .s480p_mode = SAMPLE_480P_DTV, .pm_480p = PROCESS_480P_LINE2X,
      .dtv_480p_phase = SAMPLER_PHASE_45_DEG, .hdmi_ar = HDMI_ASPECT_4_3 },
    { .name = "Mega Drive", .l2_mode = LINE2X_320_COL,
      .timing_mode = MODE_L2_320_COL, .h_total = 427, .h_total_adj = 10,
      .ntsc_240p_phase = 17 },
    { .name = "Super Nintendo", .saved_name = "SNES", .l2_mode = LINE2X_256_COL,
      .timing_mode = MODE_L2_256_COL, .ntsc_240p_phase = 22 },
    { .name = "Nintendo 64", .l2_mode = LINE2X_320_COL,
      .timing_mode = MODE_L2_320_COL, .h_total = 386, .h_total_adj = 15,
      .h_synclen = 22, .h_backporch = 36, .ntsc_240p_phase = 29 },
    { .name = "PlayStation 1", .video_lpf = VIDEO_LPF_9MHZ },
    { .name = "PlayStation 2", .s480p_mode = SAMPLE_480P_DTV,
      .interlaced_passthru = 1 },
    { .name = "Sega Saturn", .video_lpf = VIDEO_LPF_9MHZ,
      .timing_mode = MODE_L2_320_COL, .h_total = 427, .ntsc_240p_phase = 2 },
    { .name = "Master System", .l2_mode = LINE2X_256_COL,
      .timing_mode = MODE_L2_256_COL, .h_total = 342 },
    { .name = "Wii", .s480p_mode = SAMPLE_480P_DTV },
};

_Static_assert(sizeof(console_presets)/sizeof(console_presets[0]) == CONSOLE_PRESET_COUNT,
               "Console preset menu count");

const char *console_preset_name(uint8_t preset)
{
    return console_presets[preset].name;
}

int load_console_preset(uint8_t preset)
{
    if (preset >= CONSOLE_PRESET_COUNT)
        return -1;

    const console_preset_t *config = &console_presets[preset];
    set_default_profile(0);
    tc.l2_mode = config->l2_mode;
    tc.pm_480p = config->pm_480p;
    tc.s480p_mode = config->s480p_mode;
    tc.video_lpf = config->video_lpf;
    tc.hdmi_ar = config->hdmi_ar;
    if (config->interlaced_passthru)
        tc.pm_480i = 0;

    if (config->timing_mode || config->dtv_480p_phase) {
        for (int i = 0; i < num_video_modes_plm; i++) {
            mode_data_t *mode = &video_modes_plm[i];
            if (config->dtv_480p_phase && mode->group == GROUP_480P && mode->vic == HDMI_480p60)
                mode->sampler_phase = config->dtv_480p_phase;

            if (!(mode->flags & config->timing_mode))
                continue;

            if (config->ntsc_240p_phase && mode->group == GROUP_240P)
                mode->sampler_phase = config->ntsc_240p_phase;
            if (config->h_total) {
                mode->timings.h_total = config->h_total;
                mode->timings.h_total_adj = config->h_total_adj;
            }
            if (config->h_synclen) {
                mode->timings.h_synclen = config->h_synclen;
                mode->timings.h_backporch = config->h_backporch;
            }
        }
    }

    strlcpy(cur_profile_name, config->saved_name ? config->saved_name : config->name,
            sizeof(cur_profile_name));
    return 0;
}

int reset_profile() {
    set_default_profile(0);

    return 0;
}

int load_profile_sd() {
    return read_userdata_sd(sd_profile_sel_menu, 0);
}

int save_profile_sd() {
    int retval;

    retval = write_userdata_sd(sd_profile_sel_menu);
    if (retval == 0)
        write_userdata_sd(SD_INIT_CONFIG_SLOT);

    return retval;
}
