# Prism (vendored)

Version 1.30.0, https://github.com/PrismJS/prism, tag `v1.30.0`, commit
`76dde18a575831c91491895193f56081ac08b0c5`. MIT licence, `LICENSE` here is the
one of the tag.

Kept as shipped, unchanged: `components/prism-<name>.min.js` of the tag
(`prism-markdown.js`, not minified: QJSEngine warns about the minified one,
`qt.qml.usedbeforedeclared`, at every run), the
core and the grammars of C, C++, JavaScript, TypeScript, Python, Rust, Go,
Java, Bash, JSON, YAML, markup (HTML, XML), CSS, SQL, Markdown, Diff and QML,
with what each one requires (`components.json` of the tag): `clike` for C, Go
and Java and, through them, C++ and JavaScript; JavaScript for TypeScript and
QML; markup for Markdown. Nothing else of the tag is here.

`v4-source.js` is ours, not Prism's. QJSEngine (QV4) writes `\/` of a regular
expression as `\\/` in `RegExp.prototype.source`, and Prism makes new regular
expressions of the source of its own, so without the file a `//` comment is
taken for an operator. It runs before the core, and only does anything where
`/\//.source` is not `\/`: an engine without the fault would get the `[\\/]` of
prism-c spoiled.

QJSEngine has no lookbehind, no `\p{...}` and no flag `s`: a grammar that uses
one is left without colour, not an error. On the 145 inputs of
`test/markup` of highlight.js the output of QJSEngine with `v4-source.js` is
the same as that of node, but for two of markup with names that are not ASCII.

The files are Qt resources of the Markdown library of the plugins
(`plugins/common/markdown/CMakeLists.txt`) and are run in the order of
`PRISM_FILES` in `plugins/common/markdown/highlight/code_highlighter.cpp`.

Update: take the files of the new tag, add the ones that its `components.json`
requires, replace the files here, change the version, the commit and the year
above and in `THIRD_PARTY_LICENSES`, run `chat_highlight_test`.
