/*
 * input_web.c - the browser's keyboard and mouse (Emscripten): input.h.
 *
 * The page's events become the same events evdev gives on the Pi: keys
 * by KeyboardEvent.code (the key's place, whatever the layout says it
 * prints) turned into Linux KEY_* codes, so doomkeys.c and the bindings
 * work unchanged; the mouse by Pointer Lock (a click on the canvas takes
 * it, Esc gives it back), its movement as relative motion.
 *
 * Keys are taken while the canvas has focus (it's made focusable and
 * focused on a click); the site decides when the game window is active.
 */
#include "input.h"
#include <emscripten.h>

#define QSIZE 256
static ri_event Q[QSIZE];
static int qhead, qtail;
static int mdx, mdy;            /* motion since the last poll, coalesced */
static int look_dx, look_dy;    /* and since the last ri_motion */

EMSCRIPTEN_KEEPALIVE
void rquake_web_event(int type, int code, int value, int dx, int dy)
{
    if (type == RI_MOUSE_MOTION) {
        mdx += dx;
        mdy += dy;
        look_dx += dx;
        look_dy += dy;
        return;
    }
    int next = (qtail + 1) % QSIZE;
    if (next == qhead)
        return;                 /* full: drop (a stalled page) */
    Q[qtail] = (ri_event){ (ri_type)type, code, value, 0, 0 };
    qtail = next;
}

EM_JS(void, web_input_init, (void), {
    var canvas = Module['canvas'];
    /* KeyboardEvent.code -> Linux KEY_* */
    var K = {
        Escape: 1, Digit1: 2, Digit2: 3, Digit3: 4, Digit4: 5, Digit5: 6,
        Digit6: 7, Digit7: 8, Digit8: 9, Digit9: 10, Digit0: 11, Minus: 12,
        Equal: 13, Backspace: 14, Tab: 15, KeyQ: 16, KeyW: 17, KeyE: 18,
        KeyR: 19, KeyT: 20, KeyY: 21, KeyU: 22, KeyI: 23, KeyO: 24, KeyP: 25,
        BracketLeft: 26, BracketRight: 27, Enter: 28, ControlLeft: 29,
        KeyA: 30, KeyS: 31, KeyD: 32, KeyF: 33, KeyG: 34, KeyH: 35, KeyJ: 36,
        KeyK: 37, KeyL: 38, Semicolon: 39, Quote: 40, Backquote: 41,
        ShiftLeft: 42, Backslash: 43, KeyZ: 44, KeyX: 45, KeyC: 46, KeyV: 47,
        KeyB: 48, KeyN: 49, KeyM: 50, Comma: 51, Period: 52, Slash: 53,
        ShiftRight: 54, NumpadMultiply: 55, AltLeft: 56, Space: 57,
        CapsLock: 58, F1: 59, F2: 60, F3: 61, F4: 62, F5: 63, F6: 64, F7: 65,
        F8: 66, F9: 67, F10: 68, Numpad7: 71, Numpad8: 72, Numpad9: 73,
        NumpadSubtract: 74, Numpad4: 75, Numpad5: 76, Numpad6: 77,
        NumpadAdd: 78, Numpad1: 79, Numpad2: 80, Numpad3: 81, Numpad0: 82,
        NumpadDecimal: 83, F11: 87, F12: 88, NumpadEnter: 96,
        ControlRight: 97, NumpadDivide: 98, AltRight: 100, Home: 102,
        ArrowUp: 103, PageUp: 104, ArrowLeft: 105, ArrowRight: 106, End: 107,
        ArrowDown: 108, PageDown: 109, Insert: 110, Delete: 111, Pause: 119
    };
    var ev = Module['_rquake_web_event'];
    canvas.tabIndex = 0;
    canvas.style.outline = 'none';
    function key(e, down) {
        var c = K[e.code];
        if (c === undefined)
            return;
        /* Esc while the pointer is locked only unlocks it (the browser's
         * rule); the game still sees the press */
        ev(down ? (e.repeat ? 3 : 1) : 2, c, down ? 1 : 0, 0, 0);
        e.preventDefault();
    }
    canvas.addEventListener('keydown', function (e) { key(e, true); });
    canvas.addEventListener('keyup', function (e) { key(e, false); });
    /* a key held when focus goes: let it go, or it sticks */
    canvas.addEventListener('blur', function () {
        for (var n in K) ev(2, K[n], 0, 0, 0);
    });
    var B = [0x110, 0x112, 0x111];      /* BTN_LEFT, MIDDLE, RIGHT */
    canvas.addEventListener('mousedown', function (e) {
        canvas.focus();
        if (document.pointerLockElement !== canvas && canvas.requestPointerLock) {
            canvas.requestPointerLock();
            return;                     /* the click that locks isn't a shot */
        }
        if (B[e.button] !== undefined) ev(4, B[e.button], 1, 0, 0);
        e.preventDefault();
    });
    canvas.addEventListener('mouseup', function (e) {
        if (document.pointerLockElement === canvas && B[e.button] !== undefined)
            ev(4, B[e.button], 0, 0, 0);
    });
    canvas.addEventListener('mousemove', function (e) {
        if (document.pointerLockElement === canvas)
            ev(5, 0, 0, e.movementX | 0, e.movementY | 0);
    });
    canvas.addEventListener('wheel', function (e) {
        if (document.pointerLockElement === canvas) {
            ev(6, 0, e.deltaY < 0 ? 1 : -1, 0, 0);
            e.preventDefault();
        }
    }, { passive: false });
    canvas.addEventListener('contextmenu', function (e) { e.preventDefault(); });
});

int ri_init(void)
{
    web_input_init();
    return 0;
}

int ri_poll(ri_event *ev)
{
    if (mdx || mdy) {
        *ev = (ri_event){ RI_MOUSE_MOTION, 0, 0, mdx, mdy };
        mdx = mdy = 0;
        return 1;
    }
    if (qhead == qtail)
        return 0;
    *ev = Q[qhead];
    qhead = (qhead + 1) % QSIZE;
    return 1;
}

/* (as it came: the browser joins the mouse's reports once a frame itself) */
void ri_motion(float *dx, float *dy)
{
    *dx = look_dx;
    *dy = look_dy;
    look_dx = look_dy = 0;
}

int ri_mouse_hz(void) { return 0; }
int ri_device_count(void) { return 1; }
void ri_shutdown(void) {}
