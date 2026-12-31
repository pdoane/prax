// The page's script: it makes the view, and gives it a font, frames and the pointer.

import createPrax from "./embed_web.js";

const canvas = document.getElementById("view");
const count = document.getElementById("count");

const [prax, font] = await Promise.all([
    createPrax(),
    fetch("NotoSans.ttf").then(response => response.arrayBuffer()),
]);

// The view asks for a frame when it needs one, and the page draws at most one for each frame of the browser's.
let requested = false;
function requestFrame() {
    if (requested)
        return;
    requested = true;
    requestAnimationFrame(() => {
        requested = false;
        if (view.frame(canvas.id, canvas.clientWidth, canvas.clientHeight, devicePixelRatio))
            requestFrame();
        count.value = view.count;
    });
}

const view = new prax.EmbedView(requestFrame);
view.addFont(new Uint8Array(font));

for (const type of ["pointerdown", "pointermove", "pointerup", "pointercancel", "pointerleave"]) {
    canvas.addEventListener(type, event => {
        if (type === "pointerdown")
            canvas.setPointerCapture(event.pointerId);
        view.pointer(type, event.pointerType, event.pointerId, event.offsetX, event.offsetY);
        requestFrame();
    });
}
document.getElementById("reset").addEventListener("click", () => {
    view.count = 0;
    requestFrame();
});
new ResizeObserver(requestFrame).observe(canvas);
