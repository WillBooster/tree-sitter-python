import fs from 'node:fs';
import path from 'node:path';

import { Language, Parser } from '@willbooster/web-tree-sitter';
import { expect, test } from 'vitest';

const Root = path.join(import.meta.dirname, '../..');
const WasmPath = path.join(Root, 'tree-sitter-python.wasm');
await Parser.init();
const parser = new Parser();
parser.setLanguage(await Language.load(WasmPath));

// The tests load the existing Wasm build, so a check against a stale one would miss an edit that restores the slowdown.
test('uses a Wasm build built from the current parser', () => {
  const sources = ['tree-sitter.json', 'grammar.js', 'src/parser.c', 'src/scanner.c', 'src/tree_sitter/parser.h'].map(
    (name) => fs.statSync(path.join(Root, name)).mtimeMs
  );
  expect(
    Math.max(...sources) > fs.statSync(WasmPath).mtimeMs,
    'generation inputs or src/ changed after the Wasm build was built; run `bun run build/ci`'
  ).toBe(false);
});

// Thread CPU excludes concurrent test workers and background Wasm compilation/collection.
// The ratio allows headroom over tenfold input growth while detecting quadratic work.
test.each([
  ['line errors', '', '$ a\n', ''],
  ['line continuations', '', '\\\n', ''],
  ['line continuations between blank lines', '', '\\\n  \n', ''],
  ['line continuations between blank lines before a stray backslash', '', '\\\n  \n', String.raw`\ x`],
  ['line continuations after a stray character', '$ ', '\\\n', '\n'],
  ['comment lines in a block', 'if a:\n    b\n', '# c\n    # c\n', '    c\n'],
  ['comment lines and line continuations after a block', 'if a:\n    b\n', '# c\n\\\n', 'c\n'],
  ['comment lines after a block', 'if a:\n    b\n', '# c\n', 'c\n'],
  ['unclosed brackets before a wrong closing bracket', 'f(', 'a[', ')\n'],
])('parses %s with bounded CPU growth', { timeout: 60_000 }, (_, start, line, end) => {
  const small = start + line.repeat(2000) + end;
  const large = start + line.repeat(20_000) + end;
  parseCpuTime(large);
  parseCpuTime(large);
  const samples = 5;
  const growthLimit = 18;
  // A faster small parse could turn a pass into a failure, so finish sampling the denominator first.
  const smallFastest = Math.min(...Array.from({ length: samples }, () => parseCpuTime(small)));
  let growth = Infinity;
  for (let run = 0; run < samples && growth >= growthLimit; run++) {
    growth = Math.min(growth, parseCpuTime(large) / smallFastest);
  }
  expect(growth).toBeLessThan(growthLimit);
});

// A clock that ticks every few milliseconds reports 0 for a single fast parse, so parses repeat for many ticks.
function parseCpuTime(source: string): number {
  const start = process.threadCpuUsage();
  // The test timeout cannot interrupt a synchronous parse, so the first parse over the budget has to end the test.
  const maxMicroseconds = 1_000_000;
  for (let count = 1; ; count++) {
    const tree = parser.parse(source);
    if (!tree) throw new Error('The parser returned no tree');
    tree.delete();
    const { system, user } = process.threadCpuUsage(start);
    expect(system + user).toBeLessThan(maxMicroseconds);
    if (system + user >= 50_000) return (system + user) / count;
  }
}
