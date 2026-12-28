import * as API from "../api/client.js";

function setTaskButton(button, current) {
    button.className = `h-7 w-7 rounded shadow-sm ${current
        ? "bg-emerald-500 border-emerald-500 text-white"
        : "border-gray-200 dark:border-gray-600 text-gray-400 dark:text-gray-500 hover:text-emerald-500"
    } flex items-center justify-center transition-all`;
    button.title = current ? "Current task" : "Set as current";
    button.dataset.taskCurrent = String(current);
    button.setAttribute("aria-pressed", String(current));
    button.firstElementChild.textContent = current ? "radio_button_checked" : "radio_button_unchecked";
}

export class TaskView {
    constructor(app) {
        this.app = app;
        const methods = [
            "groupTasksByPriority",
            "renderTasks",
            "renderCurrentTask",
            "renderTaskMarkdown",
            "convertMarkdownToHtml",
            "ensureCategoryColors",
            "updateTasksCategories",
        ];
        methods.forEach((name) => {
            app[name] = this[name].bind(app);
        });
    }

    groupTasksByPriority(tasks) {
        const grouped = new Map();

        (Array.isArray(tasks) ? tasks : []).forEach((task) => {
            // priority may be null
            const raw = typeof task?.priority?.name === "string" ? task.priority.name.trim() : "";

            const key = raw === "" ? "No urgency" : /^P\d+$/.test(raw) ? raw : "No urgency";

            if (!grouped.has(key)) grouped.set(key, []);
            grouped.get(key).push(task);
        });

        return new Map(
            [...grouped.entries()].sort(([a], [b]) => {
                if (a === "No urgency") return 1;
                if (b === "No urgency") return -1;
                return parseInt(a.slice(1), 10) - parseInt(b.slice(1), 10);
            }),
        );
    }

    invalidateCategoryColors() {
        this.app.categories = null;
        this.app.categoryColorMap = {};
    }

    async ensureCategoryColors() {
        if (this.categories || this.categoriesPending) return this.categoriesPending;
        this.categoriesPending = API.loadAnytypeTasksCategories().then((res) => {
            this.categories = res.ok ? res.categories : [];
            this.categories.forEach((category) => {
                if (!category?.name || !/^[a-z]+$/.test(category.color)) return;
                this.categoryColorMap[String(category.name).toLowerCase()] =
                    "var(--anytype-color-tag-" + category.color + ")";
            });
        }).catch(() => { this.categories = []; }).finally(() => { this.categoriesPending = null; });
        return this.categoriesPending;
    }

    async updateTasksCategories(rows) {
        const percentages = rows || await API.loadFocusCategoryPercentages(1);
        if (this.categories == null) this.ensureCategoryColors().then(() => this.updateTasksCategories(percentages));
        const known = new Map((this.categories || []).map((category) => [category.name, category]));
        for (const row of percentages) {
            if (!known.has(row.category)) known.set(row.category, { name: row.category, color: "blue" });
        }
        const categories = [...known.values()];
        const legend = document.getElementById("tasks-categories");
        if (!legend) return;

        legend.innerHTML = categories
            .map((cat) => {
                const percEntry = (percentages || []).find((p) => p.category === cat.name);
                const perc = percEntry ? percEntry.percentage : 0;

                return `
        <div class="flex items-center justify-between text-sm">
            <div class="flex items-center gap-2">
                <span
                    class="w-3 h-3 rounded-full"
                    style="background-color: var(--anytype-color-tag-${/^[a-z]+$/.test(cat.color) ? cat.color : "blue"});"
                ></span>
                <span class="text-gray-600 dark:text-gray-400">${this.escapeHtml(cat.name)}</span>
            </div>
            <span class="font-medium text-gray-900 dark:text-white">
                ${Number(perc).toFixed(2)}%
            </span>
        </div>
        `;
            })
            .join("");
    }

