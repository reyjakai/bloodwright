/** @typedef {['click', string] | ['fill', string, string] | ['snapshot', string, string?]} Step */
/** @typedef {{ name: string, heading: string, steps: Step[], expected: Record<string, string | string[]>, markup: string, script: string }} Fixture */

/** @param {string} target @returns {['click', string]} */
const click = target => ['click', target];
/** @param {string} target @param {string} value @returns {['fill', string, string]} */
const fill = (target, value) => ['fill', target, value];
/** @param {string} expected @param {string} [absent] @returns {['snapshot', string, string?]} */
const snapshot = (expected, absent) => ['snapshot', expected, absent];

const dashboard = {
  name: 'Dashboard CRUD',
  heading: 'Support dashboard',
  steps: [
    snapshot('Support dashboard'), fill('#search', 'Northstar'),
    snapshot('Northstar', 'Bluebird'), click('#edit-northstar'),
    snapshot('Edit Northstar'), click('#resolve'), click('#save-ticket'),
    snapshot('Saved Northstar as Resolved'),
  ],
  expected: { ticket: 'Northstar', status: 'Resolved' },
  markup: `
    <label>Search tickets <input id="search" type="search"></label>
    <table><caption>Open support queue</caption>
      <thead><tr><th>Account</th><th>Priority</th><th>Status</th><th>Action</th></tr></thead>
      <tbody>
        <tr><th>Northstar</th><td>High</td><td id="status">Open</td><td><button id="edit-northstar">Edit Northstar ticket</button></td></tr>
        <tr><th>Bluebird</th><td>Normal</td><td>Open</td><td><button>Edit Bluebird ticket</button></td></tr>
        <tr><th>Acorn</th><td>Low</td><td>Awaiting reply</td><td><button>Edit Acorn ticket</button></td></tr>
        <tr><th>Fieldwork</th><td>Normal</td><td>New</td><td><button>Edit Fieldwork ticket</button></td></tr>
        <tr><th>Harbor</th><td>High</td><td>In Progress</td><td><button>Edit Harbor ticket</button></td></tr>
      </tbody>
    </table>
    <section id="editor" hidden>
      <h2>Edit Northstar</h2><p>Choose a ticket status and save your changes.</p>
      <button id="resolve" aria-pressed="false">Mark as Resolved</button>
      <button id="save-ticket" disabled>Save ticket</button>
    </section>`,
  script: `
    byId('search').oninput = event => {
      for (const row of document.querySelectorAll('tbody tr')) {
        row.hidden = !row.cells[0].textContent.toLowerCase().includes(event.target.value.toLowerCase());
      }
    };
    byId('edit-northstar').onclick = () => { byId('editor').hidden = false; };
    byId('resolve').onclick = event => {
      event.currentTarget.setAttribute('aria-pressed', 'true');
      byId('save-ticket').disabled = false;
    };
    byId('save-ticket').onclick = () => {
      byId('status').textContent = 'Resolved';
      byId('editor').hidden = true;
      complete('Saved Northstar as Resolved', { ticket: 'Northstar', status: byId('status').textContent });
    };`,
};

const store = {
  name: 'E-commerce Cart',
  heading: 'Trail Supply store',
  steps: [
    snapshot('Trail Supply store'), click('#category-camping'),
    snapshot('Camping products', 'Trail runners'), click('#add-lantern'), click('#add-mug'),
    snapshot('2 items in cart'), click('#open-cart'), fill('#customer', 'Ada Example'),
    fill('#email', 'ada@example.test'), fill('#address', '10 Pine Street'), click('#place-order'),
    snapshot('Order confirmed for Ada Example'),
  ],
  expected: { items: ['Lantern', 'Camp mug'], name: 'Ada Example', email: 'ada@example.test', address: '10 Pine Street' },
  markup: `
    <nav aria-label="Product categories"><button id="category-camping">Camping</button> <button id="open-cart">Open cart</button></nav>
    <p role="status" id="cart-count">0 items in cart</p>
    <section id="catalog">
      <h2 id="category">All products</h2>
      <article><h3>Lantern</h3><p>Rechargeable lantern · $24</p><button id="add-lantern">Add lantern to cart</button></article>
      <article><h3>Camp mug</h3><p>Enamel mug · $12</p><button id="add-mug">Add mug to cart</button></article>
      <article data-other><h3>Trail runners</h3><p>Lightweight running shoes · $80</p><button>Add shoes to cart</button></article>
      <article data-other><h3>Bike pump</h3><p>Compact frame pump · $22</p><button>Add pump to cart</button></article>
    </section>
    <section id="checkout" hidden>
      <h2>Checkout</h2><p id="summary"></p>
      <form id="order">
        <label>Full name <input id="customer" name="name" required></label>
        <label>Email address <input id="email" type="email" name="email" required></label>
        <label>Shipping address <input id="address" name="address" required></label>
        <button id="place-order">Place order</button>
      </form>
    </section>`,
  script: `
    const items = [];
    const add = item => {
      items.push(item);
      byId('cart-count').textContent = items.length + (items.length === 1 ? ' item in cart' : ' items in cart');
    };
    byId('category-camping').onclick = () => {
      byId('category').textContent = 'Camping products';
      for (const other of document.querySelectorAll('[data-other]')) other.hidden = true;
    };
    byId('add-lantern').onclick = () => add('Lantern');
    byId('add-mug').onclick = () => add('Camp mug');
    byId('open-cart').onclick = () => {
      byId('catalog').hidden = true;
      byId('checkout').hidden = false;
      byId('summary').textContent = items.join(', ');
    };
    byId('order').onsubmit = event => {
      event.preventDefault();
      const fields = Object.fromEntries(new FormData(event.currentTarget));
      byId('checkout').hidden = true;
      complete('Order confirmed for ' + fields.name, { items, ...fields });
    };`,
};

