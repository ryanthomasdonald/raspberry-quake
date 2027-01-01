/*
 * video_web.c - the browser's video (Emscripten): video.h on WebGL2.
 *
 * (From Raspberry DOOM's web build.) The frame goes up as it is, 16 bits a
 * pixel (a colour and how it is lit: vid.h) in a one-channel texture; what
 * each of the 65536 looks like is a 256x256 texture, and a fragment shader
 * looks each pixel up in it. The picture is always 4:3
 * (Quake's 320x200 and 640x400 have tall pixels, as on a CRT): the largest
 * 4:3 box that fits the canvas, centred, at whole multiples of the mode's
 * own 4:3 size when the canvas allows (640x480 -> 640x480, 1280x960...;
 * the site sizes the canvas). Quake's video modes change the frame's size
 * (rv_resize: a new texture). Nothing here waits: the browser's frame
 * callback paces everything (requestAnimationFrame, the display's rate).
 *
 * The canvas is Module.canvas (the page passes it in). No true-colour
 * path, no stats overlay (rv_present32, rv_set_overlay: none here).
 */
#include "video.h"
#include <emscripten.h>
#include <stdlib.h>
#include <string.h>

static rv_config C;
static int ok;

EM_JS(int, web_gl_init, (int w, int h), {
    var canvas = Module['canvas'];
    if (!canvas)
        return -1;
    var gl = canvas.getContext('webgl2', {
        alpha: false, antialias: false, depth: false, stencil: false,
        preserveDrawingBuffer: false, powerPreference: 'high-performance'
    });
    if (!gl)
        return -2;
    var vs = '#version 300 es\n' +
        'out vec2 uv;\n' +
        'void main() {\n' +
        '  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n' +
        '  uv = vec2(p.x, 1.0 - p.y);\n' +
        '  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n' +
        '}\n';
    var fs = '#version 300 es\n' +
        'precision mediump float;\n' +
        'uniform mediump usampler2D img;\n' +
        'uniform sampler2D pal;\n' +
        'in vec2 uv;\n' +
        'out vec4 colour;\n' +
        'void main() {\n' +
        '  ivec2 size = textureSize(img, 0);\n' +
        '  ivec2 at = clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1);\n' +
        '  uint i = texelFetch(img, at, 0).r;\n' +
        '  colour = vec4(texelFetch(pal, ivec2(int(i & 255u), int(i >> 8)), 0).bgr, 1.0);\n' +
        '}\n';
    function shader(type, src) {
        var s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        if (!gl.getShaderParameter(s, gl.COMPILE_STATUS))
            console.error('rquake: shader: ' + gl.getShaderInfoLog(s));
        return s;
    }
    var prog = gl.createProgram();
    gl.attachShader(prog, shader(gl.VERTEX_SHADER, vs));
    gl.attachShader(prog, shader(gl.FRAGMENT_SHADER, fs));
    gl.linkProgram(prog);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
        console.error('rquake: link: ' + gl.getProgramInfoLog(prog));
        return -3;
    }
    gl.useProgram(prog);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);

    /* the frame's texture: made again when the mode changes size */
    function frameTexture(w, h) {
        var t = gl.createTexture();
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, t);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
        gl.texStorage2D(gl.TEXTURE_2D, 1, gl.R16UI, w, h);
        return t;
    }
    var img = frameTexture(w, h);
    var pal = gl.createTexture();
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, pal);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, 256, 256);
    gl.uniform1i(gl.getUniformLocation(prog, 'img'), 0);
    gl.uniform1i(gl.getUniformLocation(prog, 'pal'), 1);
    gl.bindVertexArray(gl.createVertexArray());
    var g = { gl: gl, w: w, h: h, img: img, frameTexture: frameTexture,
              pal: pal, devW: 0, devH: 0, tick: 0 };
    Module['rquakeGL'] = g;
    /* The canvas's size in real screen pixels: its box on screen times the
     * pixel ratio. A page may magnify it with CSS zoom (the portfolio
     * site does), which clientWidth leaves out and which Chromium's
     * device-pixel observer box gets wrong (no pixel ratio under zoom);
     * the on-screen box has both. Kept fresh by an observer for resizes,
     * and checked every 64 frames (a zoom change needn't resize it). */
    g.measure = function () {
        var rc = canvas.getBoundingClientRect();
        var dpr = window.devicePixelRatio || 1;
        g.devW = Math.round(rc.width * dpr);
        g.devH = Math.round(rc.height * dpr);
    };
    if (window.ResizeObserver) {
        g.observer = new ResizeObserver(function () { g.measure(); });
        g.observer.observe(canvas);
    }
    return 0;
});

/* (0xffRRGGBB in memory is blue first: the shader turns it round) */
EM_JS(void, web_gl_colours, (const uint32_t *colours), {
    var gl = Module['rquakeGL'].gl;
    gl.activeTexture(gl.TEXTURE1);
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 256, 256, gl.RGBA, gl.UNSIGNED_BYTE,
                     HEAPU8.subarray(colours, colours + 65536 * 4));
});

