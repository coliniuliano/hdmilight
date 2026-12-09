/* The remote buttons usermod's controls (ceckeys.c), under its entry in the Usermods section while it is on.
 * Loaded by the page's usermod loader (www/index.html, hlUsermod); uses the page's $, get, say and esc.
 * While a button is being learned it polls every second. */
(() => {
  const box = $('um_ceckeys');
  box.hidden = true;
  box.innerHTML = `<p class="hint">Press Learn, then press the button on the TV's remote 3 times. If nothing counts up, the TV does not pass that button on.</p>
    <div class="stat" id="cklist"></div><p class="hint" id="cklast"></p>`;
  let timer;
  function show(j){
    $('cklist').innerHTML = j.actions.map(a => `<span>${esc(a.title)}</span><span class="row">`
      + (j.learning === a.name ? `<b>press the button: ${j.presses} of ${j.need}, ${j.learn_s} s left</b><button type="button" data-q="cancel=1">Cancel</button>`
        : `${a.key ? 'button '+esc(a.key) : 'no button'}<button type="button" data-q="learn=${esc(a.name)}">Learn</button>`
          + (a.key ? `<button type="button" data-q="clear=${esc(a.name)}">Forget</button>` : ''))
      + `</span>`).join('');
    $('cklast').textContent = j.last ? 'Last button heard: '+j.last : 'No button heard yet.';
    clearTimeout(timer); if (j.learning) timer = setTimeout(poll, 1000); }
  async function poll(){ try { show(await get('/api/ceckeys')); } catch(e){} }
  async function post(q){ try { const r = await fetch('/api/ceckeys?'+q, {method:'POST'}); if (!r.ok) throw new Error(r.status); show(await r.json()); } catch(e){ say('That did not work: '+e.message); } }
  $('cklist').addEventListener('click', e => { const q = e.target.dataset && e.target.dataset.q; if (q) post(q); });

  hlUsermod('ceckeys', {
    state(m){ box.hidden = !m.on; if (m.on) poll(); else clearTimeout(timer); },
  });
})();
