/***************************************************************
** Copyright (C), 2024, OPLUS Mobile Comm Corp., Ltd
**
** File : oplus_display_dc.c
** Description : oplus display dc feature
** Version : 1.0
** Date : 2024/05/20
** Author : Display
******************************************************************/
#include "oplus_display_dc.h"
#include <linux/of.h>
#ifdef OPLUS_FEATURE_DISPLAY_ONSCREENFINGERPRINT
#include "oplus_display_onscreenfingerprint.h"
#endif /* OPLUS_FEATURE_DISPLAY_ONSCREENFINGERPRINT */

int oplus_dc_flag = 0;
EXPORT_SYMBOL(oplus_dc_flag);
#include "mtk_drm_crtc.h"

extern int oplus_panel_alpha;
extern int oplus_dc_alpha;
extern int oplus_underbrightness_alpha;
extern int oplus_dc_enable;
extern int oplus_get_panel_brightness_to_alpha(void);

bool oplus_dc_support = false;

int oplus_display_panel_get_dim_alpha(void *buf)
{
	unsigned int *dim_alpha = buf;

#ifdef OPLUS_FEATURE_DISPLAY_ONSCREENFINGERPRINT
	if (!oplus_ofp_get_hbm_state()) {
		(*dim_alpha) = 0;
		return 0;
	}
#endif /* OPLUS_FEATURE_DISPLAY_ONSCREENFINGERPRINT */

	oplus_underbrightness_alpha = oplus_get_panel_brightness_to_alpha();
	(*dim_alpha) = oplus_underbrightness_alpha;

	return 0;
}

int oplus_display_panel_set_dim_alpha(void *buf)
{
	unsigned int *dim_alpha = buf;

	oplus_panel_alpha = (*dim_alpha);

	return 0;
}

int oplus_display_panel_get_dimlayer_enable(void *buf)
{
	unsigned int *dimlayer_enable = buf;

	(*dimlayer_enable) = oplus_dc_enable;

	return 0;
}

int oplus_display_panel_set_dimlayer_enable(void *buf)
{
	unsigned int *dimlayer_enable = buf;
	struct drm_crtc *crtc = NULL;
	struct mtk_drm_crtc *mtk_crtc = NULL;
	struct drm_device *ddev = get_drm_device();
	int last_oplus_dc_flag = 0;
	if (!ddev) {
		printk(KERN_ERR "find ddev fail\n");
		return 0;
	}

	crtc = list_first_entry(&(ddev)->mode_config.crtc_list,
				typeof(*crtc), head);
	if (IS_ERR_OR_NULL(crtc)) {
		printk(KERN_ERR "find crtc fail\n");
		return 0;
	}

	mtk_crtc = to_mtk_crtc(crtc);
	if (mtk_crtc && mtk_crtc->panel_ext && mtk_crtc->panel_ext->params
		   && mtk_crtc->panel_ext->params->oplus_dc_exit_flag) {
		last_oplus_dc_flag = (*dimlayer_enable);
		if (0 == last_oplus_dc_flag) {
			oplus_dc_flag = 1;
		} else if (1 == last_oplus_dc_flag) {
				oplus_dc_flag = 2;
		}
		printk(" set_dimlayer_enable oplus_dc_flag = %d \n ", oplus_dc_flag);
	}

	pr_info("oplus_display_panel_set_dimlayer_enable %d\n", *dimlayer_enable);
	oplus_dc_enable = (*dimlayer_enable);

	return 0;
}

int oplus_display_panel_get_dim_dc_alpha(void *buf)
{
	unsigned int *dim_dc_alpha = buf;

	(*dim_dc_alpha) = oplus_dc_alpha;

	return 0;
}

int oplus_display_panel_set_dim_dc_alpha(void *buf)
{
	unsigned int *dim_dc_alpha = buf;

	oplus_dc_alpha = (*dim_dc_alpha);

	return 0;
}


int oplus_dc_init(void *node) {
	struct device_node *devnode = node;
	const char *state;
	int rc;

	rc = of_property_read_string(devnode, "dc_brightness_support", &state);
	if (!rc) {
		if (!strncmp(state, "true", strlen("true")))
			oplus_dc_support = true;
		else
			oplus_dc_support = false;
	} else {
		oplus_dc_support = false;
	}
	return oplus_dc_support;
}
EXPORT_SYMBOL(oplus_dc_init);

bool oplus_dc_is_support(void) {
	return oplus_dc_support;
}
EXPORT_SYMBOL(oplus_dc_is_support);