EM_JS(void, web_gl_present, (const uint16_t *src), {
    var g = Module['rquakeGL'];
    var gl = g.gl;
    var canvas = gl.canvas;
    /* the canvas's own pixels follow its size on the page */
    /* (a zoom or pixel-ratio change doesn't always resize the box: also
     * check now and then) */
    if (!g.devW || (++g.tick & 63) === 0)
        g.measure();
    var cw = Math.max(1, g.devW), ch = Math.max(1, g.devH);
    if (canvas.width !== cw || canvas.height !== ch) {
        canvas.width = cw;
        canvas.height = ch;
    }
    /* the largest 4:3 box, whole multiples of the mode's 4:3 size (lw x
     * lh: 640x480, or 320x240 for 320x200's tall pixels) when it fits */
    var bw, bh, lw = g.w, lh = Math.round(g.w * 3 / 4);
    var k = Math.floor(Math.min(cw / lw, ch / lh));
    if (k >= 1 && (k + 1) * lw > cw && (k + 1) * lh > ch &&
        (cw - k * lw) <= cw * 0.1 && (ch - k * lh) <= ch * 0.1) {
        bw = k * lw; bh = k * lh;
    } else if (cw * 3 > ch * 4) {
        bh = ch; bw = Math.round(ch * 4 / 3);
    } else {
        bw = cw; bh = Math.round(cw * 3 / 4);
    }
    gl.viewport(0, 0, cw, ch);
    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.viewport((cw - bw) >> 1, (ch - bh) >> 1, bw, bh);
    gl.activeTexture(gl.TEXTURE0);
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, g.w, g.h, gl.RED_INTEGER,
                     gl.UNSIGNED_SHORT, HEAPU16.subarray(src >> 1, (src >> 1) + g.w * g.h));
    gl.drawArrays(gl.TRIANGLES, 0, 3);
});

void rv_default_config(rv_config *cfg, int src_w, int src_h)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->src_w = src_w;
    cfg->src_h = src_h;
    cfg->fit = RS_FIT_ASPECT_4_3;
    cfg->vsync = 1;
}

int rv_init(const rv_config *cfg)
{
    C = *cfg;
    int r = web_gl_init(C.src_w, C.src_h);
    if (r != 0) {
        emscripten_log(EM_LOG_ERROR, "rquake: no WebGL2 (%d)", r);
        return -1;
    }
    ok = 1;
    return 0;
}

void rv_get_info(rv_info *i)
{
    memset(i, 0, sizeof(*i));
    int w = EM_ASM_INT({ return Module['canvas'] ? Module['canvas'].width : 0; });
    int h = EM_ASM_INT({ return Module['canvas'] ? Module['canvas'].height : 0; });
    i->phys_w = i->log_w = w;
    i->phys_h = i->log_h = h;
    i->refresh_hz = 60;
    i->refresh_mhz = 60000;
    i->img_w = w;
    i->img_h = h;
    i->scale_x = i->scale_y = 1;
    i->vsync = 1;
    strcpy(i->connector, "WebGL2");
    strcpy(i->monitor, "browser");
}

void rv_set_colours(const uint32_t *colours)
{
    if (ok)
        web_gl_colours(colours);
}

/* scale.c's threads (it isn't in this build): there is one core for it all */
int  rs_job_threads(void) { return 1; }
void rs_job_start(void (*fn)(int who), int threads) { (void)fn; (void)threads; }
void rs_job_finish(void) {}

void rv_present(const uint16_t *src)
{
    if (ok)
        web_gl_present(src);
}

/* Let the GL context and the observers go (the page closed the game). */
EM_JS(void, web_gl_release, (void), {
    var g = Module['rquakeGL'];
    if (!g)
        return;
    if (g.observer)
        g.observer.disconnect();
    var lose = g.gl.getExtension('WEBGL_lose_context');
    if (lose)
        lose.loseContext();
    if (document.pointerLockElement === g.gl.canvas)
        document.exitPointerLock();
    Module['rquakeGL'] = null;
});

/* Paused (the window minimized): give the mouse back. */
EM_JS(void, web_gl_pause, (int paused), {
    var g = Module['rquakeGL'];
    if (paused && g && document.pointerLockElement === g.gl.canvas)
        document.exitPointerLock();
});

EM_JS(void, web_gl_resize, (int w, int h), {
    var g = Module['rquakeGL'];
    if (!g)
        return;
    g.gl.deleteTexture(g.img);
    g.img = g.frameTexture(w, h);
    g.w = w;
    g.h = h;
});

int rv_resize(int src_w, int src_h, int fit)
{
    (void)fit;
    if (!ok)
        return -1;
    web_gl_resize(src_w, src_h);
    C.src_w = src_w;
    C.src_h = src_h;
    return 0;
}

void rv_set_vsync(int on) { (void)on; }   /* (the browser's frame rate) */

void rv_web_release(void) { web_gl_release(); }
void rv_web_pause(int paused) { web_gl_pause(paused); }

void rv_present32(const uint32_t *src) { (void)src; }
void rv_wait_ready(void) {}
void rv_shutdown(void)
{
    if (ok)
        web_gl_release();
    ok = 0;
}
void rv_set_overlay(const uint32_t *ov, int w, int h) { (void)ov; (void)w; (void)h; }

void rv_get_timing(rv_timing *t)
{
    memset(t, 0, sizeof(*t));
    t->bands = 1;
}
