// Parse math before Markdown consumes backslashes or emphasis inside TeX.
// Backticks and fenced code are already isolated by markdown-it.
const delimiters = [["$$", "$$"], ["\\[", "\\]"], ["\\(", "\\)"], ["$", "$"]];
function mathRule(state, silent) {
    const { src, pos, posMax } = state;
    const pair = delimiters.find(([open]) => src.startsWith(open, pos));
    if (!pair) return false;
    const [open, close] = pair;
    const start = pos + open.length;
    if (open === "$" && /\s/.test(src[start])) return false;
    let end = src.indexOf(close, start);
    while (end >= 0 && end < posMax && src[end - 1] === "\\") {
        let previous = end - 1;
        while (previous >= start && src[previous] === "\\") previous--;
        if ((end - previous - 1) % 2 === 0) break;
        end = src.indexOf(close, end + 1);
    }
    if (end <= start || end + close.length > posMax) return false;
    if (open === "$" && (/\s/.test(src[end - 1]) || /\d/.test(src[end + 1]) ||
        src.slice(start, end).includes("\n"))) return false;
    if (!silent) {
        const token = state.push("math", "span", 0);
        token.content = src.slice(start, end);
        token.block = open === "$$" || open === "\\[";
    }
    state.pos = end + close.length;
    return true;
}

function formula(tex, displayMode) {
    if (!window.katex || tex.length > 8000) return;
    try {
        return window.katex.renderToString(tex, {
            displayMode, trust: false, maxExpand: 500, maxSize: 12, strict: "ignore",
        });
    } catch { /* Incomplete or unsupported TeX stays readable as text. */ }
}

// Keep untrusted Markdown local. Only clicked HTTP(S) links navigate.
// Images and arbitrary HTML are disabled, including in math and code.
const markdown = window.markdownit?.({ html: false, linkify: true });
if (markdown) {
    markdown.validateLink = url => /^https?:\/\//i.test(url);
    markdown.renderer.rules.image = (tokens, i) => markdown.utils.escapeHtml(tokens[i].content);
    markdown.inline.ruler.before("escape", "math", mathRule);
    markdown.renderer.rules.math = (tokens, i) => {
        const { content, block } = tokens[i];
        return formula(content, block) ?? markdown.utils.escapeHtml(content);
    };
}

function formatCode(code, copy) {
    const pre = code.parentNode;
    const text = code.textContent;
    const language = code.className.match(/(?:^|\s)language-([^\s]+)/)?.[1].toLowerCase() || "";
    if (language === "math" || language === "katex") {
        const html = formula(text, true);
        if (html) {
            const equation = document.createElement("div");
            equation.innerHTML = html;
            pre.replaceWith(equation);
            return;
        }
    }
    const syntax = language && window.hljs?.getLanguage(language);
    if (syntax && text.length <= 32000) {
        try {
            code.innerHTML = window.hljs.highlight(text, { language, ignoreIllegals: true }).value;
        } catch { /* Fall back to the already escaped source code. */ }
    }
    const panel = document.createElement("div");
    panel.className = "ai-code";
    const header = document.createElement("div");
    header.textContent = syntax?.name || language.slice(0, 40) || "Code";
    copy(header, text, "Copy code");
    pre.replaceWith(panel);
    panel.append(header, pre);
}

export function renderReply(node, text, copy) {
    if (!markdown) {
        node.textContent = text;
        return;
    }
    const template = document.createElement("template");
    template.innerHTML = markdown.render(text);
    const draft = template.content;
    for (const link of draft.querySelectorAll("a")) {
        link.target = "_blank";
        link.rel = "noopener noreferrer";
    }
    for (const code of draft.querySelectorAll("pre > code")) formatCode(code, copy);
    // A later delimiter can change an earlier block. Keep unchanged blocks in place.
    let current = node.firstChild;
    while (current && current.isEqualNode(draft.firstChild)) {
        current = current.nextSibling;
        draft.firstChild.remove();
    }
    while (current) {
        const next = current.nextSibling;
        current.remove();
        current = next;
    }
    node.append(draft);
}
