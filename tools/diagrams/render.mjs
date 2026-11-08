// Render and syntax-check every catalog entry using one local Chromium process.
import { readFile, writeFile, mkdir } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { dirname, resolve, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import puppeteer from 'puppeteer';
import { renderMermaid } from '@mermaid-js/mermaid-cli';

const here = dirname(fileURLToPath(import.meta.url));
const arg = process.argv.indexOf('--repo');
const root = arg >= 0 ? resolve(process.argv[arg + 1]) : resolve(here, '../..');
const folder = join(root, 'docs/architecture');
const catalog = JSON.parse(await readFile(join(folder, 'diagrams/catalog.json'), 'utf8'));
const configBytes = await readFile(join(root, 'tools/diagrams/mermaid.json'));
const config = JSON.parse(configBytes);
const digest = data => createHash('sha256').update(data).digest('hex');
const cliRoot = resolve(dirname(fileURLToPath(import.meta.resolve('@mermaid-js/mermaid-cli'))), '..');
const cliVersion = JSON.parse(await readFile(join(cliRoot, 'package.json'), 'utf8')).version;
await mkdir(join(folder, 'rendered'), { recursive: true });
const browser = await puppeteer.launch({
  headless: process.env.SHELLSTEAD_DOCS_HEADLESS_SHELL === '1' ? 'shell' : true,
  ...(process.env.PUPPETEER_EXECUTABLE_PATH ? { executablePath: process.env.PUPPETEER_EXECUTABLE_PATH } : {}),
  args: process.env.SHELLSTEAD_DOCS_NO_SANDBOX === '1' ? ['--no-sandbox'] : []
});
const receipt = { schema: 1, mermaid_cli: cliVersion, browser: await browser.version(), diagrams: [] };
try {
  for (const item of catalog.diagrams) {
    const source = await readFile(join(folder, 'diagrams', item.id + '.mmd'));
    const { data } = await renderMermaid(browser, source.toString(), 'svg', {
      mermaidConfig: config,
      viewport: { width: 1600, height: 1200 },
      backgroundColor: 'white',
      svgId: 'arch-' + item.id
    });
    await writeFile(join(folder, 'rendered', item.id + '.svg'), data);
    receipt.diagrams.push({
      id: item.id,
      source_config_sha256: digest(Buffer.concat([source, configBytes])),
      svg_sha256: digest(data)
    });
    console.log('Rendered ' + item.id);
  }
  await writeFile(join(folder, 'rendered/manifest.json'), JSON.stringify(receipt, null, 2) + '\n');
} finally {
  await browser.close();
}
