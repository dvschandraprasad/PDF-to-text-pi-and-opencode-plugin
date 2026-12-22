#!/usr/bin/env node
// Standalone Node ESM test for the OpenCode pdf_text plugin.
//
// Loads plugins/opencode/pdftext-c.js with a small mock plugin context,
// captures the registered "pdf_text" tool, and runs the contract checks.
// The default test file is tests/fixtures/sample.pdf. Set PDFTEXT_TEST_PDF
// to use another PDF, PDFTEXT_C_BIN to point at the built binary, or
// PDFTEXT_PLUGIN_PATH to test another plugin file.
import { existsSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const PLUGIN_PATH = process.env.PDFTEXT_PLUGIN_PATH || join(ROOT, "plugins/opencode/pdftext-c.js");
const FIXTURE = join(ROOT, "tests/fixtures/sample.pdf");
const PDF = process.env.PDFTEXT_TEST_PDF || FIXTURE;
const USING_FIXTURE = PDF === FIXTURE;
const MISSING = join(ROOT, "tests/fixtures/definitely-missing.pdf");
const REL_PDF = relative(ROOT, PDF);
const NEEDS_MSG = 'pdf_text needs {"path":"<file.pdf>"}.';

let failures = 0;
function check(ok, label, detail = "") {
  if (ok) {
    console.log(`PASS ${label}`);
  } else {
    console.log(`FAIL ${label}${detail ? `: ${detail}` : ""}`);
    failures++;
  }
  return ok;
}
function info(label) {
  console.log(`INFO ${label}`);
}

// ---- mock ctx ----
function makeCtx() {
  const defs = [];
  const ctx = {
    tool: {
      transform(cb) {
        cb({ add: (d) => defs.push(d) });
        return { dispose() {} };
      },
    },
  };
  return { ctx, defs };
}

// ---- result normalization ----
function contentBlocksOf(r) {
  if (r == null) return [];
  if (typeof r.content === "string") return [{ type: "text", text: r.content }];
  if (Array.isArray(r.content)) return r.content;
  return [];
}
function contentTextOf(r) {
  return contentBlocksOf(r)
    .filter((b) => b && b.type === "text" && typeof b.text === "string")
    .map((b) => b.text)
    .join("\n");
}
async function callTool(def, input, context = { cwd: ROOT }) {
  try {
    const r = await def.execute(input, context);
    if (r && r.isError) {
      const t = contentTextOf(r);
      return { isError: true, message: t, text: t, blocks: contentBlocksOf(r), metadata: r.metadata };
    }
    return { isError: false, message: "", text: contentTextOf(r), blocks: contentBlocksOf(r), metadata: r && r.metadata };
  } catch (e) {
    const msg = e && e.message ? String(e.message) : String(e);
    return { isError: true, message: msg, text: "", blocks: [], metadata: undefined };
  }
}
function metaDetail(m) {
  return m ? `metadata=${JSON.stringify(m)}` : "no metadata";
}

// ---- load plugin ----
if (!existsSync(PLUGIN_PATH)) {
  console.log(`FAIL plugin file not found: ${PLUGIN_PATH}`);
  console.log("RESULT: FAIL (plugin not found)");
  process.exit(1);
}
if (!existsSync(PDF)) {
  console.log(`FAIL test PDF not found: ${PDF}`);
  console.log("Build tests/fixtures/sample.pdf or set PDFTEXT_TEST_PDF=<file.pdf>.");
  process.exit(1);
}
let mod;
try {
  mod = await import(pathToFileURL(PLUGIN_PATH).href);
} catch (e) {
  console.log(`FAIL plugin import failed: ${e && e.message ? e.message : String(e)}`);
  console.log("RESULT: FAIL (import)");
  process.exit(1);
}
const plugin = mod.default;
const setupFn = typeof plugin === "function" ? plugin : plugin && plugin.setup;
if (typeof setupFn !== "function") {
  console.log("FAIL plugin default export has no setup()");
  console.log("RESULT: FAIL (export)");
  process.exit(1);
}

// ---- register tool ----
const { ctx, defs } = makeCtx();
const setupResult = setupFn(ctx);
if (setupResult && typeof setupResult.then === "function") await setupResult;
const def = defs.find((d) => d && d.name === "pdf_text");
if (!check(Boolean(def), 'tool "pdf_text" registered via ctx.tool.transform')) {
  console.log("RESULT: FAIL (registration)");
  process.exit(1);
}
check(typeof def.execute === "function", "pdf_text.execute is a function");

// ---- cases ----

// 1. text pages
{
  const r = await callTool(def, { path: PDF, pages: "1" });
  check(!r.isError, "text pages: resolves without error", r.message);
  check(r.text.includes("--- page 1 ---"), 'text includes "--- page 1 ---"');
  if (USING_FIXTURE) {
    check(r.text.includes("# Sample PDF for pdf_text"), 'text includes "# Sample PDF for pdf_text"');
  }
  check(
    r.metadata && typeof r.metadata.chars === "number" && r.metadata.chars > 0,
    "text pages: metadata.chars > 0",
    metaDetail(r.metadata),
  );
  check(!r.text.endsWith("\n"), "text has no trailing newline");
}

// 2. relative path resolved against execute context cwd
{
  const r = await callTool(def, { path: REL_PDF, pages: "1" }, { cwd: ROOT });
  check(!r.isError, "relative path: resolves without error", r.message);
  check(r.text.includes("--- page 1 ---"), 'relative path text includes "--- page 1 ---"');
}

// 3. equations
{
  const r = await callTool(def, { path: PDF, equations: true });
  check(!r.isError, "equations: resolves without throwing", r.message);
  check(r.metadata && r.metadata.pages === "all", 'equations: metadata.pages === "all"', metaDetail(r.metadata));
  check(
    r.metadata && typeof r.metadata.chars === "number" && r.metadata.chars >= 0,
    "equations: metadata.chars >= 0",
    metaDetail(r.metadata),
  );
}

// 4. images
{
  const r = await callTool(def, { path: PDF, images: "1" });
  check(!r.isError, "images: resolves without error", r.message);
  const img = r.blocks.find(
    (b) =>
      b &&
      b.type === "file" &&
      b.mime === "image/png" &&
      typeof b.uri === "string" &&
      b.uri.startsWith("data:image/png;base64,iVBOR"),
  );
  check(
    Boolean(img),
    'images: file block with mime image/png and uri starting "data:image/png;base64,iVBOR"',
    img ? "" : `block types: ${r.blocks.map((b) => b && b.type).join(",") || "(none)"}`,
  );
  check(r.metadata && r.metadata.images === 1, "images: metadata.images === 1", metaDetail(r.metadata));
}

// 5. alias path key
{
  const r = await callTool(def, { filePath: PDF, pages: "1" });
  check(!r.isError, "alias filePath: resolves without error (extra keys allowed)", r.message);
  check(r.text.includes("--- page 1 ---"), 'alias text includes "--- page 1 ---"');
}

// 6. error: missing path
{
  const r = await callTool(def, {});
  check(
    r.isError && r.message.includes(NEEDS_MSG),
    `error: missing path rejects with '${NEEDS_MSG}'`,
    r.isError ? `got: ${r.message}` : "resolved instead of rejecting",
  );
}

// 7. error: nonexistent file
{
  const r = await callTool(def, { path: MISSING });
  check(
    r.isError && r.message.includes("pdf_text: file not found:"),
    "error: nonexistent file rejects with 'pdf_text: file not found:'",
    r.isError ? `got: ${r.message}` : "resolved instead of rejecting",
  );
}

// 8. error: bad images spec
{
  const r = await callTool(def, { path: PDF, images: "x" });
  check(
    r.isError && r.message.includes("bad images page spec: x"),
    "error: bad images spec rejects with 'bad images page spec: x'",
    r.isError ? `got: ${r.message}` : "resolved instead of rejecting",
  );
}

// 9. error: too many images pages
{
  const r = await callTool(def, { path: PDF, images: "1-9" });
  check(
    r.isError && r.message.includes("too many pages to render: 9 (max 8)"),
    "error: too many images pages rejects with 'too many pages to render: 9 (max 8)'",
    r.isError ? `got: ${r.message}` : "resolved instead of rejecting",
  );
}

// 10. text mode via omitted pages (whole document)
{
  const r = await callTool(def, { path: PDF });
  check(!r.isError, "pages omitted: resolves without error", r.message);
  check(
    r.metadata && r.metadata.chars > 50,
    "pages omitted: metadata.chars > 50",
    metaDetail(r.metadata),
  );
  if (USING_FIXTURE) {
    check(r.text.includes("--- page 2 ---"), 'full text includes "--- page 2 ---"');
  } else {
    info("custom PDF: page 2 marker check skipped");
  }
}

// ---- summary ----
if (failures > 0) {
  console.log(`RESULT: FAIL (${failures} check(s) failed)`);
  process.exit(1);
}
console.log("RESULT: PASS");
process.exit(0);
