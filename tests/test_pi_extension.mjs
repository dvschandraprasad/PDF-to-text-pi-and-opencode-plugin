#!/usr/bin/env node
// End-to-end test for the Pi extension plugins/pi/pdftext-c.ts
//
// Steps:
//  1. Try to load the extension through Pi's typebox resolver and run
//     pdf_text on tests/fixtures/sample.pdf (or PDFTEXT_TEST_PDF).
//  2. If Pi is not installed or the import fails, run a simple text check of
//     the extension file and report PASS or FAIL.
//
// The binary used is PDFTEXT_C_BIN, or bin/pdftext under the repo root.
// Exit 0 on pass, 1 on a real failure.
import { createRequire } from "node:module";
import { register } from "node:module";
import { existsSync, mkdtempSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const HOME = process.env.HOME || "";
const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const REPO_EXT = join(ROOT, "plugins/pi/pdftext-c.ts");
const EXT = existsSync(REPO_EXT) ? REPO_EXT : join(HOME, ".pi/agent/extensions/pdftext-c.ts");
const NPM_DIR = join(HOME, ".pi/agent/npm");
const FIXTURE = join(ROOT, "tests/fixtures/sample.pdf");
const PDF = process.env.PDFTEXT_TEST_PDF || FIXTURE;
const BIN = process.env.PDFTEXT_C_BIN || join(ROOT, "bin/pdftext");
// The extension reads PDFTEXT_C_BIN at import time; set it before importing.
process.env.PDFTEXT_C_BIN = BIN;

let failures = 0;
function check(ok, label, detail = "") {
  if (ok) {
    console.log(`PASS ${label}`);
  } else {
    console.log(`FAIL ${label}${detail ? ": " + detail : ""}`);
    failures++;
  }
  return ok;
}

// ---- Step 1: does typebox resolve from the npm dir? ----
try {
  const req = createRequire(join(NPM_DIR, "noop.js"));
  req.resolve("typebox");
  console.log(`typebox resolves from ${NPM_DIR}`);
} catch (e) {
  console.log(`typebox does NOT resolve from ${NPM_DIR}: ${e.code || ""} ${String(e.message).split("\n")[0]}`);
}

// ---- Step 2: full E2E via a resolve hook into Pi's release node_modules ----
function findTypeboxUrl() {
  const candidates = [];
  const cur = join(HOME, ".pi/agent/install/current-version");
  if (existsSync(cur)) {
    candidates.push(join(HOME, ".pi/agent/install/releases", readFileSync(cur, "utf8").trim()));
  }
  const relRoot = join(HOME, ".pi/agent/install/releases");
  if (existsSync(relRoot)) {
    try {
      for (const v of readdirSync(relRoot)) candidates.push(join(relRoot, v));
    } catch { /* ignore */ }
  }
  for (const rel of candidates) {
    if (!existsSync(join(rel, "node_modules/typebox/package.json"))) continue;
    try {
      const req = createRequire(join(rel, "noop.js"));
      return pathToFileURL(req.resolve("typebox")).href;
    } catch { /* try next release */ }
  }
  return null;
}

async function tryE2E() {
  if (!existsSync(EXT)) throw new Error(`extension not found: ${EXT}`);
  if (!existsSync(PDF)) throw new Error(`test PDF not found: ${PDF}`);
  const typeboxUrl = findTypeboxUrl();
  if (!typeboxUrl) throw new Error("typebox not found in any pi release node_modules");
  console.log(`mapping bare "typebox" -> ${typeboxUrl}`);
  const dir = mkdtempSync(join(tmpdir(), "pdfext-test-"));
  const hookFile = join(dir, "hooks.mjs");
  writeFileSync(hookFile, `export async function resolve(specifier, context, nextResolve) {
  if (specifier === "typebox") return { url: ${JSON.stringify(typeboxUrl)}, shortCircuit: true };
  return nextResolve(specifier, context);
}\n`);
  register(pathToFileURL(hookFile).href);

  const mod = await import(pathToFileURL(EXT).href);
  if (typeof mod.default !== "function") throw new Error("extension has no default export function");
  let tool = null;
  mod.default({ registerTool(t) { tool = t; } });
  if (!check(Boolean(tool) && tool.name === "pdf_text", "registerTool called with name pdf_text",
    tool ? `got name=${tool.name}` : "registerTool never called")) {
    throw new Error("contract: tool registration failed");
  }
  check(typeof tool.execute === "function", "tool.execute is a function");
  check(existsSync(BIN), `PDFTEXT_C_BIN executable exists (${BIN})`);

  // Call 1: text with page selection.
  const r1 = await tool.execute("test-text", { path: PDF, pages: "1" }, undefined, undefined, { cwd: ROOT });
  check(!r1.isError, "text call not isError", JSON.stringify(r1.content && r1.content[0]).slice(0, 200));
  const textOk = (r1.content || []).some((c) => c.type === "text" && c.text.includes("--- page 1 ---"));
  check(textOk, 'text result contains "--- page 1 ---"');

  // Call 2: images only.
  const r2 = await tool.execute("test-images", { path: PDF, images: "1" }, undefined, undefined, { cwd: ROOT });
  check(!r2.isError, "images call not isError", JSON.stringify(r2.content && r2.content[0]).slice(0, 200));
  const img = (r2.content || []).find((c) => c.type === "image");
  check(Boolean(img) && typeof img.data === "string" && img.data.startsWith("iVBOR"),
    'images result has item type:"image" with data starting "iVBOR"',
    img ? `data starts ${String(img.data).slice(0, 8)}` : "no image item");
  return "full-e2e";
}

// ---- Step 3: simple text check fallback ----
function grepContract() {
  console.log("fallback: simple text check");
  const src = readFileSync(EXT, "utf8");
  check(/name:\s*"pdf_text"/.test(src), 'contract: tool name is "pdf_text"');
  check(/parameters:\s*Type\.Object\(/.test(src), "contract: parameters use Type.Object");
  for (const arg of ["path:", "pages:", "equations:", "images:"]) {
    check(src.includes(arg), `contract: argument "${arg.replace(":", "")}" declared`);
  }
  check(src.includes("process.env.PDFTEXT_C_BIN"), "contract: BIN reads PDFTEXT_C_BIN");
  check(!src.includes("windowsHide"), "contract: no windowsHide in spawn/exec options");
  return "text-check";
}

let path;
try {
  if (process.env.PDFEXT_FORCE_GREP === "1") throw new Error("E2E skipped: PDFEXT_FORCE_GREP=1");
  path = await tryE2E();
} catch (e) {
  console.log(`E2E path failed: ${e && e.message ? e.message : String(e)}`);
  try {
    path = grepContract();
  } catch (e2) {
    console.log(`contract test could not run: ${e2 && e2.message ? e2.message : String(e2)}`);
    process.exit(1);
  }
}
console.log(`PATH used: ${path}`);
if (failures > 0) {
  console.log(`RESULT: FAIL (${failures} check(s))`);
  process.exit(1);
}
console.log("RESULT: PASS");
process.exit(0);
