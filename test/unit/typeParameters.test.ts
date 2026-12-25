import path from 'node:path';

import { Language, Parser } from '@willbooster/web-tree-sitter';
import { expect, test } from 'vitest';

test('exposes the name, bound, and default of every type parameter through fields', async () => {
  await Parser.init();
  const language = await Language.load(path.join(import.meta.dirname, '../../tree-sitter-python.wasm'));
  const parser = new Parser().setLanguage(language);
  const parameters = '[T, match: (int, str) = int, *Ts = *tuple[int, ...], **P = [int]]';
  try {
    for (const source of [
      `class C${parameters}: pass`,
      `def f${parameters}(): pass`,
      `type A${parameters} = dict[T, P] | None`,
    ]) {
      const tree = parser.parse(source)!;
      try {
        expect(tree.rootNode.hasError, source).toBe(false);
        expect(
          tree.rootNode
            .descendantsOfType('type_parameter')
            .map((parameter) => ['name', 'bound', 'default'].map((field) => parameter.childForFieldName(field)?.text)),
          source
        ).toEqual([
          ['T', undefined, undefined],
          ['match', '(int, str)', 'int'],
          ['Ts', undefined, '*tuple[int, ...]'],
          ['P', undefined, '[int]'],
        ]);
      } finally {
        tree.delete();
      }
    }
  } finally {
    parser.delete();
  }
});
