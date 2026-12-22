import assert from "node:assert/strict";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { bundleCjs } from "./helpers/build.ts";
import { cssAsText } from "./helpers/css-text.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type StylesheetEntry = typeof import("../packages/settings-ui/src/stylesheet.ts");

let scratch: string;
let stylesheet: StylesheetEntry;
before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-styles-"));
    const bundle = await bundleCjs({
        entry: resolve(import.meta.dirname, "../packages/settings-ui/src/stylesheet.ts"),
        outDir: scratch,
        plugins: [cssAsText],
    });
    stylesheet = require(bundle) as StylesheetEntry;
});
after(() => fs.rmSync(scratch, { recursive: true, force: true }));

interface Rule {
    selectors: string[];
    body: string;
}

/** The style rules of a stylesheet, looking into @media and @supports; keyframes and font faces are skipped. */
function rules(css: string): Rule[] {
    const found: Rule[] = [];
    const walk = (text: string): void => {
        let i = 0;
        while (i < text.length) {
            const open = text.indexOf("{", i);
            if (open < 0) {
                break;
            }
            const prelude = text.slice(i, open).trim();
            let depth = 1;
            let j = open + 1;
            while (depth > 0 && j < text.length) {
                if (text[j] === "{") {
                    depth++;
                }
                if (text[j] === "}") {
                    depth--;
                }
                j++;
            }
            const body = text.slice(open + 1, j - 1);
            if (/^@(?:media|supports)/.test(prelude)) {
                walk(body);
            }
            else if (!prelude.startsWith("@")) {
                found.push({
                    selectors: prelude.split(/,(?![^(]*\))/).map(s => s.trim()),
                    body,
                });
            }
            i = j;
        }
    };
    walk(css.replaceAll(/\/\*[\s\S]*?\*\//g, ""));
    return found;
}

function read(file: string): string {
    const pkgBase = file.startsWith("core/")
        ? "../packages/renderer/src"
        : "../packages/settings-ui/src";
    return fs.readFileSync(resolve(import.meta.dirname, pkgBase, file), "utf8");
}
const selectorsOf = (file: string) => rules(read(file)).flatMap(rule => rule.selectors);

void test("CloverNT's rules are not in a cascade layer, which QQ's unlayered reset would beat", () => {
    assert.ok(!/@layer\b/.test(stylesheet.css));
});

void test("tokens are declared without specificity, so any rule of a theme overrides them", () => {
    const declaring = rules(stylesheet.css).filter(rule => /--clovernt-[\w-]+\s*:/.test(rule.body));
    assert.ok(declaring.length >= 2);
    for (const rule of declaring) {
        for (const selector of rule.selectors) {
            assert.match(selector, /^:where\([^)]*\)$/, selector);
        }
    }
});

void test("every CloverNT token a rule uses is declared", () => {
    const declared = new Set([
        ...stylesheet.css.matchAll(/(--clovernt-[\w-]+)\s*:/g),
    ].map(m => m[1]));
    const used = new Set([
        ...stylesheet.css.matchAll(/var\((--clovernt-[\w-]+)/g),
    ].map(m => m[1]));
    assert.deepEqual([...used].filter(name => !declared.has(name)), []);
    for (const name of [
        "--clovernt-radius-card",
        "--clovernt-card-padding",
        "--clovernt-text-body",
        "--clovernt-ok-bg",
    ]) {
        assert.ok(declared.has(name), name);
    }
});

void test("only integration.css and the About page style QQ's own elements", () => {
    const files = [
        "core/styles/tokens.css",
        "core/styles/components.css",
        "core/styles/toast.css",
        "settings/styles/host.css",
        "settings/styles/panel.css",
        "settings/styles/overview.css",
        "settings/styles/plugins.css",
        "settings/styles/fonts.css",
    ];
    const tokenScopes = new Set([":where(:root)", ":where(body)", ":where(body[q-theme=\"dark\"])"]);
    for (const file of files) {
        const foreign = selectorsOf(file).filter(s => !s.includes("clovernt") && !tokenScopes.has(s));
        assert.deepEqual(foreign, [], file);
    }
    const qqFacing = /\.q-[\w-]+|\.nav-item|\.nav-bar|\[data-clovernt-hidden\]|\[hidden\]/;
    assert.deepEqual(selectorsOf("settings/styles/integration.css").filter(s => !qqFacing.test(s)), []);
    for (const file of [...files, "settings/styles/integration.css", "about/about.css"]) {
        assert.ok(stylesheet.css.includes(read(file)), `${file} is in the stylesheet`);
    }
});

function noopDispose(): void {
}

void test("injectCoreStyles and injectStyles delegate to dom.injectStyle and upgrade in-place", () => {
    const calls: Array<{ kind: string; id?: string; len: number }> = [];
    let currentCss = "";
    const fakeDom = {
        injectStyle(cssText: string, options?: { id?: string }) {
            currentCss = cssText;
            calls.push({ kind: "inject", id: options?.id, len: cssText.length });
            const handle = Object.assign(() => {}, {
                update(nextCss: string) {
                    currentCss = nextCss;
                    calls.push({ kind: "update", len: nextCss.length });
                },
                element: null,
            });
            return handle;
        },
        observe: () => noopDispose,
    };

    stylesheet.injectCoreStyles(fakeDom);
    assert.equal(calls.length, 1);
    assert.equal(calls[0].kind, "inject");
    assert.equal(currentCss, stylesheet.coreCss);

    stylesheet.injectStyles(fakeDom);
    assert.equal(calls.length, 2);
    assert.equal(calls[1].kind, "update");
    assert.equal(currentCss, stylesheet.css);
});