const settings = {
  name: 'Settings Wizard',
  heading: 'Workspace settings',
  steps: [
    snapshot('Workspace settings'), click('#digest'), click('#alerts'), click('#summary-email'),
    snapshot('3 preferences enabled'), click('#profile-tab'),
    snapshot('Display name'), fill('#display-name', 'Ada Example'), fill('#team', 'Field Research'),
    click('#save-profile'), snapshot('Profile saved for Ada Example'),
  ],
  expected: { preferences: ['digest', 'alerts', 'summary-email'], name: 'Ada Example', team: 'Field Research' },
  markup: `
    <div role="tablist" aria-label="Settings steps">
      <button role="tab" id="preferences-tab" aria-controls="preferences" aria-selected="true">Preferences</button>
      <button role="tab" id="profile-tab" aria-controls="profile" aria-selected="false">Profile</button>
    </div>
    <section role="tabpanel" id="preferences" aria-labelledby="preferences-tab">
      <h2>Notification preferences</h2><p>Choose which notifications to receive.</p>
      <label><input id="digest" type="checkbox"> Weekly digest</label>
      <label><input id="alerts" type="checkbox"> Project alerts</label>
      <label><input id="summary-email" type="checkbox"> Monthly summary</label>
      <p id="preference-count" role="status">0 preferences enabled</p>
    </section>
    <section role="tabpanel" id="profile" aria-labelledby="profile-tab" hidden>
      <h2>Workspace profile</h2>
      <form id="profile-form">
        <label>Display name <input id="display-name" name="name" required></label>
        <label>Team <input id="team" name="team" required></label>
        <button id="save-profile">Save profile</button>
      </form>
    </section>`,
  script: `
    const selected = () => Array.from(document.querySelectorAll('#preferences input:checked'), input => input.id);
    byId('preferences').onchange = () => {
      byId('preference-count').textContent = selected().length + ' preferences enabled';
    };
    for (const tab of ['preferences', 'profile']) {
      byId(tab + '-tab').onclick = () => {
        for (const panel of ['preferences', 'profile']) {
          byId(panel).hidden = panel !== tab;
          byId(panel + '-tab').setAttribute('aria-selected', String(panel === tab));
        }
      };
    }
    byId('profile-form').onsubmit = event => {
      event.preventDefault();
      const fields = Object.fromEntries(new FormData(event.currentTarget));
      complete('Profile saved for ' + fields.name, { preferences: selected(), ...fields });
    };`,
};

/** @type {Record<string, Fixture>} */
export const fixtures = { dashboard, store, settings };

/** @param {Fixture} fixture */
export function fixturePage({ heading, markup, script }) {
  return `<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" href="data:,">
<title>${heading}</title>
<style>
  body { font: 16px system-ui; max-width: 720px; margin: 24px auto; padding: 0 16px; }
  table { width: 100%; border-collapse: collapse; }
  th, td { border-bottom: 1px solid #ccc; padding: 8px; text-align: left; }
  label { display: block; margin: 8px 0; }
</style>
<header><p>Fieldwork workspace</p></header>
<main><h1>${heading}</h1>${markup}<p role="status" id="result"></p></main>
<footer><p>Demo workspace · Local fixture</p></footer>
<script>
  const byId = id => document.getElementById(id);
  function complete(message, result) {
    byId('result').textContent = message;
    fetch(location.pathname, { method: 'POST', body: JSON.stringify(result), keepalive: true });
  }
  ${script}
</script></html>`;
}
