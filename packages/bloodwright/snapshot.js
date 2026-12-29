const interactiveRoles = new Set([
  'button', 'link', 'textbox', 'searchbox', 'checkbox', 'radio', 'combobox', 'listbox',
  'option', 'menuitem', 'menuitemcheckbox', 'menuitemradio', 'tab', 'switch', 'slider',
  'spinbutton', 'treeitem',
]);
const identifiableRoles = new Set(['heading', 'img', 'cell']);
const structuralRoles = new Set(['none', 'presentation', 'InlineTextBox']);

export function formatAriaTree(nodes, { interactive = false, baseDepth = 0, refStart = 1 } = {}) {
  const byId = new Map(nodes.map(node => [node.nodeId, node]));
  const children = new Map(nodes.map(node => [node.nodeId, new Set(node.childIds)]));
  const childIds = new Set();
  for (const node of nodes) {
    children.get(node.parentId)?.add(node.nodeId);
  }
  for (const ids of children.values()) {
    for (const id of ids) childIds.add(id);
  }

  const lines = [];
  const refs = new Map();
  const visited = new Set();
  const textChildren = (node) => {
    const texts = [];
    for (const id of children.get(node.nodeId)) {
      const child = byId.get(id);
      if (!child) continue;
      const role = child.role?.value ?? 'none';
      if (role === 'StaticText' && !child.ignored) {
        texts.push(child);
        continue;
      }
      if (!child.ignored && !structuralRoles.has(role) && (role !== 'generic' || child.name?.value)) return null;
      const nested = textChildren(child);
      if (!nested) return null;
      texts.push(...nested);
    }
    return texts;
  };
  const rawTextOf = nodes => nodes.map(node => node.name?.value ?? '').join('');
  const roots = nodes.filter(node => !childIds.has(node.nodeId));
  const pending = [...roots].reverse().map(node => [node, interactive ? 0 : baseDepth]);
  while (pending.length) {
    const [node, depth] = pending.pop();
    if (visited.has(node.nodeId)) continue;
    visited.add(node.nodeId);

    const role = node.role?.value ?? 'none';
    const name = node.name?.value ?? '';
    let focusable = false;
    let stFocused, stChecked, stDisabled, stExpanded, stSelected, stPressed;
    if (node.properties?.length) {
      for (const prop of node.properties) {
        const pn = prop.name;
        const pv = prop.value?.value;
        if (pn === 'focusable' && pv === true) focusable = true;
        else if (pn === 'focused') stFocused = pv;
        else if (pn === 'checked') stChecked = pv;
        else if (pn === 'disabled') stDisabled = pv;
        else if (pn === 'expanded') stExpanded = pv;
        else if (pn === 'selected') stSelected = pv;
        else if (pn === 'pressed') stPressed = pv;
      }
    }
    const statePairs = [
      ['focused', stFocused], ['checked', stChecked], ['disabled', stDisabled],
      ['expanded', stExpanded], ['selected', stSelected], ['pressed', stPressed],
    ];
    let stateFlags = '';
    for (let i = 0; i < statePairs.length; i++) {
      const [key, value] = statePairs[i];
      if (value === true || value === 'true') stateFlags += ' [' + key + ']';
      else if (value === 'mixed') stateFlags += ' [' + key + '=mixed]';
    }
    const actionable = interactiveRoles.has(role) || focusable;
    const identifiable = actionable || identifiableRoles.has(role);
    const canReference = identifiable && node.backendDOMNodeId !== undefined;
    const emit = !node.ignored && !structuralRoles.has(role) && (role !== 'generic' || name)
      && (role !== 'StaticText' || /\S|\n/.test(name)) && (!interactive || (actionable && canReference));

    const texts = emit && !interactive && role !== 'StaticText' ? textChildren(node) : null;
    const value = node.value?.value;
    const rawText = texts?.length ? rawTextOf(texts) : '';
    const text = normalizeText(rawText);
    const inline = !name && value == null && text && texts.every(child => children.get(node.nodeId).has(child.nodeId));
    const inlineText = inline ? rawText : '';
    if (texts?.length && (inlineText || text === normalizeText(name) || text === normalizeText(String(value ?? '')))) {
      for (const child of texts) visited.add(child.nodeId);
    }

    if (emit) {
      let line = '  '.repeat(depth) + '- ' + role + (name ? ' ' + JSON.stringify(name) : '');
      if (canReference) {
        const ref = 'e' + (refStart + refs.size);
        refs.set(ref, { ref, backendDOMNodeId: node.backendDOMNodeId, role, name });
        line += ' [ref=' + ref + ']';
      }
      if (stateFlags) line += stateFlags;
      if (value != null) line += ' value=' + JSON.stringify(String(value));
      if (inlineText) line += ': ' + JSON.stringify(inlineText);
      lines.push(line);
    }

    const descendants = [...children.get(node.nodeId)].reverse();
    for (const id of descendants) {
      if (byId.has(id)) pending.push([byId.get(id), depth + (!interactive && emit ? 1 : 0)]);
    }
  }
  return { text: lines.join('\n'), lines, refs };
}

function normalizeText(text) {
  return text.replace(/\s+/g, ' ').trim();
}

export function diffSnapshots(previousLines, currentLines) {
  let start = 0;
  let beforeEnd = previousLines.length;
  let afterEnd = currentLines.length;
  while (start < beforeEnd && start < afterEnd && previousLines[start] === currentLines[start]) start++;
  if (start === beforeEnd && start === afterEnd) {
    return { changed: false, text: '(no changes)', added: 0, removed: 0 };
  }
  while (beforeEnd > start && afterEnd > start && previousLines[beforeEnd - 1] === currentLines[afterEnd - 1]) {
    beforeEnd--;
    afterEnd--;
  }

  const before = previousLines.slice(start, beforeEnd);
  const after = currentLines.slice(start, afterEnd);
  const width = after.length + 1;
  const size = (before.length + 1) * width;
  const lcs = before.length && after.length && size <= 4_000_000 ? new Uint32Array(size) : null;
  if (lcs) {
    for (let i = before.length - 1; i >= 0; i--) {
      for (let j = after.length - 1; j >= 0; j--) {
        const at = i * width + j;
        lcs[at] = before[i] === after[j]
          ? 1 + lcs[at + width + 1] : Math.max(lcs[at + width], lcs[at + 1]);
      }
    }
  }

  const lines = [];
  let removed = 0;
  let added = 0;
  let pendingSeparator = false;
  for (let i = 0, j = 0; i < before.length || j < after.length;) {
    if (i < before.length && j < after.length && before[i] === after[j]) {
      i++;
      j++;
      pendingSeparator = true;
      continue;
    }
    if (pendingSeparator && lines.length) lines.push('...');
    pendingSeparator = false;
    const at = i * width + j;
    if (i < before.length && (j === after.length || !lcs || lcs[at + width] >= lcs[at + 1])) {
      lines.push('- ' + before[i++]);
      removed++;
    } else {
      lines.push('+ ' + after[j++]);
      added++;
    }
  }
  return { changed: true, text: lines.join('\n'), added, removed };
}

export function parseRef(target) {
  return typeof target === 'string' ? /^@?(e\d+)$/.exec(target)?.[1] ?? null : null;
}