    renderTasks(tasks) {
        const container = document.getElementById("tasks-container");
        if (!container) return;
        container.innerHTML = "";
        this.taskButtons = new Map();
        this.currentTaskButton = null;

        const grouped = this.groupTasksByPriority(tasks);

        for (const [category, items] of grouped.entries()) {
            const section = document.createElement("div");
            section.className = "flex flex-col gap-2";

            const title = document.createElement("h1");
            title.className = "text-lg font-bold uppercase tracking-wide text-gray-800 dark:text-gray-100 pl-1";

            const categoryColor = items[0].category?.color;
            if (categoryColor) {
                title.style.color = `var(--anytype-color-tag-${categoryColor})`;
            }

            title.textContent = category;
            section.appendChild(title);

            const list = document.createElement("ul");
            list.className = "space-y-4 p-2";

            items.forEach((task) => {
                const done = !!task.done;
                if (task.category === null) {
                    task.category = { select: { name: "Uncategorized", color: "red" } };
                }

                const categoryName =
                    typeof task.category.select.name === "string" ? task.category.select.name.trim() : "";
                const categoryColor = task.category.select.color;

                const li = document.createElement("li");
                li.className = "flex flex-col gap-1 bg-white dark:bg-gray-800 shadow-sm rounded-lg px-3 py-2";
                li.dataset.taskId = task.id;

                const row = document.createElement("div");
                row.className = "flex items-center gap-2";

                const mark = document.createElement("span");
                mark.className = `font-mono text-xs ${
                    done ? "text-emerald-600 dark:text-emerald-400" : "text-gray-400 dark:text-gray-500"
                }`;
                mark.textContent = done ? "[x]" : "[ ]";

                const text = document.createElement("span");
                text.className = `text-sm font-medium ${
                    done ? "text-gray-400 dark:text-gray-500 line-through" : "text-gray-800 dark:text-white"
                }`;
                text.textContent = task.title || "(task)";

                const categoryChip = document.createElement("span");
                categoryChip.className = "px-2 py-0.5 rounded-full text-[10px] font-medium border whitespace-nowrap";
                if (categoryName) {
                    categoryChip.textContent = categoryName;
                    if (categoryColor) {
                        categoryChip.style.setProperty("--c", `var(--anytype-color-tag-${categoryColor})`);
                        categoryChip.classList.add(
                            "bg-[color:var(--c)]/15",
                            "dark:bg-[color:var(--c)]/20",
                            "border-[color:var(--c)]",
                        );
                        categoryChip.style.color = `var(--anytype-color-tag-${categoryColor})`;
                    } else {
                        categoryChip.classList.add(
                            "bg-gray-50",
                            "dark:bg-gray-700",
                            "border-gray-200",
                            "dark:border-gray-600",
                            "text-gray-600",
                            "dark:text-gray-300",
                        );
                    }
                } else {
                    categoryChip.textContent = "Uncategorized";
                    categoryChip.classList.add(
                        "bg-gray-50",
                        "dark:bg-gray-700",
                        "border-gray-200",
                        "dark:border-gray-600",
                        "text-gray-500",
                        "dark:text-gray-400",
                    );
                }

                const spacer = document.createElement("span");
                spacer.className = "flex-1";

                const currentBtn = document.createElement("button");
                currentBtn.type = "button";
                currentBtn.innerHTML = '<span class="material-symbols-outlined text-[16px]"></span>';
                currentBtn.dataset.taskId = task.id;
                setTaskButton(currentBtn, false);
                this.taskButtons.set(String(task.id), currentBtn);

                row.appendChild(mark);
                row.appendChild(text);
                row.appendChild(categoryChip);
                row.appendChild(spacer);
                row.appendChild(currentBtn);

                const debug = document.createElement("div");
                debug.className = "text-[10px] text-gray-500 dark:text-gray-400 flex flex-wrap gap-2";

                const allowedApps = (task.allowed_app_ids || []).filter(Boolean);
                const allowedTitles = (task.allowed_titles || []).filter(Boolean);

                const allowedChip = document.createElement("span");
                allowedChip.className =
                    "px-2 py-0.5 rounded bg-gray-50 dark:bg-gray-700 border border-gray-100 dark:border-gray-600";
                allowedChip.textContent = `Allowed apps: ${allowedApps.length ? allowedApps.join(", ") : "Any"}`;

                const titleChip = document.createElement("span");
                titleChip.className =
                    "px-2 py-0.5 rounded bg-gray-50 dark:bg-gray-700 border border-gray-100 dark:border-gray-600";
                titleChip.textContent = `Allowed titles: ${allowedTitles.length ? allowedTitles.join(", ") : "Any"}`;

                debug.appendChild(allowedChip);
                debug.appendChild(titleChip);

                li.appendChild(row);
                li.appendChild(debug);

                const priorityColor = task.priority?.color;
                if (priorityColor) {
                    li.style.setProperty("--p", `var(--anytype-color-tag-${priorityColor})`);
                    li.classList.add(
                        "bg-[color:var(--p)]/15",
                        "dark:bg-[color:var(--p)]/15",
                        "border-l-4",
                        "border-[color:var(--p)]",
                    );
                }

                list.appendChild(li);
            });

            section.appendChild(list);
            container.appendChild(section);
        }
    }

