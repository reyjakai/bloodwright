import assert from 'node:assert/strict';

/** @typedef {'blank-tab' | 'spa-navigation' | 'computer-use-loop'} Workload */
/**
 * @typedef {{
 *   navigate: (url: string) => Promise<void>,
 *   evaluate: <T>(expression: string) => Promise<T>,
 *   click: (x: number, y: number) => Promise<void>,
 *   insertText: (text: string) => Promise<void>,
 *   screenshot: () => Promise<Buffer>,
 *   accessibility: () => Promise<string[]>,
 * }} Page
 */

/** @type {Workload[]} */
export const workloads = ['blank-tab', 'spa-navigation', 'computer-use-loop'];

/** @param {Page} page @param {string} selector */
async function click(page, selector) {
  /** @type {[number, number]} */
  const [x, y] = await page.evaluate(`(() => {
    const rect = document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();
    return [rect.x + rect.width / 2, rect.y + rect.height / 2];
  })()`);
  await page.click(x, y);
}

/** @param {Exclude<Workload, 'blank-tab'>} workload @param {Page} page @param {string} origin */
export async function runWorkload(workload, page, origin) {
  switch (workload) {
    case 'spa-navigation':
      await page.navigate(origin + '/');
      assert.equal(await page.evaluate('document.title'), 'Start');
      await page.navigate(origin + '/forms');
      await click(page, 'input[name=name]');
      await page.insertText('Bloodwright');
      await click(page, 'input[name=gift]');
      assert.deepEqual(await page.evaluate(`[
        document.title, document.querySelector('h1').textContent,
        document.querySelector('input[name=name]').value, document.querySelector('input[name=gift]').checked
      ]`), ['Order form', 'Workspace', 'Bloodwright', true]);
      break;
    case 'computer-use-loop':
      await page.navigate(origin + '/input');
      await page.evaluate(`(() => {
        let clicks = 0;
        document.querySelector('#target').addEventListener('click', () => {
          document.querySelector('#result').textContent = 'Clicked ' + (++clicks);
        });
      })()`);
      for (let step = 1; step <= 5; step++) {
        assert((await page.accessibility()).some(node => node.includes('Coordinate target')), 'Missing accessible button');
        const png = await page.screenshot();
        assert.deepEqual([...png.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10], 'Invalid PNG signature');
        assert.deepEqual([png.readUInt32BE(16), png.readUInt32BE(20)], [800, 600], 'Unexpected screenshot size');
        await click(page, '#target');
        assert.equal(await page.evaluate("document.querySelector('#result').textContent"), `Clicked ${step}`);
      }
      break;
  }
}
