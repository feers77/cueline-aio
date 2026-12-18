/* cueline_wave_gl.h -- the Cueline 3-band waveform, drawn by us on the GPU.
 *
 * This replaces the recolor path. The recolor takes the firmware's own waveform drawing and remaps
 * its three colours to the Cueline palette, which works and is what ships today, but it inherits
 * every property of the firmware's renderer -- including the one the user reported: at wide zoom
 * (levels 1 and 2) the waveform blinks. That was measured, not guessed: with the deck PAUSED, zero
 * of 17316 lit pixels changed across five frames in 200 ms, so neither the firmware's drawing nor
 * our mapping is unstable. The blinking is temporal aliasing inside the firmware's renderer, where
 * one screen column covers many samples and which sample wins changes as the wave scrolls. No
 * change to the recolor can fix that; only drawing the wave ourselves, from resolved columns, can.
 *
 * The algorithm is NOT invented here. It is ported from the CDJ-3000 mod in
 * Cueline v2.c -- look_3band (:1472-1482), bandh (:1189) and put_col's one-pixel
 * blend (:1273) -- which is itself the result of a long calibration against real CDJ-3000 output.
 * The comments there record why each weight is what it is, and they are reproduced below rather
 * than summarised, because the weights look arbitrary and are not:
 *
 *   low  x 1.2   mid x 0.75   high (h - 2) x 3
 *
 * The earlier RX3 weights (mid x0.6, high x1.2) left the orange a thin line inside the blue and the
 * highs a 1-2 px core on real PWV7 data; the 3000 shows the orange body about as wide as the blue
 * on kicks and the highs as big white spikes. The floor of 2 on the high band matters: without it,
 * most columns carry a high value of 1-2 and the result is a constant cream line across the whole
 * waveform.
 *
 * Band heights are INDEPENDENT, not shares of a total. Priority when they overlap is
 * high -> mid -> low, and the mid has two tones: dark orange where it sits inside the low envelope,
 * light orange where it reaches beyond it. That two-tone rule is rekordbox's own overlap behaviour
 * and is the detail that makes the waveform read as a real Pioneer one rather than three stacked
 * bars.
 *
 * STATUS: written, NOT yet verified on hardware. The board has no USB stick inserted as of this
 * commit, so there is no library, no track and nothing to draw. Every number below is traceable to
 * the reference implementation, but "traceable" is not "seen on the panel" -- do not treat this as
 * working until a capture confirms it.
 */

#ifndef CUELINE_WAVE_GL_H
#define CUELINE_WAVE_GL_H

/* ---------------------------------------------------------------------------------------------
 * Palette. Exactly the 3BAND night-mode colours from v2.c:1209-1212, which are the values the
 * CDJ-3000 itself uses, not an approximation of them.
 * --------------------------------------------------------------------------------------------- */
#define CUEGL_PALETTE \
"const vec3 W3L  = vec3(0.00000, 0.34118, 0.91765);\n"  /* #0057EA low  */ \
"const vec3 W3M  = vec3(0.75294, 0.39216, 0.00000);\n"  /* #C06400 mid, inside the low envelope */ \
"const vec3 W3M2 = vec3(0.99608, 0.60784, 0.15686);\n"  /* #FE9B28 mid, beyond the low envelope */ \
"const vec3 W3H  = vec3(0.96863, 0.92157, 0.83529);\n"  /* #F7EBD5 high */

/* ---------------------------------------------------------------------------------------------
 * The band -> height curve, from bandh() at v2.c:1189:
 *
 *     h = (f * 99) >> 6,  clamped to WAVE_H
 *
 * which is f * 1.546875 over the 5-bit band domain 0..31, reaching WAVE_H = 48 rows at f = 31.
 * Both of those constants cancel once the input is a fraction: 31 * 1.546875 / 48 = 1.0. So the
 * curve is simply "fraction of full scale, clamped", scaled by how much of the half-height a
 * full-scale band is allowed to use.
 *
 * Getting this wrong is easy and was gotten wrong once here: carrying the reference's 1.546875 and
 * a 255/31 conversion into a shader whose input is ALREADY a 0..1 fraction multiplies by 12.7, so
 * every band above 0.08 saturates and the whole waveform draws at full height.
 *
 * WAVE_AMP is a uniform rather than a constant because it is the one number here that is a
 * judgement call rather than a ported value, and it will want calibrating against the panel. The
 * reference's ratio is WAVE_H 48 inside HALF 92 = 0.522, which is the value to start from: a band
 * that reached the full half-height would leave no headroom for the peaks that make kicks read as
 * kicks.
 * --------------------------------------------------------------------------------------------- */
/* Starting values for the uniforms, all traceable to v2.c; see the note on the weights below for
 * why the mid in particular is expected to need raising against our PWV4-derived bands. */
