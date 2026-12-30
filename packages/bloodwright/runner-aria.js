import { createRequire } from 'node:module';

let yamlParse;
function parseYaml(text, options) {
  if (!yamlParse) yamlParse = createRequire(import.meta.url)('yaml').parse;
  return yamlParse(text, options);
}

const normalize = value => String(value ?? '').replace(/\s+/g, ' ').trim();
const pattern = /\/(?:\\.|[^/\\])*\//;
const quoted = /"(?:\\.|[^"\\])*"/;
const roleKey = new RegExp('^([\\w-]+)(?:\\s+(' + quoted.source + '|' + pattern.source + '))?((?:\\s*\\[[^\\]]+\\])*)$');
const propKey = /^([\w-]+)(?:=(true|false|mixed|\d+))?$/;
const modes = ['contain', 'equal', 'deep-equal'];

function invalid(value) {
  throw new Error('Invalid ARIA snapshot template: ' + JSON.stringify(value));
}

function text(value) {
  if (typeof value !== 'string') invalid(value);
  return new RegExp('^' + pattern.source + '$').test(value)
    ? new RegExp(value.slice(1, -1)) : normalize(value);
}

function role(key) {
  const parsed = roleKey.exec(key);
  if (!parsed) invalid(key);
  const [, name, expected, attributes] = parsed;
  const node = { role: name, props: {}, children: [] };
  if (expected) node.name = expected.startsWith('"') ? normalize(JSON.parse(expected)) : text(expected);
  for (const [, attribute] of attributes.matchAll(/\[([^\]]+)\]/g)) {
    const property = propKey.exec(attribute);
    if (!property) invalid(attribute);
    node.props[property[1]] = property[2] ?? 'true';
  }
  return node;
}

function children(container, sequence) {
  if (!Array.isArray(sequence)) invalid(sequence);
  for (const entry of sequence) {
    if (typeof entry === 'string') {
      container.children.push(role(entry));
      continue;
    }
    if (!entry || typeof entry !== 'object' || Array.isArray(entry)) invalid(entry);
    for (const [key, value] of Object.entries(entry)) {
      if (key === '/children') {
        if (!modes.includes(value)) invalid(value);
        container.mode = value;
      } else if (key.startsWith('/')) {
        container.props[key.slice(1)] = text(value);
      } else if (key === 'text') {
        container.children.push({ role: 'text', name: text(value), props: {}, children: [] });
      } else {
        const node = role(key);
        if (Array.isArray(value)) children(node, value);
        else if (value !== null) node.children.push({ role: 'text', name: text(value), props: {}, children: [] });
        container.children.push(node);
      }
    }
  }
}

export function parseAriaSnapshot(source) {
  const root = { props: {}, children: [] };
  children(root, parseYaml(source, { maxAliasCount: 0 }) ?? []);
  return root;
}

function same(actual, expected) {
  return expected instanceof RegExp ? expected.test(actual) : actual === expected;
}

function matchChildren(actual, expected, inherited) {
  const mode = expected.mode ?? inherited;
  const next = mode === 'deep-equal' ? mode : undefined;
  if (mode === 'equal' || mode === 'deep-equal') {
    return actual.length === expected.children.length
      && expected.children.every((child, i) => matchNode(actual[i], child, next));
  }
  let index = 0;
  for (const child of actual) {
    if (index < expected.children.length && matchNode(child, expected.children[index], next)) index++;
  }
  return index === expected.children.length;
}

function matchNode(actual, expected, mode) {
  return actual.role === expected.role && (expected.name === undefined || same(actual.name, expected.name))
    && Object.entries(expected.props).every(([key, value]) => same(actual.props[key] ?? 'false', value))
    && matchChildren(actual.children, expected, mode);
}

export function matchesAriaSnapshot({ nodes, root, hrefs }, template) {
  const byId = new Map(nodes.map(node => [node.nodeId, node]));
  function convert(node) {
    let children = (node.childIds ?? []).flatMap(id => byId.has(id) ? convert(byId.get(id)) : []);
    const role = { sectionheader: 'banner', sectionfooter: 'contentinfo', StaticText: 'text' }[node.role?.value] ?? node.role?.value;
    const name = normalize(node.name?.value);
    if (node.ignored || ['none', 'RootWebArea', 'InlineTextBox', 'LabelText'].includes(role)
        || !role || role === 'generic' && !name) return children;
    if (role === 'text' && !name) return [];
    if (name && children.length === 1 && children[0].role === 'text' && children[0].name === name) children = [];
    const props = Object.fromEntries((node.properties ?? []).map(({ name, value }) => [name, String(value.value)]));
    if (hrefs.has(node.backendDOMNodeId)) props.url = hrefs.get(node.backendDOMNodeId);
    return [{ role, name, props, children }];
  }
  const rootNode = nodes.find(node => node.backendDOMNodeId === root);
  if (!rootNode) return false;
  const tree = convert(rootNode);
  const search = children => matchChildren(children, template)
    || children.some(node => search(node.children));
  return search(tree);
}
