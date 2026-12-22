# PDF to Text

A small, fast tool that turns a PDF file into clean text. It works offline after the first build. It can also show PDF pages as pictures.

This project includes plugins for two coding agents:

- **OpenCode** plugin: `plugins/opencode/pdftext-c.js`
- **Pi Coding Agent** extension: `plugins/pi/pdftext-c.ts`

Both use the same built program at `bin/pdftext`. You build it once.

## What it does

- Reads text from local PDF files.
- Adds page markers, headings, and simple tables.
- Can show PDF pages as pictures. Use this for figures, diagrams, and formulas in images.
- Can return only equation-like lines.
- Works fully offline after you build it.
- Runs fast and uses little memory.

## What is in this folder

```text
.
├── README.md                     This file
├── LICENSE                       License (AGPL-3.0)
├── .gitignore                    Files Git should ignore
├── build.sh                      Builds the program
├── src/                          Source code for the PDF reader
├── scripts/
│   └── fetch_mupdf.sh            Downloads and builds the page-picture library
├── vendor/
│   └── zlib/                     Small compression library (zlib license)
├── plugins/
│   ├── opencode/pdftext-c.js     Plugin for OpenCode
│   └── pi/pdftext-c.ts           Extension for Pi Coding Agent
├── tests/
│   ├── fixtures/sample.pdf       Small test PDF
│   ├── test_opencode_plugin.mjs  Tests the OpenCode plugin
│   └── test_pi_extension.mjs     Tests the Pi extension
├── tools/                        Benchmarks and helper scripts
└── bench/README.md               How to add your own test PDFs
```

## What you need

- A Linux computer.
- `gcc`, `make`, `curl`, and `tar` to build the program.
- Internet access once, to download the page-picture library (MuPDF).
- Optional: the `pdftotext` and `pdfinfo` commands for the benchmark scripts.
- Optional: Node.js 22 or newer to run the plugin tests.
- Optional: OpenCode v2 or Pi Coding Agent to use the plugins.

If `gcc`, `make`, `curl`, or `tar` is missing, install it with your system package manager. For example, on Arch Linux:

```bash
sudo pacman -S gcc make curl tar
```

## Build guide

Run these commands in the project folder:

```bash
sh scripts/fetch_mupdf.sh
sh build.sh
./bin/pdftext --selftest
```

What happens:

1. `fetch_mupdf.sh` downloads the page-picture library (MuPDF 1.26.3) and builds it.
   - You need this step only once.
   - It needs internet access.
   - It checks the download with a SHA-256 sum.
2. `build.sh` builds the program at `bin/pdftext`.
3. `--selftest` runs the built-in checks. It must print `PASSED: 0 failures`.

The build needs `bin/` and `build/` for output. Git ignores these folders.

If you see "MuPDF static libs not found", run `sh scripts/fetch_mupdf.sh` first. If the build fails, check that `gcc`, `make`, `curl`, and `tar` are installed.

## Use it in a terminal

```bash
# Save all text to a file
./bin/pdftext book.pdf > book.txt

# Print text only from pages 1 to 3 and page 7
./bin/pdftext book.pdf --pages 1-3,7

# Show only equation-like lines
./bin/pdftext book.pdf --equations

# Render page 4 as a picture
./bin/pdftext book.pdf --images 4 > page4.txt
```

| Option | What it does |
| --- | --- |
| `--pages 1-3,7` | Read only these pages. |
| `--equations` | Print only lines that look like formulas. |
| `--raw` | Print plain text before cleanup. |
| `--images 1-3,7` | Render these pages as pictures. |
| `--scale N` | Set the size of the rendered page pictures. Default: 1.5. |
| `--selftest` | Run the built-in checks. |
| `--version` | Print the version. |

Text goes to normal output. Status messages go to errors. A result of 0 means success. A result of 1 means a problem, such as a PDF with no text.

The terminal command prints page pictures as encoded image data. The OpenCode and Pi plugins show the pictures directly.

## Setup guide for OpenCode

Follow these steps in order.

### Step 1: Put the project in your home folder

The easy path is `~/pdftext-c`. The plugin looks there by default.

```bash
git clone <URL-of-this-repo> ~/pdftext-c
cd ~/pdftext-c
```

Replace `<URL-of-this-repo>` with the GitHub address of this project.

### Step 2: Build the program

```bash
sh scripts/fetch_mupdf.sh
sh build.sh
./bin/pdftext --selftest
```

See the Build guide above for details.

### Step 3: Copy the OpenCode plugin

```bash
mkdir -p ~/.config/opencode/plugins
cp plugins/opencode/pdftext-c.js ~/.config/opencode/plugins/
```

OpenCode loads every `.js` file in `~/.config/opencode/plugins/` on start.

### Step 4: Tell OpenCode where the program is

