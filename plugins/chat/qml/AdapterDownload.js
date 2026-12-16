.pragma library

// The share of the adapter download as " 35%" for the end of a line, or "" while
// the whole size is not known or no count of the received bytes came. One helper
// for the line of the chat panel and the settings page.
function share(whole, got) {
    return typeof whole === "number" && whole > 0 && typeof got === "number" ? " " + Math.max(0, Math.min(100, Math.floor(got * 100 / whole))) + "%" : "";
}
