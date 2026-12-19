/* Native display geometry shared by the Windows and Unix presenters. */
#include "sysconfig.h"
#include "sysdeps.h"
#ifdef GFXFILTER
#include "options.h"
#include "custom.h"
#include "xwin.h"
#include "gfxfilter.h"
#include "drawing.h"
#include "scaler.h"
extern int doublescan2x;
#define AUTORESIZE_FRAME_DELAY 4

static float filteroffsetx, filteroffsety, filterxmult = 1.0, filterymult = 1.0;
static const float palpar = 944.0f / 908.0f;
static const float ntscpar = 780.0f / 910.0f;
static const float palntscmult = (3546895.0f / 3579545.0f);

void getfilteroffset(int monid, float *dx, float *dy, float *mx, float *my)
{
	*dx = filteroffsetx;
	*dy = filteroffsety;
	*mx = filterxmult;
	*my = filterymult;
}

static void sizeoffset(struct displayscale *ds, int w, int h)
{
	ds->outwidth -= w;
	ds->outheight -= h;
	ds->xoffset += w / 2;
	ds->yoffset += h / 2;
}

static bool getmanualpos(int monid, int *cxp, int *cyp, int *cwp, int *chp)
{
	struct vidbuf_description *avidinfo = &adisplays[monid].gfxvidinfo;
	int v, cx, cy, cw, ch;
	bool manualallzero = !currprefs.gfx_xcenter_pos && !currprefs.gfx_ycenter_pos && !currprefs.gfx_xcenter_size && !currprefs.gfx_ycenter_size;

	cx = *cxp;
	cy = *cyp;

	v = currprefs.gfx_xcenter_pos;
	if (v >= MANUAL_SCALE_MIN_RANGE && !manualallzero) {
		cx = (v >> (RES_MAX - currprefs.gfx_resolution)) - cx;
	}

	v = currprefs.gfx_ycenter_pos;
	if (v >= MANUAL_SCALE_MIN_RANGE && !manualallzero) {
		cy = (v >> (VRES_MAX - currprefs.gfx_vresolution)) - cy;
	}

	v = currprefs.gfx_xcenter_size;
	if (v <= 0) {
		cw = (avidinfo->outbuffer->outwidth ? avidinfo->outbuffer->outwidth : avidinfo->outbuffer->inwidth) << (RES_MAX - currprefs.gfx_resolution);
	} else {	
		cw = v;
	}
	cw >>= (RES_MAX - currprefs.gfx_resolution);

	v = currprefs.gfx_ycenter_size;
	if (v <= 0) {
		ch = (avidinfo->outbuffer->outheight ? avidinfo->outbuffer->outheight : avidinfo->outbuffer->inheight) << (VRES_MAX - currprefs.gfx_vresolution);
	} else {
		ch = v;
	}
	ch >>= (VRES_MAX - currprefs.gfx_vresolution);

	*cxp = cx;
	*cyp = cy;
	*cwp = cw;
	*chp = ch;

	return (currprefs.gfx_xcenter_pos >= MANUAL_SCALE_MIN_RANGE || currprefs.gfx_ycenter_pos >= MANUAL_SCALE_MIN_RANGE ||
		currprefs.gfx_xcenter_size > 0 || currprefs.gfx_ycenter_size > 0) && !manualallzero;
}

static bool get_auto_aspect_ratio(int monid, int cw, int ch, int crealh, int scalemode, float *autoaspectratio, int idx)
{
	*autoaspectratio = 0;
	if (currprefs.gf[idx].gfx_filter_keep_autoscale_aspect && cw > 0 && ch > 0 && crealh > 0 && (scalemode == AUTOSCALE_NORMAL ||
		scalemode == AUTOSCALE_INTEGER_AUTOSCALE || scalemode == AUTOSCALE_MANUAL)) {
		float cw2 = (float)cw;
		float ch2 = (float)ch;
		int res = currprefs.gfx_resolution - currprefs.gfx_vresolution;

		if (res < 0)
			cw2 *= 1 << (-res);
		else if (res > 0)
			cw2 /= 1 << res;
		*autoaspectratio = (cw2 / ch2) / (4.0f / 3.0f);
		return true;
	}
	return false;
}