#define CUEGL_AMP_DEFAULT 0.522f    /* WAVE_H 48 inside HALF 92 */
#define CUEGL_WLO_DEFAULT 1.2f      /* v2.c: udiv(lo * 6, 5)   */
#define CUEGL_WMI_DEFAULT 0.75f     /* v2.c: B3_MI, udiv(v*3,4) */
#define CUEGL_WHI_DEFAULT 3.0f      /* v2.c: B3_HI, (v - 2) * 3 */
#define CUEGL_BANDH \
"uniform float WAVE_AMP;\n" \
"float bandh(float f){\n" \
"  return min(f, 1.0) * WAVE_AMP;\n" \
"}\n"

/* ---------------------------------------------------------------------------------------------
 * look_3band, as a fragment-shader classifier.
 *
 * The reference walks d from the centre line outwards and writes the first colour whose band still
 * reaches d. A shader instead asks, for one pixel at distance d, which band reaches it -- the same
 * decision, evaluated per pixel instead of per column. Returns the colour and, via `lit`, whether
 * the pixel is part of the wave at all.
 *
 * Note the deliberate use of separate ifs in reverse priority order rather than a chained
 * if/else-if. This is NOT style: the PowerVR compiler on this board MISCOMPILES a chained
 * if/else-if/else-if in exactly this shape -- it took the third branch with r=g=b=0 and flooded the
 * whole waveform orange. That was confirmed twice, once with a build that false-coloured each
 * branch and once with a build that echoed the channel values. Do not "simplify" this back into a
 * chain.
 * --------------------------------------------------------------------------------------------- */
#define CUEGL_LOOK3BAND \
/* The three weights are uniforms, not constants, and that is a decision worth explaining.
 *
 * v2.c's values (1.2 / 0.75 / 3.0) were calibrated against PWV7, which carries a real per-column
 * value for each band. We do not have PWV7; our bands come from PWV4, and the two do not have the
 * same balance. Measured on the track this was developed against, PWV4 gives low p90 0.630 and
 * mid p90 0.323, a mid/low ratio of 0.51, where the PWV7 figures quoted in v2.c's own comment
 * (low p90 24, mid p90 16 of 31) give 0.67. Applying v2.c's weights unchanged therefore leaves the
 * mid thinner here than it is on a 3000 -- after weighting, mid lands at p90 0.242 against low's
 * 0.756, so the orange reads as a line inside the blue rather than a body.
 *
 * That is the exact symptom v2.c's comment records fixing when it raised the mid from x0.6 to
 * x0.75. Ours likely wants another step up, but how much is a judgement about how it looks on the
 * panel, and the panel is the only place that question can be answered. Uniforms so that answering
 * it is a parameter change rather than a rebuild.
 */ \
"uniform float WAVE_WLO;\n" \
"uniform float WAVE_WMI;\n" \
"uniform float WAVE_WHI;\n" \
"vec3 look_3band(float lo, float mi, float hi, float d, out float lit){\n" \
"  float hl = bandh(lo * WAVE_WLO);\n" \
"  float hm = bandh(mi * WAVE_WMI);\n" \
/* The 1..2 floor that most columns sit at would otherwise draw a constant cream line across the
 * whole waveform. The 2 is in the reference's 0..31 band domain, so as a fraction it is 2/31 --
 * NOT 2/255, which would be a floor eight times too low and would put the cream line back. */ \
"  float hiv = max(hi - (2.0/31.0), 0.0) * WAVE_WHI;\n" \
"  float hh = bandh(hiv);\n" \
/* a band that is exactly zero must not light its first pixel: the reference sets its height to -1 */ \
"  if(lo   <= 0.0) hl = -1.0;\n" \
"  if(mi   <= 0.0) hm = -1.0;\n" \
"  if(hiv  <= 0.0) hh = -1.0;\n" \
"  vec3 c = vec3(0.0);\n" \
"  lit = 0.0;\n" \
/* reverse priority order, separate ifs -- see the miscompile note above */ \
"  if(d <= hl){ c = W3L;  lit = 1.0; }\n" \
"  if(d <= hm){ c = (d <= hl) ? W3M : W3M2; lit = 1.0; }\n" \
"  if(d <= hh){ c = W3H;  lit = 1.0; }\n" \
"  return c;\n" \
"}\n"

/* ---------------------------------------------------------------------------------------------
 * One column of the wave, mirrored about the centre line, with the one-pixel blend that put_col
 * does at every colour change (v2.c:1273-1294, `mix(prev, raw, 8)` = 50/50). That blend is what
 * keeps the band edges from stair-stepping; without it the boundary between blue and orange reads
 * as a hard jagged line at this pixel density.
 *
 * Sampling: WAVE holds the resolved columns as a 1 x ncols RGBA8 texture, r=low g=mid b=high
 * a=peak, exactly what build_wave_cache.py writes into the .rxwc caches from PWV5's fine envelope
 * and PWV4's real band ratios. The columns are already resolved offline, which is the whole reason
 * this cannot alias the way the firmware's renderer does: one cache column is one screen column,
 * chosen once, not re-picked from many samples every frame.
 *
 * WAVE_POS is the playhead in detail columns -- the unit the firmware's own counter at
 * st_ui_playmode_wave + 0x0c already uses (~149.5/s), which is the same unit the cache is built in,
 * so there is no conversion and no accumulating rounding error.
 * --------------------------------------------------------------------------------------------- */