- If the project is at `~/pdftext-c`, the plugin finds `~/pdftext-c/bin/pdftext` by itself.
- If the project is in another folder, set the path before you start OpenCode:

  ```bash
  export PDFTEXT_C_BIN=/full/path/to/pdftext-c/bin/pdftext
  ```

  Then start OpenCode from that same terminal.

### Step 5: Reload OpenCode and check the plugin

```bash
opencode reload
opencode plugin list
```

`opencode plugin list` must show a line with `pdftext-c`, like this:

```text
pdftext-c             local    /home/you/.config/opencode/plugins/pdftext-c.js
```

### Step 6: Use it in OpenCode

Ask OpenCode to read a PDF, for example:

```text
Use pdf_text to read /home/you/book.pdf
```

You can also ask it to show pages as pictures: "Use pdf_text with images 1-2 on `/home/you/book.pdf`."

To remove the OpenCode plugin:

```bash
rm ~/.config/opencode/plugins/pdftext-c.js
opencode reload
```

## Setup guide for Pi Coding Agent

Follow these steps in order.

### Step 1: Put the project in your home folder

The easy path is `~/pdftext-c`. The extension looks there by default.

```bash
git clone <URL-of-this-repo> ~/pdftext-c
cd ~/pdftext-c
```

### Step 2: Build the program

```bash
sh scripts/fetch_mupdf.sh
sh build.sh
./bin/pdftext --selftest
```

See the Build guide above for details.

### Step 3: Copy the Pi extension

Pi calls its plugins "extensions". Pi loads every `.ts` file in `~/.pi/agent/extensions/`.

```bash
mkdir -p ~/.pi/agent/extensions
cp plugins/pi/pdftext-c.ts ~/.pi/agent/extensions/
```

You do not need to edit Pi settings.

### Step 4: Tell Pi where the program is

- If the project is at `~/pdftext-c`, the extension finds `~/pdftext-c/bin/pdftext` by itself.
- If the project is in another folder, set the path before you start Pi:

  ```bash
  export PDFTEXT_C_BIN=/full/path/to/pdftext-c/bin/pdftext
  ```

  Then start Pi from that same terminal.

### Step 5: Restart Pi

Close Pi and open it again. If Pi is open, you can also run `/reload` inside Pi.

### Step 6: Use it in Pi

Ask Pi to read a PDF, for example:

```text
Use pdf_text to read /home/you/book.pdf
```

You can also ask it to show pages as pictures: "Use pdf_text with images 1-2 on `/home/you/book.pdf`."

To remove the Pi extension:

```bash
rm ~/.pi/agent/extensions/pdftext-c.ts
```

Then restart Pi.

## What the plugins accept

Both plugins accept the same inputs.

| Input | Required | What it does |
| --- | --- | --- |
| `path` | Yes | Path to the PDF file. Can be full or relative to the current folder. |
| `pages` | No | Text pages to read, for example `"1-3,7"`. Leave it out to read all pages. |
| `equations` | No | Set to `true` to return only equation-like lines. |
| `images` | No | Pages to show as pictures, for example `"4"` or `"3-4"`. Limit: 8 pages per call. |

If you set `images` and leave out `pages`, the tool returns only page pictures. If you set `pages` too, it returns text and pictures.

## Test it

```bash
./bin/pdftext --selftest
node tests/test_opencode_plugin.mjs
node tests/test_pi_extension.mjs
```

The tests use `tests/fixtures/sample.pdf`. You can test another PDF with:

```bash
PDFTEXT_TEST_PDF=/path/to/file.pdf node tests/test_opencode_plugin.mjs
PDFTEXT_TEST_PDF=/path/to/file.pdf node tests/test_pi_extension.mjs
```

If `bin/pdftext` is in another folder, set `PDFTEXT_C_BIN=/path/to/bin/pdftext`.

The Pi test needs a local Pi install to load the extension. If Pi is not installed, the test runs a simple text check instead.

## Accuracy and limits

- On large test PDFs, the words match standard `pdftotext` at 99.6% to 99.8%.
- Scanned PDF pages have no text inside the file. Text mode cannot read them. Use the page pictures with an AI that can read images instead.
- The `--equations` option is a rough helper. It can return lines that are not real equations. It is not a math reader.
- Page pictures are full pictures of the pages. The plugins allow up to 8 pages per call.
- Some PDFs with unusual fonts or strong encryption may fail. PDFs locked with a modern password cannot be opened.
- The tool does not use the network after the build.

## License

This project uses the AGPL-3.0 license. See `LICENSE`. Page pictures use MuPDF, also AGPL-3.0. The bundled zlib files use the zlib license (see `vendor/zlib/LICENSE`).

## Put it on GitHub

Create a new empty repository on GitHub first. Then run these commands in this folder:

```bash
git init
git add .
git commit -m "Initial commit"
git branch -M main
git remote add origin https://github.com/YOUR-NAME/YOUR-REPO.git
git push -u origin main
```

Replace `YOUR-NAME` and `YOUR-REPO` with your GitHub name and repository name.
