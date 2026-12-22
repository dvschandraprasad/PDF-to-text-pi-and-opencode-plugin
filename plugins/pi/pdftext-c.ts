// pdf_text: text + page images from a local PDF using the C tool pdftext-c.
// Text: markdown with page markers, headings, tables and LaTeX math ($$ equations).
// Images: page pictures (PNG) for figures, diagrams, and formulas/equations.
import { execFileSync } from "node:child_process";
import { existsSync, statSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, isAbsolute, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Type } from "typebox";

const HERE = dirname(fileURLToPath(import.meta.url));

function findBinary(): string {
  const fromEnv = process.env.PDFTEXT_C_BIN;
  if (fromEnv) return fromEnv;
  const candidates = [
    resolve(HERE, "..", "..", "bin", "pdftext"), // repo layout: plugins/pi/../../bin/pdftext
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

function resolvePdfPath(p: string, cwd: string): string {
  if (isAbsolute(p)) return p;
  return resolve(cwd, p);
}

function expandPages(spec: string): number[] {
  const nums: number[] = [];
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

function runExe(argv: string[], cwd: string): string {
  const out = execFileSync(BIN, argv, {
    encoding: "utf8",
    maxBuffer: MAX_BUFFER,
    cwd,
    stdio: ["ignore", "pipe", "pipe"],
  });
  return out.replace(/\r\n/g, "\n");
}

export default function (pi: any) {
  pi.registerTool({
    name: "pdf_text",
    label: "pdf_text",
    description:
      "Extract text from a local PDF (offline, fast C extractor). Text output is markdown with page markers, " +
      "headings, tables and cleaned math (LaTeX commands, equations wrapped in $$ ... $$). " +
      'Add images ("4" or "3-4", max 8 pages) to get page pictures for figures, diagrams and LaTeX formulas/equations. ' +
      'Use pages like "1-3,7" to limit text. Set equations=true to get only formula lines.',
    parameters: Type.Object({
      path: Type.String({ description: "Path to the PDF file (relative or absolute)" }),
      pages: Type.Optional(Type.String({ description: 'Page selection for text, like "1-3,7". Omit for all pages.' })),
      equations: Type.Optional(
        Type.Boolean({ description: "Return only formula/equation lines ($$ ... $$) instead of full text." }),
      ),
      images: Type.Optional(
        Type.String({
          description:
            'Page selection like "4" or "3-4" to render page pictures (max 8 pages) for figures and formulas. When set and pages is absent, only images are returned.',
        }),
      ),
    }),
    prepareArguments(raw: unknown): Record<string, unknown> {
      if (raw && typeof raw === "object" && !Array.isArray(raw)) {
        const obj = raw as Record<string, unknown>;
        const candidate = obj.path ?? obj.filePath ?? obj.file ?? obj.file_path;
        if (typeof candidate === "string") {
          const out: Record<string, unknown> = { path: candidate };
          if (typeof obj.pages === "string" && obj.pages.trim()) out.pages = obj.pages.trim();
          if (typeof obj.equations === "boolean") out.equations = obj.equations;
          else if (obj.equations === "true" || obj.equations === "1") out.equations = true;
          if (typeof obj.images === "string" && obj.images.trim()) out.images = obj.images.trim();
          return out;
        }
      }
      return {};
    },
    async execute(
      _id: string,
      args: { path?: string; pages?: string; images?: string; equations?: boolean },
      _signal: unknown,
      _onUpdate: unknown,
      ctx: { cwd?: string } | undefined,
    ) {
      const given = args?.path;
      if (typeof given !== "string" || !given.trim()) {
        return {
          content: [{ type: "text", text: 'pdf_text needs {"path":"<file.pdf>"}.' }],
          details: {},
          isError: true,
        };
      }
      const cwd = ctx?.cwd || process.cwd();
      const p = resolvePdfPath(given.trim(), cwd);
      if (!existsSync(p) || !statSync(p).isFile()) {
        return { content: [{ type: "text", text: `pdf_text: file not found: ${p}` }], details: {}, isError: true };
      }
      if (!existsSync(BIN)) {
        return {
          content: [
            {
              type: "text",
              text: `pdf_text: extractor not found: ${BIN}. Run sh ~/pdftext-c/build.sh or set PDFTEXT_C_BIN.`,
            },
          ],
          details: {},
          isError: true,
        };
      }
      const pagesSpec = typeof args?.pages === "string" && args.pages.trim() ? args.pages.trim() : undefined;
      const imagesSpec = typeof args?.images === "string" && args.images.trim() ? args.images.trim() : undefined;
      const eq = args?.equations === true;
      try {
        const content: Array<Record<string, unknown>> = [];
        let chars = 0;
        let images = 0;
        if (pagesSpec || !imagesSpec || eq) {
          const argv = [p];
          if (eq) argv.push("--equations");
          if (pagesSpec) argv.push("--pages", pagesSpec);
          const text = runExe(argv, cwd);
          const out = text.endsWith("\n") ? text.slice(0, -1) : text;
          chars = out.length;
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
            content.push({ type: "image", data: b64, mimeType: "image/png" });
            images++;
          }
          if (images === 0) throw new Error("no page images rendered");
        }
        return { content, details: { chars, images, pages: pagesSpec ?? "all", path: p } };
      } catch (error) {
        const e = error as { stderr?: string; message?: string };
        const msg = (e.stderr && String(e.stderr).trim()) || (e.message ? String(e.message) : String(error));
        return {
          content: [{ type: "text", text: `pdf_text failed on ${p}: ${msg}` }],
          details: {},
          isError: true,
        };
      }
    },
  });
}