static float getpalntscratiointernal(float ratio, bool isp, int aspect_type)
{
	if (currprefs.ntscmode) {
		if ((aspect_type == ASPECT_TYPE_TV_AUTO && !isp) || aspect_type == ASPECT_TYPE_TV_NTSC) {
			ratio = ratio / ntscpar;
		} else if ((aspect_type == ASPECT_TYPE_TV_AUTO && isp) || aspect_type == ASPECT_TYPE_TV_PAL) {
			ratio = ratio / palpar / palntscmult;
		} else if (aspect_type == ASPECT_TYPE_VGA && !isp) {
			ratio = ratio * 0.98f;
		}
	} else {
		if ((aspect_type == ASPECT_TYPE_TV_AUTO && !isp) || aspect_type == ASPECT_TYPE_TV_NTSC) {
			ratio = ratio / ntscpar / palntscmult;
		} else if (aspect_type == ASPECT_TYPE_TV_PAL) {
			ratio = ratio / palpar;
		} else if (aspect_type == ASPECT_TYPE_VGA && !isp) {
			ratio = ratio * 0.95f;
		}
	}
	return ratio;
}

static float getpalntscratio(float dstratio, int aspect_type, int palntscadjust)
{
	int lh = 0;
	bool isp = ispal(&lh);
	float palntscratio = dstratio;
	if (lh > 1) {
		if (currprefs.ntscmode) {
			if (palntscadjust & 1) {
				if (!isp) {
					palntscratio = palntscratio / ntscpar;
				} else if (isp && (palntscadjust & 2)) {
					palntscratio = palntscratio / ntscpar;
				}
			} else {
				if (isp && (palntscadjust & 2)) {
					palntscratio = palntscratio / ntscpar;
				} else {
					palntscratio = getpalntscratiointernal(palntscratio, isp, aspect_type);
				}
			}
		} else {
			if (palntscadjust & 1) {
				if (!isp) {
					palntscratio = palntscratio / ntscpar * palntscmult;
				} else if (isp && (palntscadjust & 2)) {
					palntscratio = palntscratio / ntscpar;
				}
			} else {
				if (isp && (palntscadjust & 2)) {
					palntscratio = palntscratio / ntscpar;
				} else {
					palntscratio = getpalntscratiointernal(palntscratio, isp, aspect_type);
				}
			}
		}
	}
	return palntscratio;
}

static bool get_aspect(int monid, float *dstratiop, float *srcratiop, float *xmultp, float *ymultp, bool doautoaspect, float autoaspectratio, int aspect_type, int filter_aspect)
{
	struct amigadisplay *ad = &adisplays[monid];
	bool aspect = false;
	float dstratio = *dstratiop;
	float srcratio = *srcratiop;

	*xmultp = 1.0;
	*ymultp = 1.0;

	if (aspect_type || filter_aspect != 0) {

		if (aspect_type) {
			if (isvga()) {
				if (aspect_type == ASPECT_TYPE_VGA) {
					dstratio = dstratio * 0.93f;
				}
			} else {
				bool isp = ispal(NULL);
				dstratio = getpalntscratiointernal(dstratio, isp, aspect_type);
			}
		}
		aspect = true;

	} else if (doautoaspect) {

		aspect = true;

	}

	if (aspect) {

		if (doautoaspect) {
			srcratio *= autoaspectratio;
		}

		if (srcratio > dstratio) {
			*ymultp = (*ymultp) * srcratio / dstratio;
		} else {
			*xmultp = (*xmultp) * dstratio / srcratio;
		}
	}
	*dstratiop = dstratio;
	*srcratiop = srcratio;
	return aspect;
}

