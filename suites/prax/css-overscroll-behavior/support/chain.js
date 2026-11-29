// Scrolls each inner scroller of the page to its end, as far down and across as it goes, so that a wheel turned over
// it finds it at its scroll boundary. A scroller whose origin is at the right scrolls across by negative offsets.
for (const inner of document.querySelectorAll(".inner")) {
    inner.scrollTo(100000, 100000);
    if (inner.scrollLeft === 0)
        inner.scrollLeft = -100000;
}
