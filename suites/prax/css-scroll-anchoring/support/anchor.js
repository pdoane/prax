// Fills each `.list` with rows numbered from 1 (`data-rows`, 12 by default), scrolls it by `data-scroll` pixels, and,
// two frames after load, so that the scroll has been laid out and an anchor chosen, runs the change that the page
// registers for it under its id in `changes`.
const changes = {};

function added(height) {
    const block = document.createElement("div");
    block.className = "added";
    if (height)
        block.style.height = height + "px";
    return block;
}

addEventListener("load", () => {
    for (const list of document.querySelectorAll(".list")) {
        const rows = Number(list.dataset.rows || 12);
        for (let i = 1; i <= rows; ++i) {
            const row = document.createElement("div");
            row.textContent = "Row " + i;
            list.appendChild(row);
        }
        if (list.dataset.scroll)
            list.scrollTop = Number(list.dataset.scroll);
    }
    requestAnimationFrame(() => requestAnimationFrame(() => {
        for (const list of document.querySelectorAll(".list")) {
            if (changes[list.id])
                changes[list.id](list);
        }
    }));
});