void host_getfilterdata(int monid, struct displayscale *ds, const host_scaler &host)
{
	struct amigadisplay *ad = &adisplays[monid];
	struct vidbuf_description *avidinfo = &adisplays[monid].gfxvidinfo;
	struct monconfig *gmc = &currprefs.gfx_monitor[host.monitor_id];
	struct monconfig *gmh = &changed_prefs.gfx_monitor[host.monitor_id];
	float srcratio, dstratio;
	int aws, ahs;
	int xs, ys;
	int extraw, extrah;
	bool specialmode = !isnativevidbuf(monid);
	float mrmx, mrmy, mrsx, mrsy;
	int extraw2;
	bool doautoaspect = false;
	float autoaspectratio = 0;
	int idx = ad->gf_index;
	int aspect_type = currprefs.gf[idx].gfx_filter_aspect_type;
	int filter_aspect = currprefs.gf[idx].gfx_filter_aspect;
	int palntscadjust = (currprefs.gfx_ntscpixels ? 1 : 0) | (currprefs.gfx_ntscpixelspal ? 2 : 0);
	bool manualallzero = !currprefs.gfx_xcenter_pos && !currprefs.gfx_ycenter_pos && !currprefs.gfx_xcenter_size && !currprefs.gfx_ycenter_size;
	int autoselect = 0;

	float filter_horiz_zoom = currprefs.gf[idx].gfx_filter_horiz_zoom / 1000.0f;
	float filter_vert_zoom = currprefs.gf[idx].gfx_filter_vert_zoom / 1000.0f;
	float filter_horiz_zoom_mult = currprefs.gf[idx].gfx_filter_horiz_zoom_mult;
	float filter_vert_zoom_mult = currprefs.gf[idx].gfx_filter_vert_zoom_mult;
	float filter_horiz_offset = currprefs.gf[idx].gfx_filter_horiz_offset / 10000.0f;
	float filter_vert_offset = currprefs.gf[idx].gfx_filter_vert_offset / 10000.0f;

	store_custom_limits (-1, -1, -1, -1);
	ds->mode = 0;

	if (host.rtg) {
		if (host.rtg_scale)
			host.rtg_scale(monid, ds);
		if (host.shader_rect && host.shader_rect(monid, &mrmx, &mrmy, &mrsx, &mrsy, ds->srcwidth, ds->srcheight)) {
			ds->xoffset += (int)mrsx;
			ds->yoffset += (int)mrsy;
			sizeoffset(ds, (int)mrmx, (int)mrmy);
		}
		return;
	}


	aws = ds->srcwidth * ds->scale;
	ahs = ds->srcheight * ds->scale;
	//write_log (_T("%d %d %d\n"), dst_width, temp_width, aws);
	extraw = (int)(-aws * (filter_horiz_zoom - currprefs.gf[idx].gfx_filteroverlay_overscan * 10) / 2.0f);
	extrah = (int)(-ahs * (filter_vert_zoom - currprefs.gf[idx].gfx_filteroverlay_overscan * 10) / 2.0f);

	extraw2 = 0;
	if (host.shader_rect && host.shader_rect(monid, &mrmx, &mrmy, &mrsx, &mrsy, ds->srcwidth, ds->srcheight)) {
		extraw2 = (int)mrmx;
		//extrah -= mrmy;
	}

	filteroffsetx = 0;
	filteroffsety = 0;
	float xmult = filter_horiz_zoom_mult;
	float ymult = filter_vert_zoom_mult;

	if (doublescan2x > 0) {
		float ds = 2.0f * doublescan2x;
		if (ymult >= ds) {
			ymult /= ds;
		} else {
			xmult *= ds;
		}
	} else if (doublescan2x < 0) {
		float ds = 2.0f * (-doublescan2x);
		if (xmult >= ds) {
			xmult /= ds;
		} else {
			ymult *= ds;
		}
	}

	int scalemode = currprefs.gf[idx].gfx_filter_autoscale;
	int oscalemode = changed_prefs.gf[idx].gfx_filter_autoscale;
	if (scalemode == AUTOSCALE_OVERSCAN_BLANK) {
		oscalemode = scalemode = AUTOSCALE_NONE;
	}

	srcratio = 4.0f / 3.0f;

	if (!specialmode && scalemode == AUTOSCALE_STATIC_AUTO) {
		filter_aspect = 0;
		aspect_type = 0;
		if (ds->dstwidth >= 640 && ds->dstwidth <= 800 && ds->dstheight >= 480 && ds->dstheight <= 600) {
			int hres = currprefs.gfx_resolution + doublescan2x;
			autoselect = 1;
			scalemode = AUTOSCALE_NONE;
			int m = 1;
			int w = AMIGA_WIDTH_MAX << hres;
			int h = AMIGA_HEIGHT_MAX << currprefs.gfx_vresolution;
			for (;;) {
				if (w * (m * 2) > ds->dstwidth || h * (m * 2) > ds->dstheight) {
					break;
				}
				m *= 2;
			}
			autoselect = m;
		} else {
			float dstratio = 1.0f * ds->dstwidth / ds->dstheight;
			scalemode = AUTOSCALE_STATIC_NOMINAL;
			if (dstratio > srcratio + 0.1 || dstratio < srcratio - 0.1) {
				filter_aspect = -1;
			}
		}
	}

	if (filter_aspect > 0) {
		dstratio = (filter_aspect / ASPECTMULT) * 1.0f / (filter_aspect & (ASPECTMULT - 1));
	} else if (filter_aspect < 0) {
		dstratio = 1.0f * ds->dstwidth / ds->dstheight;
	} else {
		dstratio = srcratio;
	}

	bool scl = false;
	int width_aspect = -1;
	int height_aspect = -1;
	bool autoaspect_done = false;

	if (scalemode) {
		int cw = 0, ch = 0, cx = 0, cy = 0, cv = 0, crealh = 0;
		int hres = gethresolution();
		int vres = getvresolution();
		static int oxmult, oymult;

		filterxmult = (float)ds->scale;
		filterymult = (float)ds->scale;

		ds->xoffset = 0;
		ds->yoffset = 0;

		if (scalemode == AUTOSCALE_STATIC_MAX || scalemode == AUTOSCALE_STATIC_NOMINAL ||
			scalemode == AUTOSCALE_INTEGER || scalemode == AUTOSCALE_INTEGER_AUTOSCALE) {

			if (specialmode) {
				cx = 0;
				cy = 0;
				cw = avidinfo->outbuffer->outwidth;
				ch = avidinfo->outbuffer->outheight;
				cv = 1;
			} else {
				cx = 0;
				cy = 0;
				cw = avidinfo->drawbuffer.inwidth;
				ch = avidinfo->drawbuffer.inheight;
				cv = 1;
				if (scalemode == AUTOSCALE_STATIC_NOMINAL) {
					if (currprefs.gfx_overscanmode < OVERSCANMODE_ULTRA) {
						cx = 28 << currprefs.gfx_resolution;
						cy = 10 << currprefs.gfx_vresolution;
						cw -= 40 << currprefs.gfx_resolution;
						ch -= 20 << currprefs.gfx_vresolution;
						if (currprefs.gfx_overscanmode == OVERSCANMODE_BROADCAST) {
							cx -= 4 << currprefs.gfx_resolution;
							cy -= 2 << currprefs.gfx_vresolution;
							cw += 8 << currprefs.gfx_resolution;
							ch += 4 << currprefs.gfx_vresolution;
						} else if (currprefs.gfx_overscanmode == OVERSCANMODE_EXTREME) {
							cx -= 7 << currprefs.gfx_resolution;
							cy -= 10 << currprefs.gfx_vresolution;
							cw += 14 << currprefs.gfx_resolution;
							ch += 20 << currprefs.gfx_vresolution;
						}
					}
					filter_horiz_zoom_mult = 1.0f;
					filter_vert_zoom_mult = 1.0f;
					filter_horiz_zoom = 0.0f;
					filter_vert_zoom = 0.0f;
					filter_horiz_offset = 0.0f;
					filter_vert_offset = 0.0f;
				}
				if (scalemode != AUTOSCALE_INTEGER && scalemode != AUTOSCALE_INTEGER_AUTOSCALE) {
					set_custom_limits (cw, ch, cx, cy);
					store_custom_limits (cw, ch, cx, cy);
					scl = true;
				}
			}

			if (scalemode == AUTOSCALE_INTEGER || scalemode == AUTOSCALE_INTEGER_AUTOSCALE) {
				int maxw = host.integer_width;
				int maxh = host.integer_height;
				float mult = 1.0f;
				bool ok = true;
				bool manual = false;

				if (!manualallzero && (currprefs.gfx_xcenter_pos >= MANUAL_SCALE_MIN_RANGE || currprefs.gfx_ycenter_pos >= MANUAL_SCALE_MIN_RANGE)) {
					changed_prefs.gf[idx].gfx_filter_horiz_offset = currprefs.gf[idx].gfx_filter_horiz_offset = 0.0;
					changed_prefs.gf[idx].gfx_filter_vert_offset = currprefs.gf[idx].gfx_filter_vert_offset = 0.0;
					filter_horiz_offset = 0.0;
					filter_vert_offset = 0.0;
					get_custom_topedge (&cx, &cy, false);
				}

				if (scalemode == AUTOSCALE_INTEGER_AUTOSCALE) {
					ok = get_custom_limits (&cw, &ch, &cx, &cy, &crealh, &hres, &vres, -1) != 0;
					if (ok) {
						set_custom_limits(cw, ch, cx, cy);
						store_custom_limits(cw, ch, cx, cy);
						scl = true;
						manual = true;
					}
				}
				if (scalemode == AUTOSCALE_INTEGER || ok == false) {
					manual = getmanualpos(monid, &cx, &cy, &cw, &ch);
					crealh = ch;
					set_custom_limits(cw, ch, cx, cy);
					store_custom_limits(cw, ch, cx, cy);
					scl = true;
				}


				vres = 2 + (doublescan2x > 0 ? doublescan2x : 0);
				hres = 2 + (doublescan2x < 0 ? -doublescan2x : 0);

				int cw2 = cw + (int)(cw * filter_horiz_zoom);
				int ch2 = ch + (int)(ch * filter_vert_zoom);
				int adjw = cw2 * 5 / 100;
				int adjh = ch2 * 5 / 100;

				extraw = 0;
				extrah = 0;
				mult = 1.0f;
				xmult = 1.0f;
				ymult = 1.0f;
				filter_horiz_zoom = 0;
				filter_vert_zoom = 0;
				filter_horiz_zoom_mult = 1.0;
				filter_vert_zoom_mult = 1.0;

				if (hres >= vres) {
					ymult = (float)(1 << (hres - vres));
				} else {
					xmult = (float)(1 << (vres - hres));
				}

				float multadd = 1.0f / (1 << currprefs.gf[idx].gfx_filter_integerscalelimit);
				if (cw2 > 0 && ch2 > 0) {
					if (cw2 * xmult > maxw || ch2 * ymult > maxh) {
						while (cw2 * xmult / mult - adjw > maxw || ch2 * ymult / mult - adjh > maxh) {
							mult += multadd;
						}
						maxw = (int)((maxw / xmult) * mult);
						maxh = (int)((maxh / ymult) * mult);
					} else {
						while ((cw2 * (xmult * mult + multadd)) - adjw <= maxw && ch2 * (ymult * mult + multadd) - adjh <= maxh) {
							mult += multadd;
						}
						maxw = (int)(maxw / (xmult * mult));
						maxh = (int)(maxh / (ymult * mult));
					}
				}

				ds->mode = 1;
				cv = 2;

				dstratio = 1.0f * (cw * xmult) / (ch * ymult);

				width_aspect = cw;
				height_aspect = ch;

				//write_log(_T("(%dx%d) (%dx%d) ww=%d hh=%d w=%d h=%d m=%d\n"), cx, cy, cw, ch, currprefs.gfx_size.width, currprefs.gfx_size.height, maxw, maxh, mult);
				cx -= (maxw - cw) / 2;
				cw = maxw;
				cy -= (maxh - ch) / 2;
				ch = maxh;
			}

		} else if (scalemode == AUTOSCALE_MANUAL) {

			changed_prefs.gf[idx].gfx_filter_horiz_offset = currprefs.gf[idx].gfx_filter_horiz_offset = 0.0;
			changed_prefs.gf[idx].gfx_filter_vert_offset = currprefs.gf[idx].gfx_filter_vert_offset = 0.0;
			filter_horiz_offset = 0.0;
			filter_vert_offset = 0.0;

			get_custom_topedge (&cx, &cy, manualallzero || (currprefs.gfx_xcenter_pos < MANUAL_SCALE_MIN_RANGE && currprefs.gfx_ycenter_pos < MANUAL_SCALE_MIN_RANGE));
			//write_log (_T("%dx%d %dx%d\n"), cx, cy, currprefs.gfx_resolution, currprefs.gfx_vresolution);

			getmanualpos(monid, &cx, &cy, &cw, &ch);
			set_custom_limits(cw, ch, cx, cy);
			store_custom_limits(cw, ch, cx, cy);
			scl = true;

			//write_log (_T("%dx%d %dx%d %dx%d\n"), currprefs.gfx_xcenter_pos, currprefs.gfx_ycenter_pos, cx, cy, cw, ch);

			crealh = ch;
			cv = 1;

		} else if (scalemode == AUTOSCALE_CENTER) {

			cv = get_custom_limits(&cw, &ch, &cx, &cy, &crealh, &hres, &vres, -1);
			if (cv) {
				store_custom_limits(cw, ch, cx, cy);
			}

		} else if (scalemode == AUTOSCALE_RESIZE) {

			cv = get_custom_limits (&cw, &ch, &cx, &cy, &crealh, &hres, &vres, -1);
			if (cv) {
				set_custom_limits(cw, ch, cx, cy);
				store_custom_limits(cw, ch, cx, cy);
				scl = true;
			}

		} else {

			cv = get_custom_limits (&cw, &ch, &cx, &cy, &crealh, &hres, &vres, -1);
			if (cv) {
				set_custom_limits (cw, ch, cx, cy);
				store_custom_limits (cw, ch, cx, cy);
				scl = true;
			}

		}

		if (!scl) {
			set_custom_limits (0, 0, 0, 0);
		}
	
		if (!autoaspect_done) {
			doautoaspect = get_auto_aspect_ratio(monid, cw, ch, crealh, scalemode, &autoaspectratio, idx);
		}

		if (cv) {
			int diff;

			if (scalemode == AUTOSCALE_CENTER) {

				int scalex = ds->scale;
				int scaley = ds->scale;

				int ww = cw * scalex;
				int hh = ch * scaley;

				ds->outwidth = ds->dstwidth * scalex;
				ds->outheight = ds->dstheight * scaley;
				ds->xoffset += cx * scalex - (ds->outwidth - ww) / 2;
				ds->yoffset += cy * scaley - (ds->outheight - hh) / 2;

				goto cont;

			} else if (scalemode == AUTOSCALE_RESIZE && isfullscreen() == 0 && !currprefs.gf[idx].gfx_filteroverlay[0]) {

				static int lastresize = 0;
				static int lastdelay = 1;
				static int ocw, och, ocx, ocy, lcw, lch, lcx, lcy;
				int useold = 0;

				lastresize--;
				if (lastresize > 0) {
					if (cw != lcw || ch != lch || cx != lcx || cy != lcy) {
						lastresize = AUTORESIZE_FRAME_DELAY;
					}
					useold = 1;
				} else if (lastdelay == 0) {
					lastdelay = 2;
					useold = 1;
				} else if (lastdelay > 0) {
					lastdelay--;
					useold = 1;
					if (lastdelay == 0) {
						lastdelay = -1;
						useold = 0;
					}
				}

				lcw = cw;
				lch = ch;
				lcx = cx;
				lcy = cy;
				if (useold && !config_changed) {
					cw = ocw;
					ch = och;
					cx = ocx;
					cy = ocy;
				} else {
					ocw = cw;
					och = ch;
					ocx = cx;
					ocy = cy;
					lastresize = AUTORESIZE_FRAME_DELAY;
					lastdelay = 0;
				}
				float scalex = currprefs.gf[idx].gfx_filter_horiz_zoom_mult > 0 ? currprefs.gf[idx].gfx_filter_horiz_zoom_mult : 1.0f;
				float scaley = currprefs.gf[idx].gfx_filter_vert_zoom_mult > 0 ? currprefs.gf[idx].gfx_filter_vert_zoom_mult : 1.0f;

				float palntscratio = getpalntscratio(dstratio, aspect_type, palntscadjust);
				scaley = scaley * palntscratio / dstratio;

				if (doublescan2x > 0) {
					scalex *= 2.0f * doublescan2x;
				} else if (doublescan2x < 0) {
					scaley *= 2.0f * (-doublescan2x);
				}

				ds->outwidth = (int)(cw * ds->scale);
				ds->outheight = (int)(ch * ds->scale);
				ds->xoffset += cx * ds->scale;
				ds->yoffset += cy * ds->scale;

				int ww = (int)(ds->outwidth * scalex);
				int hh = (int)(ds->outheight * scaley);
				if (currprefs.gfx_xcenter_size > 0) {
					ww = currprefs.gfx_xcenter_size;
				}
				if (currprefs.gfx_ycenter_size > 0) {
					hh = currprefs.gfx_ycenter_size;
				}
				if (scalemode == oscalemode && !useold) {
					int oldwinw = gmc->gfx_size_win.width;
					int oldwinh = gmc->gfx_size_win.height;
					gmh->gfx_size_win.width = ww;
					gmh->gfx_size_win.height = hh;
					fixup_prefs_dimensions (&changed_prefs);
					if (oldwinw != gmh->gfx_size_win.width || oldwinh != gmh->gfx_size_win.height) {
						set_config_changed ();
						if (host.mode_changed)
							host.mode_changed();
					}
				}
				ds->xoffset += -(gmh->gfx_size_win.width - ww + 1) / 2;
				ds->yoffset += -(gmh->gfx_size_win.height - hh + 1) / 2;

				filteroffsetx = (float)-ds->xoffset / ds->scale;
				filteroffsety = (float)-ds->yoffset / ds->scale;

				diff = ds->outwidth;
				filterxmult = ((float)ds->dstwidth * ds->scale) / diff;
				diff = ds->outheight;
				filterymult = ((float)ds->dstheight * ds->scale) / diff;
				goto end;
			}

			ds->outwidth = cw * ds->scale;
			ds->outheight = ch * ds->scale;
			ds->xoffset = cx * ds->scale;
			ds->yoffset = cy * ds->scale;

			sizeoffset(ds, extraw, extrah);

			filteroffsetx = (float)-ds->xoffset / ds->scale;
			filteroffsety = (float)-ds->yoffset / ds->scale;

			bool aspect = false;

			int diffx, diffy;

			if (width_aspect > 0) {
				diffx = width_aspect;
			} else {
				diffx = ds->outwidth;
			}
			if (height_aspect > 0) {
				diffy = height_aspect;
			} else {
				diffy = ds->outheight;
			}

			if (get_aspect(monid, &dstratio, &srcratio, &xmult, &ymult, doautoaspect, autoaspectratio, aspect_type, filter_aspect)) {
				diff = diffx - (int)(diffx * xmult);
				sizeoffset(ds, diff, 0);
				filteroffsetx += -diff / 2;

				diff = diffy - (int)(diffy * ymult);
				sizeoffset(ds, 0, diff);
				filteroffsety += -diff / 2;
			}

			ds->xoffset += (int)(-filter_horiz_offset * aws);
			ds->yoffset += (int)(-filter_vert_offset * ahs);

			diff = ds->outwidth;
			filterxmult = ((float)ds->dstwidth * ds->scale) / diff;
			diff = ds->outheight;
			filterymult = ((float)ds->dstheight * ds->scale) / diff;

			goto end;
		}

	} else {

		int cw = avidinfo->drawbuffer.inwidth;
		int ch = avidinfo->drawbuffer.inheight;
		set_custom_limits(cw, ch, 0, 0);

		int dw = ds->dstwidth;
		int dh = ds->dstheight;

		ds->outwidth = dw;
		ds->outheight = dh;
		ds->xoffset = (ds->srcwidth - dw) / 2;
		ds->yoffset = (ds->srcheight - dh) / 2;

	}
cont:
	if (!filter_horiz_zoom_mult && !filter_vert_zoom_mult) {

		sizeoffset(ds, extraw, extrah);

		if (aspect_type) {
			float xm, ym, m;

			xm = (float)aws / ds->dstwidth;
			ym = (float)ahs / ds->dstheight;
			if (xm < ym)
				xm = ym;
			else
				ym = xm;
			xmult = ymult = xm;

			m = (float)(aws * ds->dstwidth) / (ahs * ds->dstheight);
			dstratio = dstratio * m;
		}

	}

	if (autoselect) {
		xmult *= autoselect;
		ymult *= autoselect;
		if (currprefs.gfx_vresolution == VRES_NONDOUBLE) {
			if (currprefs.gfx_resolution == RES_HIRES) {
				ymult *= 2;
			} else if (currprefs.gfx_resolution == RES_SUPERHIRES) {
				xmult /= 2;
			}
		} else {
			if (currprefs.gfx_resolution == RES_LORES) {
				xmult *= 2;
			} else if (currprefs.gfx_resolution == RES_SUPERHIRES) {
				xmult /= 2;
			}
		}
	}

	{
		float palntscratio = getpalntscratio(dstratio, aspect_type, palntscadjust);
		ymult = ymult * palntscratio / dstratio;
	}

	if (srcratio > dstratio) {
		ymult = ymult * srcratio / dstratio;
	} else {
		xmult = xmult * dstratio / srcratio;
	}

	if (xmult <= 0.01)
		xmult = (float)ds->dstwidth / aws;
	else
		xmult = xmult + xmult * filter_horiz_zoom / 2.0f;
	if (ymult <= 0.01)
		ymult = (float)ds->dstheight / ahs;
	else
		ymult = ymult + ymult * filter_vert_zoom / 2.0f;

	if (!filter_horiz_zoom_mult && !filter_vert_zoom_mult) {
		if (currprefs.ntscmode) {
			ymult /= 1.21f;
		}
	}

	ds->xoffset += (int)(-filter_horiz_offset * aws);
	ds->yoffset += (int)(-filter_vert_offset * ahs);

	xs = ds->dstwidth;
	if (xmult) {
		xs -= (int)(ds->dstwidth / xmult);
	}
	ys = ds->dstheight;
	if (ymult) {
		ys -= (int)(ds->dstheight / ymult);
	}
	sizeoffset(ds, xs, ys);

	filterxmult = xmult;
	filterymult = ymult;

	filteroffsetx = (float)-ds->xoffset / ds->scale;
	filteroffsety = (float)-ds->yoffset / ds->scale;

end:

	if (host.shader_rect && host.shader_rect(monid, &mrmx, &mrmy, &mrsx, &mrsy, ds->srcwidth, ds->srcheight)) {
		ds->xoffset += (int)mrsx;
		ds->yoffset += (int)mrsy;
		sizeoffset(ds, (int)mrmx, (int)mrmy);
	}

	check_custom_limits();



}

float filterrectmult(int v1, float v2, int dmode)
{
    float v = v1 / v2;
    int vv = (int)(v + 0.5f);
    if (v > 1.5f && vv * v2 <= v1 && vv * (v2 + vv - 1) >= v1) {
        return (float)vv;
    }
    if (!dmode) {
        return v;
    }
    if (v > 0.2f && v < 0.3f) {
        return 0.25f;
    }
    if (v > 0.4f && v < 0.6f) {
        return 0.5f;
    }
    return (float)(int)(v + 0.5f);
}


#endif
