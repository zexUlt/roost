// The spans of a text that Prism finds, for CodeHighlighter (code_highlighter.cpp).
// Called as Spans(code, language): a flat array [start, length, kind, ...] in
// UTF-16 units, parents before their children, so that a child over-paints its
// parent; null for a language without a grammar. `kind` is ETokenKind of
// code_highlighter.hpp; the two lists are kept in step by hand. -1 when the
// grammar threw.
(function () {
    var COMMENT = 0, KEYWORD = 1, STRING = 2, NUMBER = 3, DELETED = 4, INSERTED = 5;
    var KINDS = {
        "comment": COMMENT, "prolog": COMMENT, "doctype": COMMENT, "cdata": COMMENT, "shebang": COMMENT,
        "keyword": KEYWORD, "atrule": KEYWORD, "important": KEYWORD, "tag": KEYWORD, "selector": KEYWORD,
        "null": KEYWORD, "title": KEYWORD, "list": KEYWORD, "hr": KEYWORD, "blockquote": KEYWORD, "coord": KEYWORD,
        "string": STRING, "char": STRING, "attr-value": STRING, "regex": STRING, "url": STRING,
        "template-string": STRING, "code": STRING, "code-snippet": STRING,
        "number": NUMBER, "boolean": NUMBER, "constant": NUMBER, "symbol": NUMBER,
        "deleted": DELETED, "inserted": INSERTED
    };
    // The names of fences that Prism has no alias for.
    var ALIASES = {
        "c++": "cpp", "cc": "cpp", "cxx": "cpp", "hpp": "cpp", "h": "c", "golang": "go", "rs": "rust",
        "zsh": "bash", "jsonc": "json", "patch": "diff"
    };
    var own = Object.prototype.hasOwnProperty;

    function kindOf(token) {
        var names = [token.type];
        if (token.alias) names = names.concat(token.alias);
        for (var i = 0; i < names.length; i++)
            if (own.call(KINDS, names[i])) return KINDS[names[i]];
        return -1;
    }

    function walk(tokens, pos, out) {
        for (var i = 0; i < tokens.length; i++) {
            var token = tokens[i];
            if (typeof token === "string") {
                pos += token.length;
                continue;
            }
            var kind = kindOf(token);
            if (kind >= 0) out.push(pos, token.length, kind);
            var content = token.content;
            if (Array.isArray(content)) walk(content, pos, out);
            else if (content && typeof content === "object") walk([content], pos, out);
            pos += token.length;
        }
    }

    return function Spans(code, language) {
        if (own.call(ALIASES, language)) language = ALIASES[language];
        // Own properties only: Prism.languages also has extend, insertBefore and the Object ones.
        if (!own.call(Prism.languages, language)) return null;
        var grammar = Prism.languages[language];
        if (typeof grammar !== "object") return null;
        var out = [];
        try {
            walk(Prism.tokenize(code, grammar), 0, out);
        } catch (e) {
            return -1;
        }
        return out;
    };
})()
