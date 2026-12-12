// QV4 (Qt 6.12) escapes every "/" in RegExp.prototype.source, even one already escaped:
// /a\/b/.source is "a\\/b", so new RegExp(re.source) no longer matches. Undo the added backslash.
(function () {
    var d = Object.getOwnPropertyDescriptor(RegExp.prototype, "source");
    Object.defineProperty(RegExp.prototype, "source", {
        configurable: true,
        get: function () { return d.get.call(this).replace(/\\\//g, "/"); }
    });
})();