#define CUEGL_WAVECOL \
"uniform sampler2D WAVE;\n" \
"uniform float WAVE_POS;\n"    /* playhead, in detail columns */ \
"uniform float WAVE_SPAN;\n"   /* detail columns visible across the rect (the zoom level) */ \
"uniform float WAVE_NCOLS;\n"  /* columns in the cache, for clamping past the track ends */ \
"uniform vec4  WAVE_RECT;\n"   /* x, y, w, h in canvas coordinates */ \
"\n" \
"vec4 cueline_wave(vec2 canvas){\n" \
"  vec2 rel = canvas - WAVE_RECT.xy;\n" \
"  if(rel.x < 0.0 || rel.y < 0.0 || rel.x >= WAVE_RECT.z || rel.y >= WAVE_RECT.w)\n" \
"    return vec4(0.0);\n" \
"  float half_h = WAVE_RECT.w * 0.5;\n" \
"  float d = abs(rel.y - half_h) / half_h;\n"   /* 0 at the centre line, 1 at the edge */ \
"\n" \
/* the column under this pixel, and the one before it, so the 1px blend has something to blend */ \
"  float col  = WAVE_POS - WAVE_SPAN * 0.5 + (rel.x / WAVE_RECT.z) * WAVE_SPAN;\n" \
"  if(col < 0.0 || col >= WAVE_NCOLS) return vec4(0.0);\n" \
"  float u    = (floor(col) + 0.5) / WAVE_NCOLS;\n" \
"  vec4 s     = texture(WAVE, vec2(u, 0.5));\n" \
"\n" \
/* Here our data differs from the reference's, and pretending otherwise would show on the panel.
 *
 * v2.c feeds look_3band the real PWV7 3-band values, which are fine-grained: one value per detail
 * column, per band. We do not have that. The cache's three bands come from PWV4's colour preview,
 * which is only 1200 columns for the whole track -- about one value per 300 ms -- while the fine
 * amplitude envelope comes from PWV5 at ~150 columns/s and lands in `pk`. build_wave_cache.py says
 * so plainly: it takes "the fine envelope from PWV5 and the band *ratios* interpolated from PWV4".
 *
 * Feeding the interpolated band values straight in would draw a waveform whose heights step in
 * 300 ms blocks: the colour split would be right and the shape would be mush. So each band is
 * modulated by the fine envelope, which puts PWV5's detail into the heights while keeping PWV4's
 * band balance. Multiplied rather than renormalised to shares, because renormalising discards the
 * absolute band balance that makes a bass-heavy column read as bass-heavy.
 *
 * The cost of this is honest and should be remembered: band *crossovers* can only move as fast as
 * PWV4 does. A hi-hat that lands between two preview columns gets the neighbourhood's band
 * balance, not its own. The amplitude is right; the colour is approximate at the 300 ms scale.
 */ \
"  float env = s.a;\n" \
"  float lit;\n" \
"  vec3 c = look_3band(s.r * env, s.g * env, s.b * env, d, lit);\n" \
"  if(lit <= 0.0) return vec4(0.0);\n" \
"\n" \
/* put_col's blend: look one pixel further from the centre; where the colour there differs, this
 * pixel is a boundary and gets the 50/50 mix. Cheaper than the reference's running `prev`, and
 * identical in result because the classifier is a pure function of d. */ \
"  float dn = d + 1.0 / half_h;\n" \
"  float litn;\n" \
"  vec3 cn = look_3band(s.r * env, s.g * env, s.b * env, dn, litn);\n" \
"  if(litn > 0.0 && cn != c) c = mix(c, cn, 0.5);\n" \
"\n" \
"  return vec4(c, 1.0);\n" \
"}\n"

/* ---------------------------------------------------------------------------------------------
 * Playhead, beat grid and cue markers are deliberately NOT in this header. They are separate
 * layers composited over the wave, because that is what lets each one move at its own rate: the
 * wave only changes when the column window moves, while the playhead moves every frame. Folding
 * them into one shader would mean re-deciding every wave pixel to move a one-pixel line.
 * --------------------------------------------------------------------------------------------- */

#define CUEGL_WAVE_SHADER_PARTS \
    CUEGL_PALETTE CUEGL_BANDH CUEGL_LOOK3BAND CUEGL_WAVECOL

#endif /* CUELINE_WAVE_GL_H */