    renderCurrentTask(tasks) {
        const button = this.taskButtons?.get(this.currentTaskId);
        if (this.currentTaskButton !== button) {
            if (this.currentTaskButton) {
                setTaskButton(this.currentTaskButton, false);
                this.currentTaskButton.closest("li").querySelector(".task-markdown-container")?.remove();
            }
            if (button) setTaskButton(button, true);
            this.currentTaskButton = button;
        }
        const match = tasks.find((task) => String(task.id) === this.currentTaskId);
        if (button) this.renderTaskMarkdown(match, button.closest("li"));
        const label = document.getElementById("current-task");
        const saved = (this.liveSnapshot?.task_id || null) === this.currentTaskId && this.liveSnapshot?.task_title;
        if (label) label.textContent = "Current task: " + (match?.title || saved || (match ? "(task)" : "None"));
    }

    renderTaskMarkdown(task, taskElement) {
        taskElement.querySelector(".task-markdown-container")?.remove();
        if (!task?.markdown) return;

        const markdown = task.markdown;
        const match = markdown.match(/## TO-DO[\s\S]*$/);
        if (!match) return null;

        const parsedMarkdown = match[0]
            .replace(/^\s*-\s*\[x\].*\n?/gim, "")
            .replace(/\n{3,}/g, "\n\n")
            .trim();

        const html = this.convertMarkdownToHtml(parsedMarkdown);

        const markdownContainer = document.createElement("div");
        markdownContainer.className = "task-markdown-container mt-3 pt-3 border-t border-gray-100 dark:border-gray-700";
        markdownContainer.innerHTML = html;
        taskElement.appendChild(markdownContainer);
    }

    convertMarkdownToHtml(markdown) {
        let processedMarkdown = markdown
            .replace(/\\_/g, "_")
            .replace(/\\\*/g, "*")
            .replace(/\\`/g, "`")
            .replace(/\\\[/g, "[")
            .replace(/\\\]/g, "]")
            .replace(/\\\(/g, "(")
            .replace(/\\\)/g, ")")
            .replace(/\\{/g, "{")
            .replace(/\\}/g, "}")
            .replace(/\\#/g, "#")
            .replace(/\\\+/g, "+")
            .replace(/\\-/g, "-")
            .replace(/\\\./g, ".")
            .replace(/\\!/g, "!");

        let html = processedMarkdown.replace(/`([^`]+)`/g, (_, code) => {
            const unescapedCode = code.replace(/\\_/g, "_").replace(/\\\*/g, "*").replace(/\\`/g, "`");
            const escapedCode = this.escapeHtml(unescapedCode);
            return `<code class="bg-gray-100 dark:bg-gray-700 px-1 py-0.5 rounded text-sm font-mono">${escapedCode}</code>`;
        });

