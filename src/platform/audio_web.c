/*
 * audio_web.c - the browser's sound output (Emscripten): audio.h's
 * device half. The mixer (mixer.c) is the Pi's, unchanged.
 *
 * Without SharedArrayBuffer (it needs headers a plain host can't give)
 * an AudioWorklet can't call into the game, so the page feeds it: a
 * timer on the page mixes, a little ahead of the audio clock (LATENCY),
 * and posts each block to the worklet, which plays them in turn. The
 * AudioContext runs at the mixer's own 44.1 kHz, so there's no
 * resampling here; the browser does any the device needs.
 *
 * Browsers start sound only after the user's first click or key press:
 * until then the mixer is run in real time with nothing heard, so a
 * sound started earlier ends when it would have.
 *
 * Module.rquakeAudio reports the worklet's numbers (frames played, peak
 * level, underruns): the tests read them.
 */
#include "audio.h"
#include <emscripten.h>
#include <stdint.h>

#define MAX_BLOCK 8192          /* frames: the most mixed at once */
static int16_t mixbuf[MAX_BLOCK * 2];
static int underruns;

EMSCRIPTEN_KEEPALIVE
int16_t *rquake_web_audio_mix(int frames)
{
    if (frames > MAX_BLOCK)
        frames = MAX_BLOCK;
    ra_mix(mixbuf, frames);
    return mixbuf;
}

EMSCRIPTEN_KEEPALIVE
void rquake_web_audio_underruns(int n) { underruns = n; }

EM_JS(int, web_audio_init, (int rate), {
    var AC = window.AudioContext || window.webkitAudioContext;
    if (!AC || !window.AudioWorkletNode)
        return -1;
    var ctx;
    try {
        ctx = new AC({ sampleRate: rate, latencyHint: 'interactive' });
    } catch (e) {
        return -2;
    }
    var LATENCY = 0.06;                 /* seconds mixed ahead */
    var A = { ctx: ctx, node: null, sent: 0, lastT: performance.now(),
              frames: 0, peak: 0, underruns: 0 };
    Module['rquakeAudio'] = A;

    /* the worklet: plays posted blocks back to back */
    var src = `
class RquakeOut extends AudioWorkletProcessor {
  constructor() {
    super();
    this.q = []; this.pos = 0; this.frames = 0; this.peak = 0;
    this.under = 0; this.started = false; this.tick = 0;
    this.port.onmessage = (e) => { this.q.push(e.data); this.started = true; };
  }
  process(inputs, outputs) {
    const L = outputs[0][0], R = outputs[0][1] || outputs[0][0];
    let i = 0;
    while (i < L.length) {
      const b = this.q[0];
      if (!b) {
        if (this.started) this.under++;
        for (; i < L.length; i++) { L[i] = 0; R[i] = 0; }
        break;
      }
      const n = Math.min(L.length - i, b.l.length - this.pos);
      for (let k = 0; k < n; k++) {
        const l = b.l[this.pos + k], r = b.r[this.pos + k];
        L[i + k] = l; R[i + k] = r;
        const a = l < 0 ? -l : l; if (a > this.peak) this.peak = a;
      }
      i += n; this.pos += n;
      if (this.pos >= b.l.length) { this.q.shift(); this.pos = 0; }
    }
    this.frames += L.length;
    if (++this.tick >= 100) {
      this.tick = 0;
      this.port.postMessage({ frames: this.frames, peak: this.peak, under: this.under });
      this.peak = 0;
    }
    return true;
  }
}
registerProcessor('rquake-out', RquakeOut);
`;
    var url = URL.createObjectURL(new Blob([src], { type: 'application/javascript' }));
    ctx.audioWorklet.addModule(url).then(function () {
        var node = new AudioWorkletNode(ctx, 'rquake-out',
            { numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2] });
        node.port.onmessage = function (e) {
            A.frames = e.data.frames;
            A.peak = Math.max(A.peak * 0.5, e.data.peak);
            if (e.data.under !== A.underruns) {
                A.underruns = e.data.under;
                Module['_rquake_web_audio_underruns'](e.data.under);
            }
        };
        node.connect(ctx.destination);
        A.node = node;
        A.sent = 0;
    }).catch(function (e) {
        console.warn('rquake: no audio worklet: ' + e);
    });

    /* sound starts with the user's first gesture (the browsers' rule) */
    function resume() {
        if (ctx.state !== 'running' && !A.paused)
            ctx.resume();
    }
    A.resume = resume;
    ['pointerdown', 'keydown', 'touchstart'].forEach(function (t) {
        window.addEventListener(t, resume, { capture: true });
    });

    var mix = Module['_rquake_web_audio_mix'];
    function pump() {
        var now = performance.now();
        if (A.paused) {                 /* the window minimized: all still */
            A.lastT = now;
            return;
        }
        if (ctx.state === 'running' && A.node) {
            var t = ctx.currentTime;
            var played = Math.floor(t * rate);
            if (A.sent < played)        /* fell behind (a stall): catch up */
                A.sent = played;
            var n = Math.floor((t + LATENCY) * rate) - A.sent;
            if (n >= 128) {
                if (n > 8192) n = 8192;
                var p = mix(n) >> 1;    /* int16 index */
                var l = new Float32Array(n), r = new Float32Array(n);
                for (var k = 0; k < n; k++) {
                    l[k] = HEAP16[p + k * 2] / 32768;
                    r[k] = HEAP16[p + k * 2 + 1] / 32768;
                }
                A.node.port.postMessage({ l: l, r: r }, [l.buffer, r.buffer]);
                A.sent += n;
            }
            A.lastT = now;
        } else {
            /* not heard yet: keep the sounds moving in real time */
            var due = Math.floor((now - A.lastT) * rate / 1000);
            while (due >= 128) {
                var m = Math.min(due, 8192);
                mix(m);
                due -= m;
                A.lastT += m * 1000 / rate;
            }
        }
    }
    A.timer = setInterval(pump, 10);
    A.pump = pump;
    return 0;
});

EM_JS(void, web_audio_shutdown, (void), {
    var A = Module['rquakeAudio'];
    if (!A)
        return;
    clearInterval(A.timer);
    ['pointerdown', 'keydown', 'touchstart'].forEach(function (t) {
        window.removeEventListener(t, A.resume, { capture: true });
    });
    if (A.node)
        A.node.disconnect();
    A.ctx.close();
    Module['rquakeAudio'] = null;
});

int ra_init(void)
{
    ra_mixer_reset();
    return web_audio_init(RA_OUT_RATE) == 0 ? 0 : -1;
}

void ra_shutdown(void) { web_audio_shutdown(); }
int ra_underruns(void) { return underruns; }

/* The window minimized (1) or back (0): the sound stops and resumes. */
EM_JS(void, web_audio_pause, (int paused), {
    var A = Module['rquakeAudio'];
    if (!A)
        return;
    A.paused = !!paused;
    if (paused)
        A.ctx.suspend();
    else
        A.ctx.resume();
});

void ra_web_pause(int paused) { web_audio_pause(paused); }
