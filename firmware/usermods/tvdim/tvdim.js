/* The TV dimming usermod's controls (tvdim.c), in the page's TV section while it is on. Loaded by the page's usermod
 * loader (www/index.html, hlUsermod); uses the page's $, get, say and bd. */
(() => {
  const box = document.createElement('div');
  box.hidden = true; box.style.cssText = 'display:flex;flex-direction:column;gap:14px';
  box.innerHTML = `<label class="f">TV picture<select id="dim_mode"><option value="0">Untouched (any source, 4K too)</option><option value="1">Dimmable (1080p sources only)</option></select></label>
    <div class="seg" role="group" aria-label="TV picture level"><button type="button" id="dim_off" aria-pressed="false">Full</button><button type="button" id="dim_on" aria-pressed="false">Dimmed</button></div>
    <label class="bri"><span class="sr">TV picture level</span><input type="range" id="dim_pct" min="1" max="100"><output id="dim_pct_o">…</output></label>
    <p class="hint" id="dim_hint"></p>`;
  document.querySelector('#tvsec .body').appendChild(box);
  const sum = document.createElement('span');               /* next to the TV section's summary, in its box */
  $('sum_tv').after(sum);

  let dim, timer;
  const big = () => { const i = bd && bd.splitter && bd.splitter.input; return i && i.locked && i.pixel_clock > 165; };   /* 1080p60 is 148 MHz */
  async function set(q){ try { const r = await fetch('/api/tvdim?'+new URLSearchParams(q), {method:'POST'}); if (!r.ok) throw new Error(r.status); show(await r.json()); } catch(e){ say('That did not work: '+e.message); } }
  function show(t){ dim = t; const on = t.dimmable;
    if (document.activeElement !== $('dim_mode')) $('dim_mode').value = on ? '1' : '0';
    $('dim_off').setAttribute('aria-pressed', !t.on); $('dim_on').setAttribute('aria-pressed', !!t.on);
    if (document.activeElement !== $('dim_pct')) { $('dim_pct').value = t.pct; $('dim_pct_o').value = t.pct+'%'; }
    for (const id of ['dim_off','dim_on','dim_pct']) $(id).disabled = !on;
    $('dim_hint').textContent = !on ? 'The TV gets the picture exactly as the source sends it.'
      : !t.running ? 'Setting the splitter up…'
      : (t.state==='cannot be dimmed' ? 'This picture cannot be dimmed (4:2:0 or DVI). ' : t.state==='no picture' ? 'No picture right now. ' : '')
        + (big() ? 'The source is sending more than 1080p: switch to Untouched. ' : '')
        + 'The slider is the TV\'s light level. The lights still see the picture at full level.'; }

  $('dim_mode').addEventListener('change', e => { const el = e.target;
    if (el.value==='1' && big() && !confirm('The source is sending more than 1080p ('+bd.splitter.input.pixel_clock+' MHz). Dimmable mode is for 1080p sources: the capture chip cannot take 4K60. Switch anyway?')) { el.value = dim && dim.dimmable ? '1' : '0'; return; }
    say('Starting the splitter again: the TV goes dark for a few seconds'); set({mode:el.value}); });
  $('dim_off').addEventListener('click', () => set({on:0}));
  $('dim_on').addEventListener('click', () => set({on:1}));
  $('dim_pct').addEventListener('input', e => { const v = e.target.value; $('dim_pct_o').value = v+'%'; clearTimeout(timer); timer = setTimeout(()=>set({pct:v}), 120); });

  hlUsermod('tvdim', {
    board(b){ const t = b.tvdim; box.hidden = !t; sum.textContent = t && t.dimmable && t.on ? ', picture at '+t.pct+'%' : '';
      if (t) show(t); },
  });
})();