        html = html.replace(/```([\s\S]*?)```/g, (_, code) => {
            const unescapedCode = code.replace(/\\_/g, "_").replace(/\\\*/g, "*").replace(/\\`/g, "`");
            const escapedCode = this.escapeHtml(unescapedCode.trim());
            return `<pre class="bg-gray-50 dark:bg-gray-800 p-3 rounded-lg overflow-x-auto my-2"><code class="text-sm font-mono">${escapedCode}</code></pre>`;
        });

        // Markdown links: [label](href)
        // We tokenize links now (outside <pre>/<code>) and replace tokens with safe <a> tags at the end.
        // This keeps the existing escaping/parsing pipeline intact and avoids linking inside code blocks.
        const linkTokens = [];
        // Use private-use unicode sentinels to avoid collisions and to avoid being parsed by the emphasis regexes.
        const linkToken = (i) => `\uE000MDLINK${i}\uE001`;

        const unescapeInline = (value) =>
            String(value || "").replace(/\\([\\`*_{}\[\]()#+\-.!])/g, "$1");

        const sanitizeHref = (rawHref) => {
            const raw = unescapeInline(String(rawHref || "").trim());
            if (!raw) return null;

            // Support optional angle-bracket form: [x](<https://example.com>)
            const href = raw.replace(/^<|>$/g, "").trim();
            const url = href.split(/\s+/)[0];
            const lower = url.toLowerCase();

            // Disallow dangerous schemes
            if (lower.startsWith("javascript:") || lower.startsWith("data:") || lower.startsWith("vbscript:")) {
                return null;
            }

            // Allowlist: typical web links, in-app anytype links, anchors, and relative paths
            if (
                lower.startsWith("http://") ||
                lower.startsWith("https://") ||
                lower.startsWith("anytype://") ||
                lower.startsWith("mailto:") ||
                lower.startsWith("#") ||
                lower.startsWith("/") ||
                lower.startsWith("./") ||
                lower.startsWith("../")
            ) {
                return url;
            }

            return null;
        };

        const renderLinkHtml = (label, href) => {
            const safeLabel = this.escapeHtml(unescapeInline(label));
            const safeHref = this.escapeHtml(href);
            // Open in a new tab to avoid navigating the web UI away.
            return `<a class="underline text-emerald-700 dark:text-emerald-300 hover:text-emerald-800 dark:hover:text-emerald-200" href="${safeHref}" target="_blank" rel="noopener noreferrer">${safeLabel}</a>`;
        };

        const linkPattern = /\[([^\]\n]+?)\]\(([^)\n]+?)\)/g;
        const parts = html.split(/(<pre[\s\S]*?<\/pre>|<code[^>]*>[\s\S]*?<\/code>)/g);
        html = parts
            .map((part) => {
                if (!part) return part;
                if (part.startsWith("<pre") || part.startsWith("<code")) return part;

                return part.replace(linkPattern, (full, label, hrefRaw) => {
                    const href = sanitizeHref(hrefRaw);
                    if (!href) return full;

                    const token = linkToken(linkTokens.length);
                    linkTokens.push(renderLinkHtml(label, href));
                    return token;
                });
            })
            .join("");

        html = html.replace(/^### (.*$)/gm, (_, content) => {
            const processedContent = content.replace(
                /(?<!<\/?code[^>]*>)(?<!<\/?strong[^>]*>)(?<!<\/?em[^>]*>)[^<>]+/g,
                (text) => this.escapeHtml(text),
            );
            return `<h3 class="text-sm font-semibold text-gray-800 dark:text-gray-200 mt-3 mb-1">${processedContent}</h3>`;
        });

        html = html.replace(/^## (.*$)/gm, (_, content) => {
            const processedContent = content.replace(
                /(?<!<\/?code[^>]*>)(?<!<\/?strong[^>]*>)(?<!<\/?em[^>]*>)[^<>]+/g,
                (text) => this.escapeHtml(text),
            );
            return `<h2 class="text-base font-bold text-gray-900 dark:text-white mt-4 mb-2">${processedContent}</h2>`;
        });

        html = html.replace(/^# (.*$)/gm, (_, content) => {
            const processedContent = content.replace(
                /(?<!<\/?code[^>]*>)(?<!<\/?strong[^>]*>)(?<!<\/?em[^>]*>)[^<>]+/g,
                (text) => this.escapeHtml(text),
            );
            return `<h1 class="text-lg font-bold text-gray-900 dark:text-white mt-5 mb-3">${processedContent}</h1>`;
        });

        html = html.replace(/\*\*(.*?)\*\*|__(.*?)__/g, (match, p1, p2) => {
            const content = p1 || p2;
            if (match.includes("<code") || match.includes("</code>")) {
                return match;
            }
            const escapedContent = this.escapeHtml(content);
            return `<strong class="font-semibold">${escapedContent}</strong>`;
        });

        html = html.replace(/\*(.*?)\*|_(.*?)_/g, (match, p1, p2) => {
            const content = p1 || p2;
            if (match.includes("<code") || match.includes("</code>")) {
                return match;
            }
            const escapedContent = this.escapeHtml(content);
            return `<em class="italic">${escapedContent}</em>`;
        });

        html = html.replace(/^\s*[-*+] (\[[ x]\]\s*)?(.*$)/gm, (_, checkbox, content) => {
            let checkboxHtml = "";
            if (checkbox) {
                const isChecked = checkbox.includes("x");
                checkboxHtml = `<span class="pl-1 inline-flex items-center justify-center h-6 mr-3 font-mono text-sm ${
                    isChecked ? "text-emerald-600 font-semibold" : "text-gray-500"
                }">${isChecked ? "[✓]" : "[ ]"}</span>`;
            } else {
                checkboxHtml = '<span class="inline-flex items-center justify-center h-6 mr-3 text-gray-500">•</span>';
            }

            let contentHtml = content || "";
            if (contentHtml && !contentHtml.includes("<")) {
                const unescapedContent = contentHtml
                    .replace(/\\_/g, "_")
                    .replace(/\\\*/g, "*")
                    .replace(/\\`/g, "`")
                    .replace(/\\\[/g, "[")
                    .replace(/\\\]/g, "]");
                contentHtml = this.escapeHtml(unescapedContent.trim());
            }

            return `<li class="ml-4 pl-1 text-sm text-gray-700 dark:text-gray-300 flex items-start">${checkboxHtml}<span class="flex-1">${contentHtml}</span></li>`;
        });

        const lines = html.split("\n");
        let inList = false;
        let resultLines = [];

        for (let i = 0; i < lines.length; i++) {
            if (lines[i].startsWith("<li")) {
                if (!inList) {
                    resultLines.push('<ul class="list-disc pl-5 my-2 space-y-1">');
                    inList = true;
                }
                resultLines.push(lines[i]);
            } else {
                if (inList) {
                    resultLines.push("</ul>");
                    inList = false;
                }
                resultLines.push(lines[i]);
            }
        }

        if (inList) {
            resultLines.push("</ul>");
        }

        html = resultLines.join("\n");

        const finalLines = html.split("\n");
        const processedLines = [];
        let currentParagraph = [];

        for (let i = 0; i < finalLines.length; i++) {
            const line = finalLines[i].trim();

            if (!line) {
                if (currentParagraph.length > 0) {
                    const paragraphText = currentParagraph.join("\n");
                    if (!paragraphText.startsWith("<")) {
                        const unescapedText = paragraphText
                            .replace(/\\_/g, "_")
                            .replace(/\\\*/g, "*")
                            .replace(/\\`/g, "`");
                        const escapedText = this.escapeHtml(unescapedText);
                        processedLines.push(
                            `<p class="text-sm text-gray-700 dark:text-gray-300 my-2">${escapedText}</p>`,
                        );
                    } else {
                        processedLines.push(paragraphText);
                    }
                    currentParagraph = [];
                }
                continue;
            }

            if (line.startsWith("<")) {
                if (currentParagraph.length > 0) {
                    const paragraphText = currentParagraph.join("\n");
                    if (!paragraphText.startsWith("<")) {
                        const unescapedText = paragraphText
                            .replace(/\\_/g, "_")
                            .replace(/\\\*/g, "*")
                            .replace(/\\`/g, "`");
                        const escapedText = this.escapeHtml(unescapedText);
                        processedLines.push(
                            `<p class="text-sm text-gray-700 dark:text-gray-300 my-2">${escapedText}</p>`,
                        );
                    } else {
                        processedLines.push(paragraphText);
                    }
                    currentParagraph = [];
                }
                processedLines.push(line);
            } else {
                currentParagraph.push(line);
            }
        }

        if (currentParagraph.length > 0) {
            const paragraphText = currentParagraph.join("\n");
            if (!paragraphText.startsWith("<")) {
                const unescapedText = paragraphText.replace(/\\_/g, "_").replace(/\\\*/g, "*").replace(/\\`/g, "`");
                const escapedText = this.escapeHtml(unescapedText);
                processedLines.push(`<p class="text-sm text-gray-700 dark:text-gray-300 my-2">${escapedText}</p>`);
            } else {
                processedLines.push(paragraphText);
            }
        }

        const finalHtml = `
        <div class="task-markdown-content prose prose-sm max-w-none">
            ${processedLines.join("\n")}
        </div>
    `;

        let linkedHtml = finalHtml;
        for (let i = 0; i < linkTokens.length; i += 1) {
            linkedHtml = linkedHtml.replaceAll(linkToken(i), linkTokens[i]);
        }

        return linkedHtml;
    }
}
