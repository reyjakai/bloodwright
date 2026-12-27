import assert from 'node:assert/strict';
import { test } from 'node:test';
import { diffSnapshots, formatAriaTree, parseRef } from 'bloodwright-core/snapshot';

const nodes = [
  { nodeId: '1', role: { value: 'RootWebArea' }, name: { value: 'Fixture' }, childIds: ['2', '7'] },
  { nodeId: '2', ignored: true, childIds: ['3'] },
  { nodeId: '3', role: { value: 'generic' }, childIds: ['4', '5', '6'] },
  { nodeId: '4', role: { value: 'heading' }, name: { value: 'A "heading"' }, backendDOMNodeId: 14 },
  { nodeId: '5', role: { value: 'InlineTextBox' }, name: { value: 'Noise' } },
  {
    nodeId: '6', role: { value: 'checkbox' }, name: { value: 'Ready' }, backendDOMNodeId: 16,
    properties: [{ name: 'focused', value: { value: true } }, { name: 'checked', value: { value: 'mixed' } }],
  },
  {
    nodeId: '7', role: { value: 'textbox' }, backendDOMNodeId: 17, value: { value: 'one\ntwo' },
    properties: [{ name: 'disabled', value: { value: true } }, { name: 'expanded', value: { value: true } }],
  },
];

test('formats a tree, flattening ignored and structural nodes without losing descendants', () => {
  const { text, lines, refs } = formatAriaTree(nodes);
  assert.deepEqual(lines, [
    '- RootWebArea "Fixture"',
    '  - heading "A \\"heading\\"" [ref=e1]',
    '  - checkbox "Ready" [ref=e2] [focused] [checked=mixed]',
    '  - textbox [ref=e3] [disabled] [expanded] value="one\\ntwo"',
  ]);
  assert.equal(text, lines.join('\n'));
  assert.deepEqual(refs.get('e2'), { ref: 'e2', backendDOMNodeId: 16, role: 'checkbox', name: 'Ready' });
  assert.deepEqual(formatAriaTree([]), { text: '', lines: [], refs: new Map() });
});

test('interactive mode lists actionable refs only, including focusable nodes with parent links', () => {
  const { lines, refs } = formatAriaTree([
    ...nodes,
    { nodeId: '8', parentId: '1', role: { value: 'group' }, backendDOMNodeId: 18,
      properties: [{ name: 'focusable', value: { value: true } }] },
    { nodeId: '9', parentId: '1', role: { value: 'button' } },
  ], { interactive: true });
  assert.deepEqual(lines, [
    '- checkbox "Ready" [ref=e1] [focused] [checked=mixed]',
    '- textbox [ref=e2] [disabled] [expanded] value="one\\ntwo"',
    '- group [ref=e3]',
  ]);
  assert.deepEqual([...refs.keys()], ['e1', 'e2', 'e3']);
});

test('parses complete ref tokens and keeps selectors distinct', () => {
  assert.equal(parseRef('@e1'), 'e1');
  assert.equal(parseRef('e123'), 'e123');
  for (const selector of ['', '#e1', 'div e1', '@edit', '@e1a', 'e1\n']) {
    assert.equal(parseRef(selector), null);
  }
});

test('diffs identical, empty, added, removed and separated modified lines', () => {
  const unchanged = { changed: false, text: '(no changes)', added: 0, removed: 0 };
  assert.deepEqual(diffSnapshots([], []), unchanged);
  assert.deepEqual(diffSnapshots(['a'], ['a']), unchanged);
  assert.deepEqual(diffSnapshots(['a', 'c'], ['a', 'b', 'c']),
    { changed: true, text: '+ b', added: 1, removed: 0 });
  assert.deepEqual(diffSnapshots(['a', 'b', 'c'], ['a', 'c']),
    { changed: true, text: '- b', added: 0, removed: 1 });
  assert.deepEqual(diffSnapshots(['a', 'b', 'c'], ['A', 'b', 'C']),
    { changed: true, text: '- a\n+ A\n...\n- c\n+ C', added: 2, removed: 2 });
});
