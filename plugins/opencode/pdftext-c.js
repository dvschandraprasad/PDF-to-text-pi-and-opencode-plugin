// pdf_text: text + page images from a local PDF using the C tool pdftext-c.
// OpenCode v2 plugin port of the Pi extension pdftext-c.ts.
// Text: markdown with page markers, headings, tables and cleaned math ($$ equations).
// Images: page pictures (PNG) for figures, diagrams, and formulas/equations.
import { execFileSync } from "node:child_process";
import { existsSync, statSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, isAbsolute, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const HERE = dirname(fileURLToPath(import.meta.url));

function findBinary() {
  const fromEnv = process.env.PDFTEXT_C_BIN;
  if (fromEnv) return fromEnv;
  const candidates = [
    resolve(HERE, "..", "..", "bin", "pdftext"), // repo layout: plugins/opencode/../../bin/pdftext
    join(homedir(), "pdftext-c", "bin", "pdftext"), // common build location
  ];
  for (const candidate of candidates) {
    try {
      if (existsSync(candidate) && statSync(candidate).isFile()) return candidate;
    } catch {}
  }
  return candidates[0];
}

const BIN = findBinary();
const MAX_BUFFER = 128 * 1024 * 1024;

function resolvePdfPath(p, cwd) {
  if (isAbsolute(p)) return p;
  return resolve(cwd, p);
}

function expandPages(spec) {
  const nums = [];
  for (const token of spec.split(",")) {
    const t = token.trim();
    if (!t) continue;
    const m = /^(\d+)(?:\s*-\s*(\d+))?$/.exec(t);
    if (!m) throw new Error(`bad images page spec: ${t}`);
    const from = Number(m[1]);
    const to = m[2] !== undefined ? Number(m[2]) : from;
    for (let n = from; n <= to; n++) nums.push(n);
  }
  return nums;
}

function runExe(argv, cwd) {
  const out = execFileSync(BIN, argv, {
    encoding: "utf8",
    maxBuffer: MAX_BUFFER,
    cwd,
    stdio: ["ignore", "pipe", "pipe"],
  });
  return out.replace(/\r\n/g, "\n");
}

// Mirrors the Pi extension prepareArguments: accept path aliases and string booleans.
function normalizeArgs(raw) {
  const out = {};
  if (raw && typeof raw === "object" && !Array.isArray(raw)) {
    const candidate = raw.path ?? raw.filePath ?? raw.file ?? raw.file_path;
    if (typeof candidate === "string") out.path = candidate;
    if (typeof raw.pages === "string" && raw.pages.trim()) out.pages = raw.pages.trim();
    if (typeof raw.equations === "boolean") out.equations = raw.equations;
    else if (raw.equations === "true" || raw.equations === "1") out.equations = true;
    if (typeof raw.images === "string" && raw.images.trim()) out.images = raw.images.trim();
  }
  return out;
}

export default {
  id: "pdftext-c",
  setup(ctx) {
    return ctx.tool.transform((editor) => {
      editor.add({
        name: "pdf_text",
        description:
          "Extract text from a local PDF (offline, fast C extractor). Text output is markdown with page markers, " +
          "headings, tables and cleaned math (LaTeX commands, equations wrapped in $$ ... $$). " +
          'Add images ("4" or "3-4", max 8 pages) to get page pictures for figures, diagrams and LaTeX formulas/equations. ' +
          'Use pages like "1-3,7" to limit text. Set equations=true to get only formula lines.',
        input: {
          type: "object",
          properties: {
            path: { type: "string", description: "Path to the PDF file (relative or absolute)" },
            pages: { type: "string", description: 'Page selection for text, like "1-3,7". Omit for all pages.' },
            equations: { type: "boolean", description: "Return only formula/equation lines ($$ ... $$) instead of full text." },
            images: {
              type: "string",
              description:
                'Page selection like "4" or "3-4" to render page pictures (max 8 pages) for figures and formulas. When set and pages is absent, only images are returned.',
            },
          },
          required: ["path"],
        },
        async execute(rawArgs, context) {
          const args = normalizeArgs(rawArgs);
          const given = args.path;
          if (typeof given !== "string" || !given.trim()) {
            throw new Error('pdf_text needs {"path":"<file.pdf>"}.');
          }
          const cwd = context?.cwd || process.cwd();
          const p = resolvePdfPath(given.trim(), cwd);
          if (!existsSync(p) || !statSync(p).isFile()) {
            throw new Error(`pdf_text: file not found: ${p}`);
          }
          if (!existsSync(BIN)) {
            throw new Error(
              `pdf_text: extractor not found: ${BIN}. Run sh ~/pdftext-c/build.sh or set PDFTEXT_C_BIN.`,
            );
          }
          const pagesSpec = typeof args.pages === "string" && args.pages.trim() ? args.pages.trim() : undefined;
          const imagesSpec = typeof args.images === "string" && args.images.trim() ? args.images.trim() : undefined;
          const eq = args.equations === true;
          try {
            const content = [];
            let chars = 0;
            let images = 0;
            let textOut = null;
            if (pagesSpec || !imagesSpec || eq) {
              const argv = [p];
              if (eq) argv.push("--equations");
              if (pagesSpec) argv.push("--pages", pagesSpec);
              const text = runExe(argv, cwd);
              const out = text.endsWith("\n") ? text.slice(0, -1) : text;
              chars = out.length;
              textOut = out;
              content.push({ type: "text", text: out });
            }
            if (imagesSpec) {
              const wanted = expandPages(imagesSpec);
              if (wanted.length > 8) throw new Error(`too many pages to render: ${wanted.length} (max 8)`);
              const raw = runExe([p, "--images", imagesSpec], cwd);
              for (const line of raw.split("\n")) {
                if (!line.startsWith("IMAGE ")) continue;
                const m = /^IMAGE (\d+) (\d+) (.+)$/.exec(line);
                if (!m) continue;
                const pageNo = Number(m[1]);
                const b64 = m[3];
                content.push({ type: "text", text: `page ${pageNo} image` });
                content.push({
                  type: "file",
                  mime: "image/png",
                  filename: `page-${pageNo}.png`,
                  uri: `data:image/png;base64,${b64}`,
                });
                images++;
              }
              if (images === 0) throw new Error("no page images rendered");
            }
            const metadata = { chars, images, pages: pagesSpec ?? "all", path: p };
            if (imagesSpec) return { content, metadata };
            return { content: textOut ?? "", metadata };
          } catch (error) {
            const msg = (error?.stderr && String(error.stderr).trim()) || (error?.message ? String(error.message) : String(error));
            throw new Error(`pdf_text failed on ${p}: ${msg}`);
          }
        },
      });
    });
  },
};
